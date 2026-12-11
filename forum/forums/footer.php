<?php

/**
 * Copyright (C) 2008-2012 FluxBB
 * based on code by Rickard Andersson copyright (C) 2002-2008 PunBB
 * License: http://www.gnu.org/licenses/gpl.html GPL version 2 or higher
 */

// Make sure no one attempts to run this script "directly"
if (!defined('PUN'))
	exit;

$tpl_temp = trim(ob_get_contents());
$tpl_main = str_replace('<pun_main>', $tpl_temp, $tpl_main);
ob_end_clean();
// END SUBST - <pun_main>


// START SUBST - <pun_footer>
ob_start();

?>
<div id="brdfooter" class="block">
	<h2><span><?php echo $lang_common['Board footer'] ?></span></h2>
	<div class="box">
<?php

if (isset($footer_style) && ($footer_style == 'viewforum' || $footer_style == 'viewtopic') && $is_admmod)
{
	echo "\t\t".'<div id="modcontrols" class="inbox">'."\n";

	$token_url = '&amp;csrf_token='.pun_csrf_token();

	if ($footer_style == 'viewforum')
	{
		echo "\t\t\t".'<dl>'."\n";
		echo "\t\t\t\t".'<dt><strong>'.$lang_forum['Mod controls'].'</strong></dt>'."\n";
		echo "\t\t\t\t".'<dd><span><a href="moderate.php?fid='.$forum_id.'&amp;p='.$p.'">'.$lang_common['Moderate forum'].'</a></span></dd>'."\n";
		echo "\t\t\t".'</dl>'."\n";
	}
	else if ($footer_style == 'viewtopic')
	{
		echo "\t\t\t".'<dl>'."\n";
		echo "\t\t\t\t".'<dt><strong>'.$lang_topic['Mod controls'].'</strong></dt>'."\n";
		echo "\t\t\t\t".'<dd><span><a href="moderate.php?fid='.$forum_id.'&amp;tid='.$id.'&amp;p='.$p.'">'.$lang_common['Moderate topic'].'</a>'.($num_pages > 1 ? ' (<a href="moderate.php?fid='.$forum_id.'&amp;tid='.$id.'&amp;action=all">'.$lang_common['All'].'</a>)' : '').'</span></dd>'."\n";
		echo "\t\t\t\t".'<dd><span><a href="moderate.php?fid='.$forum_id.'&amp;move_topics='.$id.'">'.$lang_common['Move topic'].'</a></span></dd>'."\n";

		if ($cur_topic['closed'] == '1')
			echo "\t\t\t\t".'<dd><span><a href="moderate.php?fid='.$forum_id.'&amp;open='.$id.$token_url.'">'.$lang_common['Open topic'].'</a></span></dd>'."\n";
		else
			echo "\t\t\t\t".'<dd><span><a href="moderate.php?fid='.$forum_id.'&amp;close='.$id.$token_url.'">'.$lang_common['Close topic'].'</a></span></dd>'."\n";

		if ($cur_topic['sticky'] == '1')
			echo "\t\t\t\t".'<dd><span><a href="moderate.php?fid='.$forum_id.'&amp;unstick='.$id.$token_url.'">'.$lang_common['Unstick topic'].'</a></span></dd>'."\n";
		else
			echo "\t\t\t\t".'<dd><span><a href="moderate.php?fid='.$forum_id.'&amp;stick='.$id.$token_url.'">'.$lang_common['Stick topic'].'</a></span></dd>'."\n";

		echo "\t\t\t".'</dl>'."\n";
	}

	echo "\t\t\t".'<div class="clearer"></div>'."\n\t\t".'</div>'."\n";
}

?>
		<div id="brdfooternav" class="inbox">

			<?php

echo "\t\t\t".'<div class="conl">'."\t\t<p><strong>sensecore</strong> &copy; 2026 &middot; developed by finallyexploit</p>
			<ul>
				<li><span><a href='tos.php'>terms and conditions / privacy policy</a></span></li>
			</ul>\n";

echo "\t\t\t".'</div>'."\n";

?>
			<div class="clearer"></div>
		</div>
	</div>
</div>
<script type="text/javascript">
(function(){
	var key = 'sc_snow';
	var btn = document.getElementById('sc-snow-toggle');
	var enabled = true;
	try { enabled = localStorage.getItem(key) !== '0'; } catch(e) {}

	var canvas = document.createElement('canvas');
	canvas.id = 'sc-snow-canvas';
	document.body.appendChild(canvas);
	var ctx = canvas.getContext ? canvas.getContext('2d') : null;
	var flakes = [], raf = null, w = 0, h = 0;

	function resize(){
		w = canvas.width = window.innerWidth;
		h = canvas.height = window.innerHeight;
	}
	function initFlakes(){
		flakes = [];
		var count = Math.min(60, Math.max(28, Math.floor(w / 28)));
		for (var i = 0; i < count; i++){
			flakes.push({
				x: Math.random() * w,
				y: Math.random() * h,
				r: 1.0 + Math.random() * 1.5,
				vy: 0.55 + Math.random() * 0.85,
				vx: -(0.45 + Math.random() * 0.85),
				a: 0.25 + Math.random() * 0.45,
				s: Math.random() * Math.PI * 2
			});
		}
	}
	function tick(){
		if (!enabled || !ctx) return;
		ctx.clearRect(0, 0, w, h);
		for (var i = 0; i < flakes.length; i++){
			var f = flakes[i];
			f.s += 0.02;
			f.x += f.vx + Math.sin(f.s) * 0.15;
			f.y += f.vy;
			if (f.y > h + 4) { f.y = -4; f.x = Math.random() * (w + 120); }
			if (f.x < -4) { f.x = w + 4; }
			ctx.beginPath();
			ctx.arc(f.x, f.y, f.r, 0, Math.PI * 2);
			ctx.fillStyle = 'rgba(220,235,255,' + f.a + ')';
			ctx.fill();
		}
		raf = window.requestAnimationFrame(tick);
	}
	function sync(){
		if (btn){
			btn.className = enabled ? 'is-on' : '';
			btn.setAttribute('aria-pressed', enabled ? 'true' : 'false');
		}
		canvas.style.display = enabled ? 'block' : 'none';
		if (raf){ window.cancelAnimationFrame(raf); raf = null; }
		if (enabled && ctx){
			resize();
			if (!flakes.length) initFlakes();
			raf = window.requestAnimationFrame(tick);
		}
	}
	if (btn){
		btn.addEventListener('click', function(e){
			if (e && e.preventDefault) e.preventDefault();
			enabled = !enabled;
			try { localStorage.setItem(key, enabled ? '1' : '0'); } catch(e) {}
			sync();
		});
	}
	window.addEventListener('resize', function(){ if (enabled) resize(); });
	sync();
})();
</script>
<?php

// Display debug info (if enabled/defined)
if (defined('PUN_DEBUG'))
{
	echo '<p id="debugtime">[ ';

	// Calculate script generation time
	$time_diff = sprintf('%.3f', get_microtime() - $pun_start);
	echo sprintf($lang_common['Querytime'], $time_diff, $db->get_num_queries());

	if (function_exists('memory_get_usage'))
	{
		echo ' - '.sprintf($lang_common['Memory usage'], file_size(memory_get_usage()));

		if (function_exists('memory_get_peak_usage'))
			echo ' '.sprintf($lang_common['Peak usage'], file_size(memory_get_peak_usage()));
	}

	echo ' ]</p>'."\n";
}


// End the transaction
$db->end_transaction();

// Display executed queries (if enabled)
if (defined('PUN_SHOW_QUERIES'))
	display_saved_queries();

$tpl_temp = trim(ob_get_contents());
$tpl_main = str_replace('<pun_footer>', $tpl_temp, $tpl_main);
ob_end_clean();
// END SUBST - <pun_footer>


// Close the db connection (and free up any result data)
$db->close();

// Spit out the page
exit($tpl_main);
