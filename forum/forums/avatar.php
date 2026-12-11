<?php
/**
 * Legacy avatar entry point.
 *
 * The standalone avatar page was removed: uploading now lives inside
 * "Profile -> Personality" next to the avatar preview. Old bookmarks and
 * cached links keep working through this redirect.
 */

define('PUN_ROOT', dirname(__FILE__).'/');
require PUN_ROOT.'include/common.php';

if ($pun_user['is_guest'])
	message($lang_common['Not logged in'], false, '403 Forbidden');

redirect('profile.php?section=personality&amp;id='.$pun_user['id'], 'Avatar settings are on the Personality tab');
