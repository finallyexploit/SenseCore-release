<?php
/**
 * Discord account linking.
 *
 * GET  discord.php            -> sends the user to Discord (OAuth2)
 * GET  discord.php?code=...   -> callback: stores the Discord id, pulls the user
 *                                into the guild and grants the Authorized role
 * GET  discord.php?unlink=1   -> removes the link
 *
 * Settings live in sensecore/config/discord.php (outside the docroot).
 */

define('PUN_ROOT', dirname(__FILE__).'/');
require PUN_ROOT.'include/common.php';

if (session_status() !== PHP_SESSION_ACTIVE)
	session_start();

if ($pun_user['is_guest'])
	message($lang_common['Not logged in'], false, '403 Forbidden');

$config_path = dirname(PUN_ROOT, 2).'/config/discord.php';
if (!is_file($config_path))
	message('Discord integration is not configured yet.');
$sc_discord = require $config_path;

function sc_discord_http($method, $url, array $headers, $body = null)
{
	$ch = curl_init($url);
	curl_setopt($ch, CURLOPT_RETURNTRANSFER, true);
	curl_setopt($ch, CURLOPT_CUSTOMREQUEST, $method);
	curl_setopt($ch, CURLOPT_HTTPHEADER, $headers);
	curl_setopt($ch, CURLOPT_TIMEOUT, 20);
	if ($body !== null)
		curl_setopt($ch, CURLOPT_POSTFIELDS, $body);
	$raw = curl_exec($ch);
	$code = (int)curl_getinfo($ch, CURLINFO_HTTP_CODE);
	curl_close($ch);
	return array($code, $raw === false ? '' : $raw);
}

/* ---------------------------------------------------------------- unlink */

if (isset($_GET['unlink']))
{
	check_csrf(isset($_GET['csrf_token']) ? $_GET['csrf_token'] : '');
	$db->query('UPDATE '.$db->prefix.'users SET discord=NULL, discord_ip=NULL WHERE id='.$pun_user['id']) or error('Unable to unlink Discord', __FILE__, __LINE__, $db->error());
	redirect('profile.php?section=discord&amp;id='.$pun_user['id'], 'Discord unlinked');
}

/* ------------------------------------------------------------- no code yet */

if (empty($sc_discord['client_secret']))
	message('Discord linking is not configured yet: the client secret is missing in sensecore/config/discord.php.');

if (!isset($_GET['code']))
{
	if (!function_exists('curl_init'))
		message('The curl extension is required for Discord linking.');

	$state = bin2hex(random_bytes(16));
	$_SESSION['sc_discord_state'] = $state;

	$url = 'https://discord.com/api/oauth2/authorize?'.http_build_query(array(
		'client_id'     => $sc_discord['client_id'],
		'redirect_uri'  => $sc_discord['redirect_uri'],
		'response_type' => 'code',
		'scope'         => 'identify guilds.join',
		'state'         => $state,
		'prompt'        => 'consent',
	));

	header('Location: '.$url);
	exit;
}

/* -------------------------------------------------------------- callback */

if (empty($_GET['state']) || empty($_SESSION['sc_discord_state']) || !hash_equals($_SESSION['sc_discord_state'], $_GET['state']))
{
	unset($_SESSION['sc_discord_state']);
	message('Discord rejected the request (state mismatch). Please try again.');
}
unset($_SESSION['sc_discord_state']);

$form = http_build_query(array(
	'client_id'     => $sc_discord['client_id'],
	'client_secret' => $sc_discord['client_secret'],
	'grant_type'    => 'authorization_code',
	'code'          => $_GET['code'],
	'redirect_uri'  => $sc_discord['redirect_uri'],
));

list($status, $raw) = sc_discord_http('POST', 'https://discord.com/api/oauth2/token',
	array('Content-Type: application/x-www-form-urlencoded'), $form);

$token = json_decode($raw, true);
if ($status !== 200 || empty($token['access_token']))
	message('Discord authorisation failed. Check the client secret and the redirect URI.');

$access_token = $token['access_token'];

list($status, $raw) = sc_discord_http('GET', 'https://discord.com/api/users/@me',
	array('Authorization: Bearer '.$access_token));

$me = json_decode($raw, true);
if ($status !== 200 || empty($me['id']))
	message('Could not read the Discord profile.');

$discord_id = (string)$me['id'];
$uid = (int)$pun_user['id'];

$db->query('UPDATE '.$db->prefix.'users SET discord=\''.$db->escape($discord_id).'\', discord_ip=\''.$db->escape(get_remote_address()).'\' WHERE id='.$uid) or error('Unable to store the Discord id', __FILE__, __LINE__, $db->error());

/* ------------------------------------------- guild membership + role grant */

$bot_headers = array(
	'Authorization: Bot '.$sc_discord['bot_token'],
	'Content-Type: application/json',
);
$guild = $sc_discord['guild_id'];
$role  = $sc_discord['role_id'];
$notice = 'Discord linked';

// 1. Pull the user into the guild when they are not a member yet.
list($status, $raw) = sc_discord_http('GET', 'https://discord.com/api/v10/guilds/'.$guild.'/members/'.$discord_id, $bot_headers);
if ($status == 404)
{
	$join = json_encode(array('access_token' => $access_token));
	list($status, $raw) = sc_discord_http('PUT', 'https://discord.com/api/v10/guilds/'.$guild.'/members/'.$discord_id, $bot_headers, $join);
	if ($status == 201 || $status == 204)
		$notice .= ' and you joined the server';
}

// 2. Grant the Authorized role.
list($status, $raw) = sc_discord_http('PUT', 'https://discord.com/api/v10/guilds/'.$guild.'/members/'.$discord_id.'/roles/'.$role, $bot_headers);
if ($status == 204)
	$notice .= ' - Authorized role granted';
else
	$notice .= ' - join the Discord server to get the Authorized role';

redirect('profile.php?section=discord&amp;id='.$uid, $notice);
