<?php
/**
 * Support tickets.
 *
 * A user opens a HWID reset request here; the Discord bot posts it to the staff
 * channel, and a moderator (or higher) approves or denies it with a button. The
 * result is written back to this page.
 */

define('PUN_ROOT', dirname(__FILE__).'/');
require PUN_ROOT.'include/common.php';

if ($pun_user['is_guest'])
	message($lang_common['Not logged in'], false, '403 Forbidden');

$uid = (int)$pun_user['id'];

$kinds = array(
	'hwid' => 'HWID reset',
);

if ($_SERVER['REQUEST_METHOD'] === 'POST' && isset($_POST['sc_request']))
{
	check_csrf(isset($_POST['csrf_token']) ? $_POST['csrf_token'] : '');

	$kind = 'hwid';
	$details = isset($_POST['sc_details']) ? pun_trim($_POST['sc_details']) : '';
	$details = substr($details, 0, 200);

	$pending = $db->query('SELECT id FROM sc_tickets WHERE user_id='.$uid.' AND kind=\''.$db->escape($kind).'\' AND status=\'pending\' LIMIT 1');
	if ($db->num_rows($pending))
		message('A request of this type is already pending.');

	$db->query('INSERT INTO sc_tickets (user_id, kind, details) VALUES ('.$uid.', \''.$db->escape($kind).'\', \''.$db->escape($details).'\')') or error('Unable to create the ticket', __FILE__, __LINE__, $db->error());

	redirect('tickets.php', 'Request sent');
}

$page_title = array(pun_htmlspecialchars($pun_config['o_board_title']), 'Tickets');
define('PUN_ACTIVE_PAGE', 'tickets');
require PUN_ROOT.'header.php';
?>
	<div class="blockform">
		<h2><span>Support tickets</span></h2>
		<div class="box">
			<div class="inform">
				<fieldset>
					<legend>New request</legend>
					<div class="infldset">
						<form method="post" action="tickets.php">
							<input type="hidden" name="csrf_token" value="<?php echo pun_csrf_token() ?>" />
							<label>Comment<br />
							<input type="text" name="sc_details" size="60" maxlength="200" /><br /></label>
							<p class="actions">
								<input type="submit" name="sc_request" value="hwid" /> Request a HWID reset
							</p>
						</form>
					</div>
				</fieldset>
			</div>
		</div>
	</div>

<?php
$res = $db->query('SELECT id, kind, status, details, result, resolved_by, resolved_at, created_at FROM sc_tickets WHERE user_id='.$uid.' ORDER BY id DESC LIMIT 20');

$rows = '';
while ($row = $db->fetch_assoc($res))
{
	$status = $row['status'];
	$label = $status === 'approved' ? 'approved' : ($status === 'denied' ? 'denied' : 'pending');
	$rows .= "\t\t\t\t\t<tr>\n";
	$rows .= "\t\t\t\t\t\t<td>#".(int)$row['id']."</td>\n";
	$rows .= "\t\t\t\t\t\t<td>".pun_htmlspecialchars(isset($kinds[$row['kind']]) ? $kinds[$row['kind']] : $row['kind'])."</td>\n";
	$rows .= "\t\t\t\t\t\t<td>".pun_htmlspecialchars($label)."</td>\n";
	$rows .= "\t\t\t\t\t\t<td>".pun_htmlspecialchars($row['created_at'])."</td>\n";
	$rows .= "\t\t\t\t\t\t<td>".pun_htmlspecialchars((string)$row['result'])."</td>\n";
	$rows .= "\t\t\t\t\t</tr>\n";
}
?>
	<div class="block">
		<h2><span>My requests</span></h2>
		<div class="box">
			<div class="inbox">
				<table class="blocktable sc-table-full">
					<thead><tr><th>ID</th><th>Type</th><th>Status</th><th>Created</th><th>Result</th></tr></thead>
					<tbody>
<?php echo $rows !== '' ? $rows : "\t\t\t\t\t<tr><td colspan=\"5\">No requests yet</td></tr>\n"; ?>
					</tbody>
				</table>
			</div>
		</div>
	</div>
<?php
require PUN_ROOT.'footer.php';
