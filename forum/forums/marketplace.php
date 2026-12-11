<?php
/**
 * SenseCore marketplace — cloud configs and Lua scripts.
 * Files live on the server only; clients fetch them through the loader API.
 */

define('PUN_ROOT', dirname(__FILE__).'/');
require PUN_ROOT.'include/common.php';

$db2 = new mysqli('127.0.0.1', 'root', '', 'sensecore');
if ($db2->connect_errno)
    message('SenseCore database unavailable');

$uid = (int)$pun_user['id'];
$is_guest = $pun_user['is_guest'];
$notice = '';
$error = '';

$kind_filter = isset($_GET['kind']) && $_GET['kind'] === 'lua' ? 'lua' : (isset($_GET['kind']) && $_GET['kind'] === 'cfg' ? 'cfg' : '');
$root = PUN_ROOT.'../cloud';

/* ----------------------------------------------------------- subscribe */
if (!$is_guest && isset($_GET['toggle']))
{
    check_csrf(isset($_GET['csrf_token']) ? $_GET['csrf_token'] : '');
    $id = (int)$_GET['toggle'];
    $exists = $db2->query('SELECT 1 FROM sc_cloud_subs WHERE user_id='.$uid.' AND item_id='.$id)->num_rows > 0;
    if ($exists)
        $db2->query('DELETE FROM sc_cloud_subs WHERE user_id='.$uid.' AND item_id='.$id);
    else
        $db2->query('INSERT IGNORE INTO sc_cloud_subs (user_id,item_id) VALUES ('.$uid.','.$id.')');
    header('Location: marketplace.php'.($kind_filter ? '?kind='.$kind_filter : ''));
    exit;
}

/* ------------------------------------------------------------ download */
if (isset($_GET['download']))
{
    $id = (int)$_GET['download'];
    $st = $db2->prepare('SELECT kind,filename FROM sc_cloud_items WHERE id=? LIMIT 1');
    $st->bind_param('i', $id);
    $st->execute();
    $item = $st->get_result()->fetch_assoc();
    $st->close();
    if (!$item)
        message('Not found', false, '404 Not Found');
    if ($item['kind'] === 'lua')
        message('Lua source is delivered through the cloud code, not as a file', false, '403 Forbidden');
    $path = $root.'/'.$item['kind'].'/'.$id.'_'.$item['filename'];
    if (!is_file($path))
        message('File missing', false, '404 Not Found');
    $db2->query('UPDATE sc_cloud_items SET downloads=downloads+1 WHERE id='.$id);
    header('Content-Type: application/octet-stream');
    header('Content-Disposition: attachment; filename="'.$item['filename'].'"');
    header('Content-Length: '.filesize($path));
    readfile($path);
    exit;
}

/* ---------------------------------------------------------------- list */
$where = $kind_filter !== '' ? "WHERE i.kind='".$db2->real_escape_string($kind_filter)."'" : '';
$items = $db2->query(
    'SELECT i.*, u.username,
            (SELECT COUNT(*) FROM sc_cloud_subs s WHERE s.item_id=i.id) AS subs,
            (SELECT COUNT(*) FROM sc_cloud_subs s WHERE s.item_id=i.id AND s.user_id='.$uid.') AS mine
       FROM sc_cloud_items i LEFT JOIN users u ON u.id=i.user_id
       '.$where.' ORDER BY i.id DESC LIMIT 100');

$page_title = array(pun_htmlspecialchars($pun_config['o_board_title']), 'Marketplace');
define('PUN_ACTIVE_PAGE', 'marketplace');
require PUN_ROOT.'header.php';
?>
<div class="block">
    <h2><span><?php echo $kind_filter === 'lua' ? 'Lua' : ($kind_filter === 'cfg' ? 'Configs' : 'Marketplace'); ?></span></h2>
    <div class="box">
        <div class="inbox">
            <?php if ($notice): ?><p class="sc-notice-ok"><?php echo pun_htmlspecialchars($notice) ?></p><?php endif; ?>
            <?php if ($error): ?><p class="sc-notice-error"><?php echo pun_htmlspecialchars($error) ?></p><?php endif; ?>

            <table class="blocktable sc-table-full">
                <thead><tr><th>Name</th><th>Code</th><th>Author</th><th>Subs</th><th>Action</th></tr></thead>
                <tbody>
                <?php if (!$items->num_rows): ?>
                    <tr><td colspan="5" class="tcl">Nothing published yet.</td></tr>
                <?php endif; ?>
                <?php while ($it = $items->fetch_assoc()): ?>
                    <tr>
                        <td class="tcl">
                            <strong><?php if (!empty($it['topic_id'])): ?><a href="viewtopic.php?id=<?php echo (int)$it['topic_id'] ?>"><?php echo pun_htmlspecialchars($it['title']) ?></a><?php else: ?><?php echo pun_htmlspecialchars($it['title']) ?><?php endif; ?></strong>
                            <?php if ($it['description'] !== ''): ?>
                                <div class="forumdesc"><?php echo pun_htmlspecialchars($it['description']) ?></div>
                            <?php endif; ?>
                        </td>
                        <td><code><?php echo pun_htmlspecialchars(trim($it['code'])) ?></code></td>
                        <td><?php echo pun_htmlspecialchars($it['username'] ?: '—') ?></td>
                        <td><?php echo (int)$it['subs'] ?></td>
                        <td>
                            <?php if (!$is_guest): ?>
                                <a href="marketplace.php?toggle=<?php echo (int)$it['id'] ?><?php echo $kind_filter ? '&amp;kind='.$kind_filter : '' ?>&amp;csrf_token=<?php echo pun_csrf_token() ?>"><?php echo $it['mine'] ? 'Unsubscribe' : 'Subscribe' ?></a> ·
                            <?php endif; ?>
                            <?php if ($it['kind'] === 'lua'): ?>
                                <a href="viewtopic.php?id=<?php echo (int)$it['topic_id'] ?>">Open</a>
                            <?php else: ?>
                                <a href="marketplace.php?download=<?php echo (int)$it['id'] ?>">Download</a>
                            <?php endif; ?>
                        </td>
                    </tr>
                <?php endwhile; ?>
                </tbody>
            </table>
        </div>
    </div>
</div>

<?php
require PUN_ROOT.'footer.php';