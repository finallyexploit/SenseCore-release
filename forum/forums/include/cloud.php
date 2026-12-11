<?php

/**
 * SenseCore cloud helpers: forum topics become cloud config/Lua items.
 * A topic in forum 6 (Configs) or 10 (Lua) gets a server generated code and
 * the first post body is stored as the downloadable payload.
 */

if (!defined('PUN'))
	exit;

function sc_cloud_kind($forum_id)
{
	$forum_id = (int)$forum_id;
	if ($forum_id === 6)
		return 'cfg';
	if ($forum_id === 10)
		return 'lua';
	return '';
}

function sc_cloud_code_valid($code)
{
	return (bool)preg_match('/^(CFG|LUA)-[A-Z0-9]{6}$/', strtoupper(trim((string)$code)));
}

function sc_cloud_code_taken($db, $code)
{
	$result = $db->query('SELECT 1 FROM '.$db->prefix.'sc_cloud_items WHERE code=\''.$db->escape($code).'\' LIMIT 1') or error('Unable to check cloud code', __FILE__, __LINE__, $db->error());
	return (bool)$db->num_rows($result);
}

function sc_cloud_generate_code($db, $kind)
{
	$prefix = ($kind === 'lua') ? 'LUA-' : 'CFG-';
	$alphabet = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789';
	for ($attempt = 0; $attempt < 40; ++$attempt)
	{
		$code = $prefix;
		for ($i = 0; $i < 6; ++$i)
			$code .= $alphabet[random_int(0, strlen($alphabet) - 1)];
		if (!sc_cloud_code_taken($db, $code))
			return $code;
	}
	error('Unable to allocate a cloud code', __FILE__, __LINE__);
}

function sc_cloud_topic_item($db, $topic_id)
{
	$result = $db->query('SELECT * FROM '.$db->prefix.'sc_cloud_items WHERE topic_id='.(int)$topic_id.' LIMIT 1') or error('Unable to fetch cloud item', __FILE__, __LINE__, $db->error());
	return $db->num_rows($result) ? $db->fetch_assoc($result) : null;
}

/**
 * Store the topic body as the cloud payload. Returns the item row or null.
 */
function sc_cloud_publish_topic($db, $topic_id, $forum_id, $user_id, $title, $body, $code)
{
	$kind = sc_cloud_kind($forum_id);
	if ($kind === '')
		return null;

	$code = strtoupper(trim((string)$code));
	if (!sc_cloud_code_valid($code) || sc_cloud_code_taken($db, $code))
		$code = sc_cloud_generate_code($db, $kind);

	if ($kind === 'lua')
	{
		if (strlen($body) > 256 * 1024)
			error('Lua script is too large (max 256 KB)', __FILE__, __LINE__);
		if (preg_match('/(os\s*\.\s*(execute|remove|rename|getenv|setlocale)|io\s*\.\s*(popen|open|tmpfile)|package\s*\.\s*(loadlib|cpath)|debug\s*\.\s*(getinfo|getlocal|setlocal|getupvalue|setupvalue|sethook|getregistry)|dofile|loadfile|loadstring|_G\s*\[)/i', $body))
			error('Lua script contains forbidden system calls', __FILE__, __LINE__);
	}
	else if (strlen($body) > 1024 * 1024)
		error('Cloud config is too large (max 1 MB)', __FILE__, __LINE__);

	$extension = ($kind === 'lua') ? 'lua' : 'cfg';
	$filename = strtolower($code).'.'.$extension;
	$title = trim((string)$title);
	if ($title === '')
		$title = $code;
	if (function_exists('mb_substr'))
		$title = mb_substr($title, 0, 120, 'UTF-8');
	else
		$title = substr($title, 0, 120);

	$db->query('INSERT INTO '.$db->prefix.'sc_cloud_items (user_id, kind, title, description, filename, size, sha256, code, topic_id) VALUES('.(int)$user_id.', \''.$db->escape($kind).'\', \''.$db->escape($title).'\', \'\', \''.$db->escape($filename).'\', 0, \'\', \''.$db->escape($code).'\', '.(int)$topic_id.')') or error('Unable to publish cloud item', __FILE__, __LINE__, $db->error());
	$item_id = $db->insert_id();

	$directory = PUN_ROOT.'../cloud/'.$kind;
	if (!is_dir($directory))
		@mkdir($directory, 0775, true);
	$path = $directory.'/'.$item_id.'_'.$filename;
	$written = @file_put_contents($path, $body);
	if ($written === false)
	{
		$db->query('DELETE FROM '.$db->prefix.'sc_cloud_items WHERE id='.$item_id);
		error('Unable to store the cloud payload', __FILE__, __LINE__);
	}

	$size = (int)$written;
	$sha256 = hash('sha256', $body);
	$db->query('UPDATE '.$db->prefix.'sc_cloud_items SET size='.$size.', sha256=\''.$db->escape($sha256).'\' WHERE id='.$item_id) or error('Unable to finalize cloud item', __FILE__, __LINE__, $db->error());

	return array(
		'id' => $item_id,
		'code' => $code,
		'kind' => $kind,
		'filename' => $filename,
		'size' => $size,
		'sha256' => $sha256,
	);
}

function sc_cloud_is_subscribed($db, $user_id, $item_id)
{
	$result = $db->query('SELECT 1 FROM '.$db->prefix.'sc_cloud_subs WHERE user_id='.(int)$user_id.' AND item_id='.(int)$item_id.' LIMIT 1') or error('Unable to check cloud subscription', __FILE__, __LINE__, $db->error());
	return (bool)$db->num_rows($result);
}

function sc_cloud_toggle_subscription($db, $user_id, $item_id)
{
	if (sc_cloud_is_subscribed($db, $user_id, $item_id))
		$db->query('DELETE FROM '.$db->prefix.'sc_cloud_subs WHERE user_id='.(int)$user_id.' AND item_id='.(int)$item_id) or error('Unable to remove cloud subscription', __FILE__, __LINE__, $db->error());
	else
		$db->query('INSERT IGNORE INTO '.$db->prefix.'sc_cloud_subs (user_id, item_id) VALUES('.(int)$user_id.', '.(int)$item_id.')') or error('Unable to add cloud subscription', __FILE__, __LINE__, $db->error());
}
