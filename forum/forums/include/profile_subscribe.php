<?php
/**
 * Subscription section of the profile page.
 * Included from profile.php inside the $section == 'subscribe' branch.
 *
 * Shows the licence state and, while the subscription is shorter than a year,
 * the payment window (payment.php in embed mode).
 */

$lic = $db->query('SELECT plan, status, hwid, expires_at FROM sc_licenses WHERE user_id='.$id.' LIMIT 1');
$licence = $db->num_rows($lic) ? $db->fetch_assoc($lic) : null;

$status_row = array('cheat_status' => 'undetected', 'client_version' => '', 'last_update' => null);
$res = $db->query('SELECT cheat_status, client_version, last_update FROM sc_status WHERE id=1 LIMIT 1');
if ($res && ($row = $db->fetch_assoc($res)))
	$status_row = $row;

$sc_until = ($licence && !empty($licence['expires_at'])) ? strtotime($licence['expires_at']) : 0;
if (!$sc_until && !empty($user['csgo']))
	$sc_until = strtotime($user['csgo']);
$sc_left = $sc_until > time() ? (int)floor(($sc_until - time()) / 86400) : 0;

$cheat = strtolower((string)$status_row['cheat_status']);
$cheat_label = $cheat === 'detected' ? 'Detected' : ($cheat === 'maintenance' ? 'Maintenance' : 'Undetected');
$cheat_class = $cheat === 'detected' ? 'sc-status-off' : 'sc-status-active';

$hwid = $licence ? (string)$licence['hwid'] : '';
$hwid_short = '';
if ($hwid !== '')
	$hwid_short = strlen($hwid) > 14 ? pun_htmlspecialchars(substr($hwid, 0, 8)).'&hellip;'.pun_htmlspecialchars(substr($hwid, -4)) : pun_htmlspecialchars($hwid);

$page_title = array(pun_htmlspecialchars($pun_config['o_board_title']), $lang_common['Profile'], 'Subscription');
define('PUN_ACTIVE_PAGE', 'profile');
require PUN_ROOT.'header.php';

generate_profile_menu('subscribe');
?>
	<div class="block">
		<h2><span><?php echo pun_htmlspecialchars($user['username']) ?> - Subscription</span></h2>
		<div class="box">
			<div class="inbox sc-inbox-pad">
				<table class="blocktable sc-table-full">
					<tbody>
						<tr><th>Status</th><td><span class="<?php echo $cheat_class ?>"><?php echo $cheat_label ?></span></td></tr>
						<tr><th>Client version</th><td class="sc-mono"><?php echo $status_row['client_version'] !== '' ? pun_htmlspecialchars($status_row['client_version']) : '-' ?></td></tr>
						<tr><th>Last update</th><td class="sc-mono"><?php echo $status_row['last_update'] ? date('Y-m-d H:i', strtotime($status_row['last_update'])) : '-' ?></td></tr>
						<tr><th>HWID</th><td class="sc-mono"><?php echo $hwid_short !== '' ? $hwid_short : '-' ?></td></tr>
						<tr><th>Plan</th><td class="sc-mono"><?php echo $licence ? pun_htmlspecialchars($licence['plan']) : '-' ?></td></tr>
						<tr><th>Expires</th><td class="sc-mono"><?php echo $sc_until ? date('Y-m-d', $sc_until) : '-' ?></td></tr>
						<tr><th>Days left</th><td><strong><?php echo $sc_left ?></strong></td></tr>
					</tbody>
				</table>
			</div>
		</div>
	</div>

<?php if ($sc_left <= 365): ?>
	<div class="block">
		<h2><span>Payment</span></h2>
		<div class="box">
			<div class="inbox sc-inbox-pad">
				<iframe src="payment.php?game=csgo&amp;embed=1" title="Payment" style="width:100%;height:620px;border:0;background:transparent;"></iframe>
			</div>
		</div>
	</div>
<?php endif; ?>
<?php

require PUN_ROOT.'footer.php';
