<?php
/**
 * SenseCore admin — license and session control (kill switch).
 * Lives next to the forum and reuses FluxBB auth.
 */

define('PUN_ROOT', dirname(__FILE__).'/');
require PUN_ROOT.'include/common.php';

// License and session control is administrator-only; moderators must not be
// able to revoke paying customers' sessions.
if ($pun_user['g_id'] != PUN_ADMIN)
    message($lang_common['No permission'], false, '403 Forbidden');

$db2 = new mysqli('127.0.0.1', 'root', '', 'sensecore');
if ($db2->connect_errno)
    message('SenseCore database unavailable');

$notice = '';

if ($_SERVER['REQUEST_METHOD'] === 'POST')
{
    check_csrf($_POST['csrf_token'] ?? '');
    $act = $_POST['act'] ?? '';

    if ($act === 'revoke_all')
    {
        $db2->query('UPDATE sc_sessions SET revoked=1 WHERE revoked=0');
        $notice = 'All sessions revoked — every running client will drop on next heartbeat.';
    }
    elseif ($act === 'revoke_token')
    {
        $t = (string)($_POST['token'] ?? '');
        $st = $db2->prepare('UPDATE sc_sessions SET revoked=1 WHERE token=?');
        $st->bind_param('s', $t);
        $st->execute();
        $st->close();
        $notice = 'Session revoked.';
    }
    elseif ($act === 'reset_hwid')
    {
        $uid = (int)($_POST['user_id'] ?? 0);
        $st = $db2->prepare("UPDATE sc_licenses SET hwid='' WHERE user_id=?");
        $st->bind_param('i', $uid);
        $st->execute();
        $st->close();
        $db2->query('UPDATE sc_sessions SET revoked=1 WHERE user_id=' . $uid);
        $notice = 'HWID lock reset and sessions revoked.';
    }
    elseif ($act === 'toggle_license')
    {
        $uid = (int)($_POST['user_id'] ?? 0);
        $db2->query("UPDATE sc_licenses SET status=IF(status='active','revoked','active') WHERE user_id=" . $uid);
        $db2->query('UPDATE sc_sessions SET revoked=1 WHERE user_id=' . $uid);
        $notice = 'License toggled; sessions revoked.';
    }
}

$licenses = $db2->query(
    'SELECT l.user_id,l.product,l.plan,l.status,l.expires_at,l.hwid,u.username
       FROM sc_licenses l LEFT JOIN users u ON u.id=l.user_id ORDER BY l.user_id'
);
$sessions = $db2->query(
    'SELECT s.token,s.user_id,s.hwid,s.created_at,s.expires_at,s.revoked,u.username
       FROM sc_sessions s LEFT JOIN users u ON u.id=s.user_id
      ORDER BY s.created_at DESC LIMIT 50'
);

$page_title = array(pun_htmlspecialchars($pun_config['o_board_title']), 'SenseCore');
define('PUN_ACTIVE_PAGE', 'admin');
require PUN_ROOT.'header.php';
?>
<div class="block">
    <h2><span>SenseCore — licenses & sessions</span></h2>
    <div class="box">
        <div class="inbox sc-inbox-pad">
            <?php if ($notice): ?>
                <p class="sc-notice-ok"><?php echo pun_htmlspecialchars($notice) ?></p>
            <?php endif; ?>

            <form method="post" class="sc-form-actions">
                <input type="hidden" name="csrf_token" value="<?php echo pun_csrf_token() ?>">
                <input type="hidden" name="act" value="revoke_all">
                <input type="submit" value="Kill all sessions" onclick="return confirm('Revoke every session?')">
            </form>

            <table class="blocktable sc-table-full">
                <thead>
                <tr><th>User</th><th>Product</th><th>Plan</th><th>Status</th><th>Expires</th><th>HWID</th><th></th></tr>
                </thead>
                <tbody>
                <?php while ($l = $licenses->fetch_assoc()): ?>
                    <tr>
                        <td><?php echo pun_htmlspecialchars($l['username'] ?: ('#' . $l['user_id'])) ?></td>
                        <td><?php echo pun_htmlspecialchars($l['product']) ?></td>
                        <td><?php echo pun_htmlspecialchars($l['plan']) ?></td>
                        <td class="<?php echo $l['status'] === 'active' ? 'sc-status-active' : 'sc-status-off' ?>">
                            <?php echo pun_htmlspecialchars($l['status']) ?></td>
                        <td><?php echo pun_htmlspecialchars((string)$l['expires_at']) ?></td>
                        <td class="sc-mono"><?php echo pun_htmlspecialchars($l['hwid'] ?: '—') ?></td>
                        <td>
                            <form method="post" class="sc-form-inline">
                <input type="hidden" name="csrf_token" value="<?php echo pun_csrf_token() ?>">
                                <input type="hidden" name="act" value="reset_hwid">
                                <input type="hidden" name="user_id" value="<?php echo (int)$l['user_id'] ?>">
                                <input type="submit" value="Reset HWID">
                            </form>
                            <form method="post" class="sc-form-inline">
                <input type="hidden" name="csrf_token" value="<?php echo pun_csrf_token() ?>">
                                <input type="hidden" name="act" value="toggle_license">
                                <input type="hidden" name="user_id" value="<?php echo (int)$l['user_id'] ?>">
                                <input type="submit" value="<?php echo $l['status'] === 'active' ? 'Revoke' : 'Activate' ?>">
                            </form>
                        </td>
                    </tr>
                <?php endwhile; ?>
                </tbody>
            </table>
        </div>
    </div>
</div>

<div class="block">
    <h2><span>Recent sessions</span></h2>
    <div class="box"><div class="inbox sc-inbox-pad">
        <table class="blocktable sc-table-full">
            <thead><tr><th>User</th><th>Created</th><th>Expires</th><th>HWID</th><th>State</th><th></th></tr></thead>
            <tbody>
            <?php while ($s = $sessions->fetch_assoc()): ?>
                <tr>
                    <td><?php echo pun_htmlspecialchars($s['username'] ?: ('#' . $s['user_id'])) ?></td>
                    <td><?php echo pun_htmlspecialchars((string)$s['created_at']) ?></td>
                    <td><?php echo pun_htmlspecialchars((string)$s['expires_at']) ?></td>
                    <td class="sc-mono"><?php echo pun_htmlspecialchars(substr($s['hwid'], 0, 24)) ?></td>
                    <td class="<?php echo $s['revoked'] ? 'sc-status-off' : 'sc-status-active' ?>">
                        <?php echo $s['revoked'] ? 'revoked' : 'active' ?></td>
                    <td>
                        <?php if (!$s['revoked']): ?>
                        <form method="post">
                <input type="hidden" name="csrf_token" value="<?php echo pun_csrf_token() ?>">
                            <input type="hidden" name="act" value="revoke_token">
                            <input type="hidden" name="token" value="<?php echo pun_htmlspecialchars($s['token']) ?>">
                            <input type="submit" value="Revoke">
                        </form>
                        <?php endif; ?>
                    </td>
                </tr>
            <?php endwhile; ?>
            </tbody>
        </table>
    </div></div>
</div>
<?php
require PUN_ROOT.'footer.php';
