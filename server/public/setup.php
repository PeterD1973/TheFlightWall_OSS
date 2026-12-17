<?php
// One-off setup page. Upload it, edit SETUP_KEY below BEFORE uploading, open it, then DELETE it.
// It refuses to run while SETUP_KEY is unchanged, and once config.php exists.
if (!defined('PHP_VERSION_ID') || PHP_VERSION_ID < 80100) {
    header('HTTP/1.1 500 Internal Server Error');
    header('Content-Type: text/plain');
    echo "FlightWall needs PHP 8.1 or newer; this server is running " . PHP_VERSION . ".\n";
    exit;
}

const SETUP_KEY = 'CHANGE-ME';

header('Content-Type: text/html; charset=utf-8');
header('Cache-Control: no-store');
header('X-Robots-Tag: noindex');

function e($s) { return htmlspecialchars((string)$s, ENT_QUOTES | ENT_SUBSTITUTE, 'UTF-8'); }
function done($title, $html) {
    echo '<!doctype html><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>' . e($title)
        . '</title><body style="font:15px/1.5 system-ui,sans-serif;max-width:760px;margin:30px auto;padding:0 16px"><h1>' . e($title) . '</h1>' . $html . '</body>';
    exit;
}

if (SETUP_KEY === 'CHANGE-ME' || strlen(SETUP_KEY) < 12) {
    done('Setup is locked', '<p>Edit <code>SETUP_KEY</code> near the top of this file to a long random string (at least 12 characters), upload it again, and open <code>setup.php?key=...</code>.</p>');
}
$given = isset($_REQUEST['key']) ? (string)$_REQUEST['key'] : '';
if (!hash_equals(SETUP_KEY, $given)) {
    done('Setup', '<p>Open this page as <code>setup.php?key=YOUR-SETUP-KEY</code>.</p>');
}

$app = getenv('FLIGHTWALL_APP');
if (!$app) {
    $app = dirname(__DIR__, 2) . '/flightwall-app';
}
$live = __DIR__;
$config = $app . '/config.php';

if (is_file($config)) {
    done('Already set up', '<p><code>config.php</code> already exists, so this page does nothing. <strong>Delete setup.php from the server now.</strong></p>'
        . '<p>To start over, delete <code>' . e($config) . '</code> first.</p>');
}

$checks = array();
$checks[] = array('PHP ' . PHP_VERSION, true);
foreach (array('openssl', 'pdo_sqlite', 'zip', 'hash', 'json') as $x) {
    $checks[] = array("extension $x", extension_loaded($x));
}
$parent = dirname($app);
$checks[] = array('can create ' . $app, is_dir($app) || is_writable($parent));
$srcOk = is_file($app . '/src/bootstrap.php');
$why = '';
if (!$srcOk) {
    $why = ' (looked for ' . $app . '/src/bootstrap.php; ';
    if (!is_dir($app)) {
        $why .= 'PHP cannot see a folder at ' . $app . '. The folder ' . $parent . ' holds: '
            . implode(', ', array_slice(array_diff((array)@scandir($parent), array('.', '..')), 0, 30));
        $found = array();
        $home = dirname($parent, 2);
        foreach ((array)glob($home . '/{,*/,*/*/,*/*/*/,*/*/*/*/,*/*/*/*/*/}src/bootstrap.php', GLOB_BRACE) as $hit) {
            $found[dirname($hit, 2)] = true;
        }
        $why .= $found ? '. The app code (src/bootstrap.php) WAS found inside: ' . implode(', ', array_keys($found))
            : '. src/bootstrap.php was not found anywhere under ' . $home;
    } elseif (!is_dir($app . '/src')) {
        $why .= 'the app folder holds: ' . implode(', ', array_diff((array)scandir($app), array('.', '..')));
    } else {
        $why .= 'src/ holds: ' . implode(', ', array_slice(array_diff((array)scandir($app . '/src'), array('.', '..')), 0, 12));
    }
    $why .= ')';
}
$checks[] = array('app code is uploaded: ' . $app . '/src/bootstrap.php' . $why, $srcOk);
$docroot = isset($_SERVER['DOCUMENT_ROOT']) ? (string)realpath($_SERVER['DOCUMENT_ROOT']) : '';
$appReal = (string)realpath($app);
$inWeb = $docroot !== '' && $appReal !== '' && strncmp($appReal . '/', $docroot . '/', strlen($docroot) + 1) === 0;
$checks[] = array('the app folder is OUTSIDE the web root (it holds the database and password hash)' . ($inWeb ? ': ' . $appReal . ' is inside ' . $docroot . '; move it up one level, beside public_html' : ''), !$inWeb);
$checks[] = array('this folder is writable by PHP (needed to publish files here)', is_writable($live));
$allOk = true;
$list = '<ul>';
foreach ($checks as $c) {
    $allOk = $allOk && $c[1];
    $list .= '<li>' . ($c[1] ? 'OK' : '<strong>PROBLEM</strong>') . ': ' . e($c[0]) . '</li>';
}
$list .= '</ul>';

if ($_SERVER['REQUEST_METHOD'] !== 'POST') {
    done('FlightWall setup', $list . ($allOk ? '' : '<p>Fix the problems above, then reload.</p>')
        . '<form method="post"><input type="hidden" name="key" value="' . e($given) . '">'
        . '<p><label>Admin password (12+ characters)<br><input type="password" name="pw" minlength="12" required style="width:320px"></label></p>'
        . '<p><label>How often the walls poll, in hours<br><input name="hours" value="6" size="4"></label></p>'
        . '<p><button' . ($allOk ? '' : ' disabled') . '>Create config.php</button></p></form>');
}

$pw = isset($_POST['pw']) ? (string)$_POST['pw'] : '';
if (strlen($pw) < 12) {
    done('Password too short', '<p>Use at least 12 characters. <a href="?key=' . e(urlencode($given)) . '">Back</a></p>');
}
$hours = max(0.25, min(168, (float)(isset($_POST['hours']) ? $_POST['hours'] : 6)));
$reportKey = bin2hex(random_bytes(24));
$values = array(
    'live_dir' => $live,
    'admin_hash' => password_hash($pw, PASSWORD_DEFAULT),
    'report_key' => $reportKey,
    'poll_interval_s' => (int)round($hours * 3600),
);
$text = "<?php\n// Written by setup.php. Keep this file private.\nreturn " . var_export($values, true) . ";\n";

foreach (array($app, $app . '/var') as $d) {
    if (!is_dir($d) && !@mkdir($d, 0750, true)) {
        done('Could not create a folder', '<p>' . e($d) . ' could not be created. Create it in the File Manager and reload.</p>');
    }
}
if (@file_put_contents($config, $text, LOCK_EX) === false) {
    done('Could not write config.php', '<p>Save this as <code>' . e($config) . '</code> yourself:</p><pre style="white-space:pre-wrap;word-break:break-all">' . e($text) . '</pre>');
}
@chmod($config, 0640);
done('Done', '<p><code>config.php</code> is written to <code>' . e($config) . '</code>.</p>'
    . '<p><strong>Report key (shown once; enter it on each wall):</strong></p><pre style="word-break:break-all">' . e($reportKey) . '</pre>'
    . '<p>It is also stored in config.php if you lose it.</p>'
    . '<p><strong>Now delete setup.php (and diag.php) from the server.</strong> Then sign in at <code>admin/</code>.</p>');
