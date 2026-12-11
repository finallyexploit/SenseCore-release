<?php
/**
 * Staff ticket API — used by the Discord bot, not by browsers.
 *
 * GET  ?key=..&action=list
 * POST ?key=..&action=claim&id=..&msg=..            (attach the Discord message id)
 * POST ?key=..&action=resolve&id=..&decision=approve|deny&by=..&reason=..
 *
 * The key lives in sensecore/config/bot.json, outside the docroot.
 */

header('Content-Type: application/json; charset=utf-8');
header('Cache-Control: no-store');

const SC_DB_HOST = 'localhost';
const SC_DB_USER = 'db_user';
const SC_DB_PASS = 'db_password';
const SC_DB_NAME = 'sensecore';

function sc_out(array $data): void
{
    echo json_encode($data, JSON_UNESCAPED_SLASHES | JSON_UNESCAPED_UNICODE);
    exit;
}

$config_path = dirname(__DIR__, 2).'/config/bot.json';
if (!is_file($config_path))
    sc_out(array('ok' => false, 'error' => 'bot.json is missing'));
$config = json_decode(file_get_contents($config_path), true);
if (!is_array($config))
    sc_out(array('ok' => false, 'error' => 'bot.json is broken'));

$key = isset($_GET['key']) ? (string)$_GET['key'] : '';
if (!isset($config['api_key']) || !hash_equals((string)$config['api_key'], $key))
    sc_out(array('ok' => false, 'error' => 'forbidden'));

$db = @new mysqli(SC_DB_HOST, SC_DB_USER, SC_DB_PASS, SC_DB_NAME);
if ($db->connect_errno)
    sc_out(array('ok' => false, 'error' => 'database unavailable'));
$db->set_charset('utf8mb4');

$action = isset($_GET['action']) ? (string)$_GET['action'] : 'list';

/* ------------------------------------------------------------------ list */

if ($action === 'list')
{
    $rows = array();
    $res = $db->query(
        'SELECT t.id, t.user_id, t.kind, t.details, t.created_at, u.username
           FROM sc_tickets t LEFT JOIN users u ON u.id = t.user_id
          WHERE t.status = \'pending\' AND t.discord_msg IS NULL
          ORDER BY t.id ASC LIMIT 20'
    );
    if ($res)
    {
        while ($row = $res->fetch_assoc())
            $rows[] = $row;
    }
    sc_out(array('ok' => true, 'tickets' => $rows));
}

/* ----------------------------------------------------------------- claim */

if ($action === 'claim')
{
    $id = isset($_GET['id']) ? (int)$_GET['id'] : 0;
    $msg = isset($_GET['msg']) ? (string)$_GET['msg'] : '';
    if ($id <= 0 || $msg === '')
        sc_out(array('ok' => false, 'error' => 'bad arguments'));
    $st = $db->prepare('UPDATE sc_tickets SET discord_msg = ? WHERE id = ? AND status = \'pending\'');
    $st->bind_param('si', $msg, $id);
    $st->execute();
    $st->close();
    sc_out(array('ok' => true));
}

/* --------------------------------------------------------------- resolve */

if ($action === 'resolve')
{
    $id = isset($_GET['id']) ? (int)$_GET['id'] : 0;
    $decision = isset($_GET['decision']) ? (string)$_GET['decision'] : '';
    $by = isset($_GET['by']) ? substr((string)$_GET['by'], 0, 64) : 'discord';
    $reason = isset($_GET['reason']) ? substr((string)$_GET['reason'], 0, 120) : '';

    if ($id <= 0 || !in_array($decision, array('approve', 'deny'), true))
        sc_out(array('ok' => false, 'error' => 'bad arguments'));

    $st = $db->prepare('SELECT id, user_id, kind, status FROM sc_tickets WHERE id = ? LIMIT 1');
    $st->bind_param('i', $id);
    $st->execute();
    $ticket = $st->get_result()->fetch_assoc();
    $st->close();

    if (!$ticket)
        sc_out(array('ok' => false, 'error' => 'ticket not found'));
    if ($ticket['status'] !== 'pending')
        sc_out(array('ok' => false, 'error' => 'already resolved'));

    $user_id = (int)$ticket['user_id'];
    $kind = $ticket['kind'];
    $result = '';
    $status = 'denied';

    if ($decision === 'approve')
    {
        if ($kind === 'hwid')
        {
            $u = $db->prepare('UPDATE sc_licenses SET hwid = \'\' WHERE user_id = ?');
            $u->bind_param('i', $user_id);
            $u->execute();
            $u->close();
            $v = $db->prepare('UPDATE sc_sessions SET revoked = 1 WHERE user_id = ? AND revoked = 0');
            $v->bind_param('i', $user_id);
            $v->execute();
            $v->close();
            $result = 'HWID reset, sessions revoked';
            $status = 'approved';
        }
        elseif ($kind === 'invite')
        {
            $chars = 'qazxswedcvfrtgbnhyujmkiolp1234567890QAZXSWEDCVFRTGBNHYUJMKIOLP';
            $code = '';
            for ($i = 0; $i < 48; ++$i)
                $code .= $chars[random_int(0, strlen($chars) - 1)];

            $ins = $db->prepare('INSERT INTO codes (code, `by`, admin, date) VALUES (?, ?, 0, NOW())');
            $ins->bind_param('si', $code, $user_id);
            if ($ins->execute())
                $result = 'Invite code: '.$code;
            else
                $result = 'Failed to create the invite code';
            $ins->close();
            $status = 'approved';
        }
        else
            $result = 'Unknown ticket type';
    }
    else
    {
        $result = $reason !== '' ? 'Denied: '.$reason : 'Denied';
    }

    $up = $db->prepare('UPDATE sc_tickets SET status = ?, resolved_by = ?, resolved_at = NOW(), result = ? WHERE id = ?');
    $up->bind_param('sssi', $status, $by, $result, $id);
    $up->execute();
    $up->close();

    sc_out(array('ok' => true, 'status' => $status, 'result' => $result, 'user_id' => $user_id, 'kind' => $kind));
}

/* --------------------------------------------------------- direct actions */
/*
 * Staff slash commands act without a ticket:
 *   action=user&username=..          -> resolve a forum login to a user id
 *   action=direct&kind=hwid|invite&user_id=..&by=..
 */

if ($action === 'user')
{
    $username = isset($_GET['username']) ? (string)$_GET['username'] : '';
    if ($username === '')
        sc_out(array('ok' => false, 'error' => 'username required'));
    $st = $db->prepare('SELECT id, username FROM users WHERE username = ? LIMIT 1');
    $st->bind_param('s', $username);
    $st->execute();
    $row = $st->get_result()->fetch_assoc();
    $st->close();
    if (!$row)
        sc_out(array('ok' => false, 'error' => 'user not found'));
    sc_out(array('ok' => true, 'user' => $row));
}

if ($action === 'direct')
{
    $kind = isset($_GET['kind']) ? (string)$_GET['kind'] : '';
    $user_id = isset($_GET['user_id']) ? (int)$_GET['user_id'] : 0;
    $by = isset($_GET['by']) ? substr((string)$_GET['by'], 0, 64) : 'discord';
    if ($user_id <= 0 || !in_array($kind, array('hwid', 'invite'), true))
        sc_out(array('ok' => false, 'error' => 'bad arguments'));

    if ($kind === 'hwid')
    {
        $u = $db->prepare('UPDATE sc_licenses SET hwid = \'\' WHERE user_id = ?');
        $u->bind_param('i', $user_id);
        $u->execute();
        $u->close();
        $v = $db->prepare('UPDATE sc_sessions SET revoked = 1 WHERE user_id = ? AND revoked = 0');
        $v->bind_param('i', $user_id);
        $v->execute();
        $v->close();
        sc_out(array('ok' => true, 'result' => 'HWID reset, sessions revoked'));
    }

    $chars = 'qazxswedcvfrtgbnhyujmkiolp1234567890QAZXSWEDCVFRTGBNHYUJMKIOLP';
    $code = '';
    for ($i = 0; $i < 48; ++$i)
        $code .= $chars[random_int(0, strlen($chars) - 1)];
    $ins = $db->prepare('INSERT INTO codes (code, `by`, admin, date) VALUES (?, ?, 0, NOW())');
    $ins->bind_param('si', $code, $user_id);
    $ok = $ins->execute();
    $ins->close();
    sc_out(array('ok' => (bool)$ok, 'result' => $ok ? 'Invite code: '.$code : 'Failed to create the code'));
}
/* ------------------------------------------------------- invite management */

if ($action === 'invite_wave')
{
    $count = isset($_GET['count']) ? (int)$_GET['count'] : 0;
    $beta = isset($_GET['beta']) && $_GET['beta'] === '1' ? 1 : 0;
    $by = isset($_GET['by']) ? substr((string)$_GET['by'], 0, 64) : 'discord';

    if ($count < 1 || $count > 200)
        sc_out(array('ok' => false, 'error' => 'count must be 1..200'));

    $chars = 'qazxswedcvfrtgbnhyujmkiolp1234567890QAZXSWEDCVFRTGBNHYUJMKIOLP';
    $codes = array();

    $ins = $db->prepare('INSERT INTO codes (code, `by`, admin, date, beta) VALUES (?, 0, 0, NOW(), ?)');
    if (!$ins)
        sc_out(array('ok' => false, 'error' => 'prepare failed'));

    for ($i = 0; $i < $count; ++$i)
    {
        $code = '';
        for ($j = 0; $j < 48; ++$j)
            $code .= $chars[random_int(0, strlen($chars) - 1)];
        $ins->bind_param('si', $code, $beta);
        if ($ins->execute())
            $codes[] = $code;
    }
    $ins->close();

    sc_out(array('ok' => true, 'codes' => $codes, 'beta' => $beta, 'by' => $by));
}

if ($action === 'invite_stats')
{
    $free = 0;
    $res = $db->query('SELECT COUNT(*) AS n FROM codes WHERE used = 0');
    if ($res && ($row = $res->fetch_assoc()))
        $free = (int)$row['n'];

    $total = 0;
    $res = $db->query('SELECT COUNT(*) AS n FROM codes');
    if ($res && ($row = $res->fetch_assoc()))
        $total = (int)$row['n'];

    $recent = array();
    $res = $db->query('SELECT code, beta, date FROM codes WHERE used = 0 ORDER BY id DESC LIMIT 10');
    if ($res)
    {
        while ($row = $res->fetch_assoc())
            $recent[] = $row;
    }

    sc_out(array('ok' => true, 'free' => $free, 'total' => $total, 'recent' => $recent));
}
sc_out(array('ok' => false, 'error' => 'unknown action'));
