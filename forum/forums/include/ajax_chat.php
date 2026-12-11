<?php

// Make sure no one attempts to run this script "directly"
if (!defined('PUN'))
	exit;

// SenseCore shoutbox. Messages are stored in the same table the old AJAX Chat
// integration used, but the widget itself is rendered server-side so the
// history is always visible and the Send button works without Flash/websockets.
$chat_rows = array();
$chat_result = $db->query('SELECT m.id, m.userID, m.userName, m.userRole, m.dateTime, m.text, u.group_id FROM '.$db->prefix.'ajax_chat_messages AS m LEFT JOIN '.$db->prefix.'users AS u ON u.id=m.userID WHERE m.channel=0 ORDER BY m.id DESC LIMIT 40') or error('Unable to fetch chat messages', __FILE__, __LINE__, $db->error());
while ($chat_row = $db->fetch_assoc($chat_result))
	$chat_rows[] = $chat_row;
$chat_rows = array_reverse($chat_rows);

?>
<div id="idx1" class="blocktable">
	<h2><span>Chat</span></h2>
	<div class="box">
		<div class="inbox">
			<div id="ajaxChatChatList">
<?php if (empty($chat_rows)): ?>
				<div class="chat-empty">No messages yet — say hello.</div>
<?php else: ?>
<?php foreach ($chat_rows as $chat_row): ?>
				<div class="chat-row">
					<span class="chat-time"><?php echo format_time(strtotime($chat_row['dateTime'])) ?></span>
<?php
	if ((int)$chat_row['userID'] > 1)
		$chat_name = colorize_group($chat_row['userName'], (int)$chat_row['group_id'], (int)$chat_row['userID']);
	else
		$chat_name = '<span class="guest">'.pun_htmlspecialchars($chat_row['userName']).'</span>';
?>
					<span class="chat-name"><?php echo $chat_name; ?></span>
					<span class="chat-text"><?php echo nl2br(pun_htmlspecialchars($chat_row['text'])) ?></span>
				</div>
<?php endforeach; ?>
<?php endif; ?>
			</div>
<?php if (!$pun_user['is_guest']): ?>
			<form id="ajaxChatInputFieldContainer" method="post" action="index.php">
				<input type="hidden" name="chat_send" value="1" />
				<input type="hidden" name="csrf_token" value="<?php echo pun_csrf_token() ?>" />
				<label for="ajaxChatInputField">Message</label>
				<input id="ajaxChatInputField" type="text" name="chat_message" maxlength="500" autocomplete="off" />
				<button id="ajaxChatSend" type="submit">Send</button>
			</form>
<?php else: ?>
			<div id="ajaxChatInputFieldContainer"><span class="chat-empty"><a href="login.php">Login</a> to join the chat.</span></div>
<?php endif; ?>
		</div>
	</div>
</div>
