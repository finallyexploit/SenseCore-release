<?php
/**
 * SenseCore loader API.
 * Actions: challenge | auth | heartbeat | payload | alert
 * PHP 7.4, mysqli. Response shape must match loader/src/net/api_client.cpp.
 */

error_reporting(E_ALL & ~E_DEPRECATED & ~E_NOTICE);
header('Content-Type: application/json; charset=utf-8');
header('Cache-Control: no-store');

require __DIR__ . '/signing.php';

const DB_HOST = 'localhost';
const DB_USER = 'db_user';
const DB_PASS = 'db_password';
const DB_NAME = 'sensecore';

const SESSION_TTL = 1800;      // seconds a session token lives
const SESSION_MAX_AGE = 86400; // absolute session lifetime, even with heartbeats
const CLOCK_SKEW  = 120;       // max request age
const AUTH_FAIL_WINDOW = 300;  // rate-limit window for failed logins
const AUTH_FAIL_MAX = 15;      // failed logins per IP inside the window
const PAYLOAD_ROOT = __DIR__ . '/../..';

function out(array $data): void
{
    $body = json_encode($data, JSON_UNESCAPED_SLASHES);
    $signature = sc_sign_body($body);
    if ($signature !== '')
        header('X-SenseCore-Sig: '.$signature);
    echo $body;
    exit;
}

function body_json(): array
{
    $raw = file_get_contents('php://input');
    $data = json_decode($raw, true);
    return is_array($data) ? $data : [];
}

function client_ip(): string
{
    return $_SERVER['REMOTE_ADDR'] ?? '';
}

function now_ts(): int
{
    return time();
}

function skew_ok(array $in): bool
{
    if (!isset($in['timestamp'])) return false;
    return abs(now_ts() - (int)$in['timestamp']) <= CLOCK_SKEW;
}

function log_event(mysqli $db, int $user_id, string $hwid, string $kind, string $details): void
{
    $st = $db->prepare('INSERT INTO sc_events (user_id,hwid,kind,details,ip) VALUES (?,?,?,?,?)');
    $ip = client_ip();
    $st->bind_param('issss', $user_id, $hwid, $kind, $details, $ip);
    $st->execute();
    $st->close();
}

/** Returns [user, license] or null. */
function active_license(mysqli $db, int $user_id): ?array
{
    $st = $db->prepare('SELECT id,user_id,product,plan,status,expires_at,hwid FROM sc_licenses WHERE user_id=? AND product=? LIMIT 1');
    $product = 'csgo';
    $st->bind_param('is', $user_id, $product);
    $st->execute();
    $row = $st->get_result()->fetch_assoc();
    $st->close();
    if (!$row) return null;
    if ($row['status'] !== 'active') return null;
    if (!empty($row['expires_at']) && strtotime($row['expires_at']) < now_ts()) return null;
    return $row;
}

/** Validate a session token plus hwid. Returns session row or null. */
function valid_session(mysqli $db, string $token, string $hwid): ?array
{
    if (strlen($token) < 32) return null;
    $token_hash = hash('sha256', $token);
    $st = $db->prepare('SELECT token,user_id,hwid,created_at,expires_at,revoked FROM sc_sessions WHERE token=? LIMIT 1');
    $st->bind_param('s', $token_hash);
    $st->execute();
    $row = $st->get_result()->fetch_assoc();
    $st->close();
    if (!$row) return null;
    if ((int)$row['revoked'] !== 0) return null;
    if (strtotime($row['expires_at']) < now_ts()) return null;
    if (strtotime($row['created_at']) < now_ts() - SESSION_MAX_AGE) return null;
    if (!hash_equals($row['hwid'], $hwid)) return null;
    if (!active_license($db, (int)$row['user_id'])) return null;
    return $row;
}

function session_ttl_seconds(string $expires_at): int
{
    return max(0, strtotime($expires_at) - now_ts());
}

/* ------------------------------------------------------------------ */

$db = @new mysqli(DB_HOST, DB_USER, DB_PASS, DB_NAME);
if ($db->connect_errno)
    out(['authorized' => false, 'error' => 'database unavailable']);

$action = $_GET['action'] ?? '';
$in = body_json();

switch ($action)
{
    case 'challenge':
    {
        $challenge = bin2hex(random_bytes(32));
        $st = $db->prepare('INSERT INTO sc_challenges (challenge) VALUES (?)');
        $st->bind_param('s', $challenge);
        $st->execute();
        $st->close();
        // Garbage collect old challenges
        $db->query('DELETE FROM sc_challenges WHERE created_at < (NOW() - INTERVAL 10 MINUTE)');
        out(['challenge' => $challenge, 'nonce' => $challenge, 'timestamp' => now_ts()]);
    }

    case 'auth':
    {
        if (!skew_ok($in))
            out(['authorized' => false, 'error' => 'stale request']);

        $rate_ip = client_ip();
        $rate_kind = 'AUTH_FAIL';
        $rate_st = $db->prepare('SELECT COUNT(*) FROM sc_events WHERE kind=? AND ip=? AND created_at > (NOW() - INTERVAL '.AUTH_FAIL_WINDOW.' SECOND)');
        $rate_st->bind_param('ss', $rate_kind, $rate_ip);
        $rate_st->execute();
        $rate_failures = (int)$rate_st->get_result()->fetch_row()[0];
        $rate_st->close();
        if ($rate_failures >= AUTH_FAIL_MAX)
            out(['authorized' => false, 'error' => 'too many login attempts']);

        $username = (string)($in['username'] ?? '');
        $password = (string)($in['password'] ?? '');
        $hwid     = (string)($in['hwid'] ?? '');
        $nonce    = (string)($in['nonce'] ?? '');
        $challenge = (string)($in['challenge'] ?? '');

        if ($username === '' || $password === '' || !preg_match('/^[A-Za-z0-9_-]{8,128}$/', $hwid))
            out(['authorized' => false, 'error' => 'missing credentials']);

        // atomic one-shot challenge consumption (prevents TOCTOU replay)
        $st = $db->prepare('UPDATE sc_challenges SET used=1 WHERE challenge=? AND used=0');
        $st->bind_param('s', $challenge);
        $st->execute();
        $consumed = $st->affected_rows;
        $st->close();
        if ($consumed !== 1)
            out(['authorized' => false, 'error' => 'invalid challenge']);

        $st = $db->prepare('SELECT id,username,password,group_id,email FROM users WHERE username=? LIMIT 1');
        $st->bind_param('s', $username);
        $st->execute();
        $user = $st->get_result()->fetch_assoc();
        $st->close();

        if (!$user)
        {
            log_event($db, 0, $hwid, 'AUTH_FAIL', 'unknown user');
            out(['authorized' => false, 'error' => 'invalid username or password']);
        }

        $sha = sha1($password);
        $ok = hash_equals($user['password'], $sha)
              || hash_equals($user['password'], md5($password));
        if (!$ok)
        {
            log_event($db, (int)$user['id'], $hwid, 'AUTH_FAIL', 'bad password');
            out(['authorized' => false, 'error' => 'invalid username or password']);
        }

        if ((int)$user['group_id'] === 6)
            out(['authorized' => false, 'error' => 'account banned']);

        $lic = active_license($db, (int)$user['id']);
        if (!$lic)
            out(['authorized' => false, 'error' => 'no active subscription']);

        // HWID lock
        if ($lic['hwid'] === '')
        {
            $up = $db->prepare('UPDATE sc_licenses SET hwid=? WHERE id=?');
            $up->bind_param('si', $hwid, $lic['id']);
            $up->execute();
            $up->close();
        }
        elseif (!hash_equals($lic['hwid'], $hwid))
        {
            log_event($db, (int)$user['id'], $hwid, 'HWID_MISMATCH', 'license locked to ' . substr($lic['hwid'], 0, 12));
            out(['authorized' => false, 'error' => 'hwid mismatch']);
        }

        $token = bin2hex(random_bytes(32));
        $token_hash = hash('sha256', $token);
        $expires = date('Y-m-d H:i:s', now_ts() + SESSION_TTL);
        $ip = client_ip();
        $st = $db->prepare('INSERT INTO sc_sessions (token,user_id,hwid,ip,expires_at) VALUES (?,?,?,?,?)');
        $uid = (int)$user['id'];
        $st->bind_param('sisss', $token_hash, $uid, $hwid, $ip, $expires);
        $st->execute();
        $st->close();

        log_event($db, $uid, $hwid, 'LOGIN', 'loader ' . (string)($in['loader_version'] ?? '?'));

        $products = [];
        $res = $db->query('SELECT slug,name,version,status_label,accent_hex,updated_at FROM sc_products');
        while ($p = $res->fetch_assoc())
            $products[] = $p;

        $days = max(0, (int)ceil((strtotime($lic['expires_at']) - now_ts()) / 86400));

        $avatar_url = '';
        $safe_host = preg_replace('/[^A-Za-z0-9.\-:]/', '', (string)($_SERVER['HTTP_HOST'] ?? '127.0.0.1:8080'));
        if ($safe_host === '')
            $safe_host = '127.0.0.1:8080';
        $scheme = (!empty($_SERVER['HTTPS']) && strtolower($_SERVER['HTTPS']) !== 'off') ? 'https' : 'http';
        foreach (array('png', 'jpg', 'gif') as $ext)
        {
            if (file_exists(__DIR__ . '/../forums/img/avatars/' . $uid . '.' . $ext))
            {
                $avatar_url = $scheme . '://' . $safe_host . '/forums/img/avatars/' . $uid . '.' . $ext;
                break;
            }
        }

        out([
            'authorized'      => true,
            'nonce'           => $nonce,
            'timestamp'       => now_ts(),
            'session_token'   => $token,
            'username'        => $user['username'],
            'group'           => ((int)$user['group_id'] === 1 ? 'Administrator' : 'Member'),
            'motd'            => 'SenseCore // welcome back',
            'build_epoch'     => 1764547200,
            'days_remaining'  => $days,
            'session_ttl_sec' => SESSION_TTL,
            'beta_allowed'    => true,
            'avatar_url'      => $avatar_url,
            'products'        => $products,
        ]);
    }

    case 'heartbeat':
    {
        $token = (string)($in['launch_token'] ?? '');
        $hwid  = (string)($in['hwid'] ?? '');
        if (!skew_ok($in) || !valid_session($db, $token, $hwid))
        {
            log_event($db, 0, $hwid, 'HEARTBEAT_DENIED', 'token=' . substr($token, 0, 8));
            out(['ok' => false, 'error' => 'session revoked', 'nonce' => (string)($in['nonce'] ?? ''), 'timestamp' => now_ts()]);
        }

        $expires = date('Y-m-d H:i:s', now_ts() + SESSION_TTL);
        $token_hash = hash('sha256', $token);
        $st = $db->prepare('UPDATE sc_sessions SET expires_at=? WHERE token=?');
        $st->bind_param('ss', $expires, $token_hash);
        $st->execute();
        $st->close();

        out(['ok' => true, 'nonce' => (string)($in['nonce'] ?? ''), 'timestamp' => now_ts(), 'expires_in' => SESSION_TTL]);
    }

    case 'payload':
    {
        $token = (string)($in['session_token'] ?? '');
        $hwid  = (string)($in['hwid'] ?? '');
        $nonce = (string)($in['nonce'] ?? '');
        $slug  = (string)($in['product_slug'] ?? 'csgo');

        if (!skew_ok($in))
            out(['ok' => false, 'error' => 'stale request']);
        $sess = valid_session($db, $token, $hwid);
        if (!$sess)
            out(['ok' => false, 'error' => 'session revoked']);

        $st = $db->prepare('SELECT slug,version,file_path FROM sc_products WHERE slug=? LIMIT 1');
        $st->bind_param('s', $slug);
        $st->execute();
        $prod = $st->get_result()->fetch_assoc();
        $st->close();
        if (!$prod)
            out(['ok' => false, 'error' => 'unknown product']);

        $payload_root = realpath(PAYLOAD_ROOT);
        $file = realpath(PAYLOAD_ROOT . '/' . $prod['file_path']);
        if (!$payload_root || !$file || strpos($file, $payload_root . DIRECTORY_SEPARATOR) !== 0 || !is_file($file))
            out(['ok' => false, 'error' => 'payload not staged']);

        $plain = file_get_contents($file);
        if ($plain === false)
            out(['ok' => false, 'error' => 'payload read failed']);

        $key = random_bytes(32);
        $iv  = random_bytes(12);
        $tag = '';
        $ct  = openssl_encrypt($plain, 'aes-256-gcm', $key, OPENSSL_RAW_DATA, $iv, $tag, $token, 16);
        if ($ct === false)
            out(['ok' => false, 'error' => 'payload encryption failed']);

        log_event($db, (int)$sess['user_id'], $hwid, 'PAYLOAD', $slug . ' v' . $prod['version'] . ' ' . strlen($plain) . 'b');

        out([
            'ok'            => true,
            'nonce'         => $nonce,
            'timestamp'     => now_ts(),
            'key_b64'       => base64_encode($key),
            'iv_b64'        => base64_encode($iv),
            'tag_b64'       => base64_encode($tag),
            'payload_b64'   => base64_encode($ct),
            'sha256'        => hash('sha256', $plain),
            'launch_token'  => $token,
            'watermark_id'  => 'SC-' . $sess['user_id'] . '-' . strtoupper(bin2hex(random_bytes(4))),
            'version'       => $prod['version'],
        ]);
    }

    case 'alert':
    {
        $rate_ip = client_ip();
        $rate_st = $db->prepare("SELECT COUNT(*) FROM sc_events WHERE kind LIKE 'ALERT:%' AND ip=? AND created_at > (NOW() - INTERVAL 300 SECOND)");
        $rate_st->bind_param('s', $rate_ip);
        $rate_st->execute();
        $alert_count = (int)$rate_st->get_result()->fetch_row()[0];
        $rate_st->close();
        if ($alert_count >= 20)
            out(['ok' => false, 'error' => 'rate limited', 'timestamp' => now_ts()]);

        $alert_hwid = substr((string)($in['hwid'] ?? ''), 0, 128);
        $alert_type = substr(preg_replace('/[^A-Za-z0-9_.-]/', '', (string)($in['alert_type'] ?? '')), 0, 48);
        if ($alert_type === '')
            $alert_type = 'UNKNOWN';
        $alert_details = substr((string)($in['details'] ?? ''), 0, 200) . ' user=' . substr((string)($in['username'] ?? ''), 0, 48);

        log_event($db, 0, $alert_hwid, 'ALERT:' . $alert_type, $alert_details);
        out(['ok' => true, 'timestamp' => now_ts()]);
    }

    case 'cloud_list':
    {
        $token = (string)($in['session_token'] ?? '');
        $hwid  = (string)($in['hwid'] ?? '');
        $sess = valid_session($db, $token, $hwid);
        if (!$sess)
            out(['ok' => false, 'error' => 'session revoked']);

        $uid = (int)$sess['user_id'];
        $rows = $db->query(
            'SELECT i.id,i.kind,i.title,i.description,i.size,i.sha256,i.downloads,i.code,i.topic_id,u.username,
                    (SELECT COUNT(*) FROM sc_cloud_subs s WHERE s.item_id=i.id AND s.user_id='.$uid.') AS mine
               FROM sc_cloud_items i LEFT JOIN users u ON u.id=i.user_id
              WHERE i.user_id='.$uid.' OR EXISTS (SELECT 1 FROM sc_cloud_subs s WHERE s.item_id=i.id AND s.user_id='.$uid.')
              ORDER BY i.id DESC LIMIT 200');

        $items = [];
        while ($row = $rows->fetch_assoc())
        {
            $items[] = [
                'id' => (int)$row['id'],
                'kind' => $row['kind'],
                'title' => $row['title'],
                'description' => $row['description'],
                'size' => (int)$row['size'],
                'sha256' => $row['sha256'],
                'code' => trim((string)$row['code']),
                'topic_id' => (int)$row['topic_id'],
                'author' => $row['username'],
            ];
        }
        out(['ok' => true, 'nonce' => (string)($in['nonce'] ?? ''), 'timestamp' => now_ts(), 'items' => $items]);
    }

    case 'cloud_get':
    {
        $token = (string)($in['session_token'] ?? '');
        $hwid  = (string)($in['hwid'] ?? '');
        $sess = valid_session($db, $token, $hwid);
        if (!$sess)
            out(['ok' => false, 'error' => 'session revoked']);

        $uid = (int)$sess['user_id'];
        $id = (int)($in['id'] ?? 0);
        $code = strtoupper(trim((string)($in['code'] ?? '')));
        if ($code !== '')
        {
            $st = $db->prepare('SELECT id,user_id,kind,title,filename,sha256,code FROM sc_cloud_items WHERE code=? LIMIT 1');
            $st->bind_param('s', $code);
        }
        else
        {
            $st = $db->prepare('SELECT id,user_id,kind,title,filename,sha256,code FROM sc_cloud_items WHERE id=? LIMIT 1');
            $st->bind_param('i', $id);
        }
        $st->execute();
        $item = $st->get_result()->fetch_assoc();
        $st->close();
        if (!$item)
            out(['ok' => false, 'error' => 'not found']);

        // A shared code grants access; a bare numeric id only works for the
        // owner or a subscriber.
        if ($code === '')
        {
            $allowed = (int)$item['user_id'] === $uid;
            if (!$allowed)
            {
                $st = $db->prepare('SELECT 1 FROM sc_cloud_subs WHERE user_id=? AND item_id=? LIMIT 1');
                $sid = (int)$item['id'];
                $st->bind_param('ii', $uid, $sid);
                $st->execute();
                $allowed = $st->get_result()->num_rows > 0;
                $st->close();
            }
            if (!$allowed)
                out(['ok' => false, 'error' => 'not subscribed']);
        }

        $id = (int)$item['id'];
        if (!in_array($item['kind'], array('cfg', 'lua'), true))
            out(['ok' => false, 'error' => 'invalid item kind']);
        $cloud_root = realpath(__DIR__ . '/../cloud');
        $file = realpath(__DIR__ . '/../cloud/' . $item['kind'] . '/' . $id . '_' . $item['filename']);
        if (!$cloud_root || !$file || strpos($file, $cloud_root . DIRECTORY_SEPARATOR) !== 0 || !is_file($file))
            out(['ok' => false, 'error' => 'file missing']);

        $data = file_get_contents($file);
        $db->query('UPDATE sc_cloud_items SET downloads=downloads+1 WHERE id=' . $id);
        out([
            'ok' => true,
            'nonce' => (string)($in['nonce'] ?? ''),
            'timestamp' => now_ts(),
            'id' => $id,
            'code' => trim((string)$item['code']),
            'kind' => $item['kind'],
            'title' => $item['title'],
            'sha256' => hash('sha256', $data),
            'data_b64' => base64_encode($data),
        ]);
    }

    case 'cloud_save':
    {
        $token = (string)($in['session_token'] ?? '');
        $hwid  = (string)($in['hwid'] ?? '');
        $sess = valid_session($db, $token, $hwid);
        if (!$sess)
            out(['ok' => false, 'error' => 'session revoked']);

        $uid = (int)$sess['user_id'];
        $kind = strtolower(trim((string)($in['kind'] ?? '')));
        if (!in_array($kind, array('cfg', 'lua'), true))
            out(['ok' => false, 'error' => 'invalid item kind']);

        $data_b64 = (string)($in['data_b64'] ?? '');
        $data = base64_decode($data_b64, true);
        if ($data === false || $data === '')
            out(['ok' => false, 'error' => 'empty payload']);
        $max_bytes = ($kind === 'lua') ? (256 * 1024) : (1024 * 1024);
        if (strlen($data) > $max_bytes)
            out(['ok' => false, 'error' => 'payload too large']);

        $title = trim((string)($in['title'] ?? ''));
        if ($title === '')
            $title = ($kind === 'lua') ? 'Cloud Script' : 'Cloud Config';
        if (function_exists('mb_substr'))
            $title = mb_substr($title, 0, 120, 'UTF-8');
        else
            $title = substr($title, 0, 120);

        $code = strtoupper(trim((string)($in['code'] ?? '')));
        $item = null;
        if ($code !== '') {
            $st = $db->prepare('SELECT id,user_id,kind,filename,code FROM sc_cloud_items WHERE code=? AND user_id=? AND kind=? LIMIT 1');
            $st->bind_param('sis', $code, $uid, $kind);
            $st->execute();
            $item = $st->get_result()->fetch_assoc();
            $st->close();
        }
        if (!$item) {
            $st = $db->prepare('SELECT id,user_id,kind,filename,code FROM sc_cloud_items WHERE user_id=? AND kind=? AND title=? AND topic_id IS NULL LIMIT 1');
            $st->bind_param('iss', $uid, $kind, $title);
            $st->execute();
            $item = $st->get_result()->fetch_assoc();
            $st->close();
        }

        $cloud_root = __DIR__ . '/../cloud/' . $kind;
        if (!is_dir($cloud_root))
            @mkdir($cloud_root, 0775, true);

        if ($item) {
            $item_id = (int)$item['id'];
            $code = trim((string)$item['code']);
            $filename = $item['filename'];
        } else {
            $prefix = ($kind === 'lua') ? 'LUA-' : 'CFG-';
            $alphabet = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789';
            $code = '';
            for ($attempt = 0; $attempt < 40; ++$attempt) {
                $candidate = $prefix;
                for ($i = 0; $i < 6; ++$i)
                    $candidate .= $alphabet[random_int(0, strlen($alphabet) - 1)];
                $chk = $db->prepare('SELECT 1 FROM sc_cloud_items WHERE code=? LIMIT 1');
                $chk->bind_param('s', $candidate);
                $chk->execute();
                $exists = $chk->get_result()->num_rows > 0;
                $chk->close();
                if (!$exists) {
                    $code = $candidate;
                    break;
                }
            }
            if ($code === '')
                out(['ok' => false, 'error' => 'code allocation failed']);
            $ext = ($kind === 'lua') ? 'lua' : 'cfg';
            $filename = strtolower($code) . '.' . $ext;
            $st = $db->prepare('INSERT INTO sc_cloud_items (user_id,kind,title,description,filename,size,sha256,code,topic_id) VALUES (?,?,?,\'\',?,0,\'\',?,NULL)');
            $st->bind_param('issss', $uid, $kind, $title, $filename, $code);
            $st->execute();
            $item_id = (int)$st->insert_id;
            $st->close();
        }

        $path = $cloud_root . '/' . $item_id . '_' . $filename;
        $written = @file_put_contents($path, $data);
        if ($written === false)
            out(['ok' => false, 'error' => 'write failed']);

        $size = (int)$written;
        $sha = hash('sha256', $data);
        $st = $db->prepare('UPDATE sc_cloud_items SET title=?, size=?, sha256=? WHERE id=?');
        $st->bind_param('sisi', $title, $size, $sha, $item_id);
        $st->execute();
        $st->close();

        out([
            'ok' => true,
            'nonce' => (string)($in['nonce'] ?? ''),
            'timestamp' => now_ts(),
            'id' => $item_id,
            'code' => $code,
            'kind' => $kind,
            'title' => $title,
            'sha256' => $sha,
        ]);
    }

    default:
        http_response_code(404);
        out(['ok' => false, 'error' => 'unknown action']);
}
