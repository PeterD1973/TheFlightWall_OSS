<?php
declare(strict_types=1);

/*
Purpose: ONE-OFF diagnostics for the FlightWall OTA server. Upload it to the web
host, run it once, read the verdicts, then DELETE IT (there is a button).

It answers the questions docs/OTA-PLAN.md section 6b could not settle from 123
Reg's help pages: PHP limits, whether the signature check we depend on works on
this PHP/OpenSSL build, whether SQLite works and locks, and where `var/` can
live outside the web root.

HOW TO USE
  1. Change DIAG_KEY below to a long random string.
  2. Upload this file to https://<your site>/flightwall/diag.php
  3. Open  https://<your site>/flightwall/diag.php?k=<your key>
  4. Use the page's own curl commands to test uploads and POSTs from your Mac.
  5. Press "Delete diag.php" on the page (or remove the file by hand).

SAFETY. It discloses server paths and settings, so it refuses to run until the
key is changed, never writes anything it does not remove again, and sends
no-store / noindex headers. It never touches any other file.
*/

const DIAG_KEY = 'CHANGE-ME';
const DIAG_VERSION = 1;

// A throwaway key pair and signature, made with `openssl dgst -sha256 -sign` --
// the exact tool the release signer will use. If openssl_verify() accepts this
// here, the upload page's signature check will work on this host.
const VEC_MSG = 'flightwall-diag-vector';
const VEC_PUB = "-----BEGIN PUBLIC KEY-----\n"
    . "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE0NC1Qc+TCNldDbAh979uqr88oxqa\n"
    . "tiT8Ov0jEfYAw4wDGEQ/pD6kQNO7LB9oRdAcQ1eB4Xy/F02+/ZHKDmWAjQ==\n"
    . "-----END PUBLIC KEY-----\n";
const VEC_SIG = 'MEYCIQCbfzosu1ku6GNDWE0OoJYh5MljwrdB3QXltXvmL90j6gIhALCV+OZRXf+lLx9ex9hJAXN9rJV6pCbsVOvEG+kO24eO';

header('Cache-Control: no-store');
header('X-Robots-Tag: noindex, nofollow');

function h(?string $s): string
{
    return htmlspecialchars((string)$s, ENT_QUOTES | ENT_SUBSTITUTE, 'UTF-8');
}

if (DIAG_KEY === 'CHANGE-ME') {
    http_response_code(503);
    header('Content-Type: text/plain; charset=utf-8');
    echo "diag.php is disabled until DIAG_KEY is changed from 'CHANGE-ME' in the file.\n";
    exit;
}

$given = (string)($_GET['k'] ?? $_POST['k'] ?? '');
if (!hash_equals(DIAG_KEY, $given)) {
    http_response_code(403);
    header('Content-Type: text/plain; charset=utf-8');
    echo "Forbidden.\n";
    exit;
}
$K = rawurlencode($given);

// Past the key check, show errors on the page rather than a bare HTTP 500. A
// parse error in this file cannot be caught here; see hello.php advice in the
// project notes for that case.
error_reporting(E_ALL);
ini_set('display_errors', '1');

// --- Self-delete ------------------------------------------------------------
if (($_SERVER['REQUEST_METHOD'] ?? '') === 'POST' && ($_POST['action'] ?? '') === 'delete') {
    header('Content-Type: text/plain; charset=utf-8');
    echo @unlink(__FILE__) ? "diag.php deleted.\n" : "Could not delete diag.php; remove it by hand.\n";
    exit;
}

// --- Echo endpoint: what does a device-style POST look like to this host? ----
// POST/GET ?echo=1&k=...  Returns JSON describing what arrived. This is the
// quickest way to see whether the host's firewall rejects an ESP32-style request.
if (isset($_GET['echo'])) {
    header('Content-Type: application/json');
    $body = (string)file_get_contents('php://input', false, null, 0, 65536);
    $decoded = json_decode($body, true);
    echo json_encode([
        'ok' => true,
        'method' => $_SERVER['REQUEST_METHOD'] ?? '',
        'content_type' => $_SERVER['CONTENT_TYPE'] ?? '',
        'content_length_header' => $_SERVER['CONTENT_LENGTH'] ?? '',
        'body_bytes_read' => strlen($body),
        'json_valid' => $body === '' ? null : (json_last_error() === JSON_ERROR_NONE),
        'json_keys' => is_array($decoded) ? array_slice(array_keys($decoded), 0, 20) : null,
        'user_agent' => $_SERVER['HTTP_USER_AGENT'] ?? '',
        'https' => !empty($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off',
        'protocol' => $_SERVER['SERVER_PROTOCOL'] ?? '',
        'tls' => $_SERVER['SSL_PROTOCOL'] ?? null,
        'server_time_utc' => gmdate('c'),
    ], JSON_UNESCAPED_SLASHES) . "\n";
    exit;
}

// --- Collect checks -----------------------------------------------------------
$CHECKS = [];
function chk(string $status, string $label, string $detail = ''): void
{
    global $CHECKS;
    $CHECKS[] = [$status, $label, $detail]; // PASS | WARN | FAIL | INFO
}

function iniBytes(string $v): int
{
    $v = trim($v);
    if ($v === '') {
        return 0;
    }
    if ($v === '-1') {
        return PHP_INT_MAX;
    }
    $n = (int)$v;
    return match (strtolower(substr($v, -1))) {
        'g' => $n * 1024 ** 3,
        'm' => $n * 1024 ** 2,
        'k' => $n * 1024,
        default => $n,
    };
}

function mb(int $bytes): string
{
    return $bytes === PHP_INT_MAX ? 'unlimited' : round($bytes / 1048576, 1) . ' MB';
}

$docroot = (string)(realpath((string)($_SERVER['DOCUMENT_ROOT'] ?? '')) ?: '');

function outsideWebRoot(string $dir): ?bool
{
    global $docroot;
    if ($docroot === '') {
        return null;
    }
    $d = rtrim($dir, '/') . '/';
    $r = rtrim($docroot, '/') . '/';
    return !str_starts_with($d, $r);
}

/** Create, write, lock and remove a scratch directory inside $dir. */
function probeDir(string $dir): array
{
    $name = rtrim($dir, '/') . '/.fwdiag_' . bin2hex(random_bytes(4));
    if (!@mkdir($name, 0700)) {
        return [false, 'cannot create a directory here'];
    }
    $f = $name . '/t.txt';
    $notes = [];
    $ok = true;
    if (@file_put_contents($f, 'x') !== 1) {
        $ok = false;
        $notes[] = 'cannot write a file';
    } else {
        $h = @fopen($f, 'r+');
        if ($h === false) {
            $ok = false;
            $notes[] = 'cannot reopen the file';
        } else {
            $notes[] = @flock($h, LOCK_EX) ? 'flock works' : 'flock NOT supported';
            fclose($h);
        }
        if (@rename($f, $name . '/u.txt')) {
            $notes[] = 'rename works';
            $f = $name . '/u.txt';
        } else {
            $ok = false;
            $notes[] = 'rename FAILED';
        }
    }
    @unlink($f);
    @rmdir($name);
    if (is_dir($name)) {
        $notes[] = 'WARNING: scratch directory could not be removed: ' . $name;
    }
    return [$ok, implode('; ', $notes)];
}

// 1. PHP and extensions
try {
    chk(PHP_VERSION_ID >= 80100 ? 'PASS' : 'FAIL', 'PHP version', PHP_VERSION . ' (' . PHP_SAPI . '); the app needs 8.1 or newer');
    $need = ['pdo_sqlite', 'zip', 'openssl', 'hash', 'json'];
    $want = ['sqlite3', 'mbstring', 'curl', 'fileinfo', 'pdo_mysql'];
    foreach ($need as $e) {
        chk(extension_loaded($e) ? 'PASS' : 'FAIL', "extension $e", 'required');
    }
    $missing = array_filter($want, fn($e) => !extension_loaded($e));
    chk('INFO', 'optional extensions', 'present: ' . implode(', ', array_diff($want, $missing))
        . ($missing ? ' | absent: ' . implode(', ', $missing) : ''));
    chk('INFO', 'OpenSSL', defined('OPENSSL_VERSION_TEXT') ? OPENSSL_VERSION_TEXT : 'unknown');
    chk(function_exists('hash_hmac') && in_array('sha256', hash_algos(), true) ? 'PASS' : 'FAIL', 'SHA-256 and HMAC', 'device reports are authenticated with HMAC-SHA256');
} catch (Throwable $e) {
    chk('FAIL', 'PHP/extension checks', $e->getMessage());
}

// 2. The signature check the whole trust model rests on
try {
    if (function_exists('openssl_verify')) {
        $sig = base64_decode(VEC_SIG, true);
        $good = openssl_verify(VEC_MSG, (string)$sig, VEC_PUB, OPENSSL_ALGO_SHA256);
        $bad = openssl_verify(VEC_MSG . 'x', (string)$sig, VEC_PUB, OPENSSL_ALGO_SHA256);
        $err = '';
        while (($m = openssl_error_string()) !== false) {
            $err .= ' ' . $m;
        }
        chk($good === 1 ? 'PASS' : 'FAIL', 'ECDSA P-256 verify of an openssl-CLI signature',
            'genuine => ' . var_export($good, true) . ' (want 1)' . ($err !== '' ? ' | openssl:' . trim($err) : ''));
        chk($bad === 0 ? 'PASS' : 'FAIL', 'tampered message is rejected', 'tampered => ' . var_export($bad, true) . ' (want 0)');
    } else {
        chk('FAIL', 'openssl_verify()', 'function missing or disabled');
    }
} catch (Throwable $e) {
    chk('FAIL', 'signature test', $e->getMessage());
}

// 3. Upload and execution limits
try {
    $up = iniBytes((string)ini_get('upload_max_filesize'));
    $post = iniBytes((string)ini_get('post_max_size'));
    $mem = iniBytes((string)ini_get('memory_limit'));
    chk(ini_get('file_uploads') ? 'PASS' : 'WARN', 'file_uploads', (string)ini_get('file_uploads'));
    chk($up >= 4 * 1048576 ? 'PASS' : 'WARN', 'upload_max_filesize', ini_get('upload_max_filesize') . ' (' . mb($up) . '); a release zip is ~1.5 MB, aim for 4 MB+'
        . ($up < 4 * 1048576 ? ' | too low is workable: publish from var/incoming/ instead (plan 6b)' : ''));
    chk($post >= $up ? 'PASS' : 'WARN', 'post_max_size', ini_get('post_max_size') . ' (' . mb($post) . '); must be at least upload_max_filesize');
    chk($mem >= 64 * 1048576 ? 'PASS' : 'WARN', 'memory_limit', ini_get('memory_limit') . ' (' . mb($mem) . ')');
    chk('INFO', 'max_execution_time', (string)ini_get('max_execution_time') . ' s');
    chk('INFO', 'max_file_uploads', (string)ini_get('max_file_uploads'));
    $tmp = (string)(ini_get('upload_tmp_dir') ?: sys_get_temp_dir());
    chk(is_writable($tmp) ? 'PASS' : 'FAIL', 'upload temp dir', $tmp . (is_writable($tmp) ? ' (writable)' : ' (NOT writable)'));
    $df = (string)ini_get('disable_functions');
    chk('INFO', 'disable_functions', $df !== '' ? $df : '(none)');
    $ob = (string)ini_get('open_basedir');
    chk($ob === '' ? 'PASS' : 'WARN', 'open_basedir', $ob !== '' ? $ob . ' | var/ must live inside these paths' : '(not set)');
    chk('INFO', 'php.ini in use', (string)(php_ini_loaded_file() ?: '(none)') . ' | user ini file name: ' . ini_get('user_ini.filename'));
    chk('INFO', 'exec()/shell available', (function_exists('exec') && !in_array('exec', array_map('trim', explode(',', $df)), true)) ? 'yes' : 'no (not needed)');
} catch (Throwable $e) {
    chk('FAIL', 'ini checks', $e->getMessage());
}

// 4. Where things live, and where var/ can go
$candidates = [];
try {
    chk('INFO', 'document root', $docroot !== '' ? $docroot : '(unknown)');
    chk('INFO', 'this script', __FILE__);
    $dir = __DIR__;
    for ($i = 0; $i < 6; $i++) {
        $out = outsideWebRoot($dir);
        [$ok, $note] = is_writable($dir) ? probeDir($dir) : [false, 'not writable'];
        $where = $out === null ? 'web-root status unknown' : ($out ? 'OUTSIDE the web root' : 'inside the web root');
        chk($ok ? ($out === false ? 'INFO' : 'PASS') : 'INFO', 'directory ' . $dir, $where . ' | ' . ($ok ? 'writable: ' . $note : $note));
        if ($ok && $out === true) {
            $candidates[] = $dir;
        }
        $parent = dirname($dir);
        if ($parent === $dir) {
            break;
        }
        $dir = $parent;
    }
    chk($candidates ? 'PASS' : 'FAIL', 'a writable place for var/ outside the web root',
        $candidates ? 'best choice: ' . $candidates[0] . '/flightwall-var (first writable directory above the web root)'
            : 'none found among the parents of this script; ask 123 Reg or use a .htaccess deny (weaker)');
    $free = @disk_free_space(__DIR__);
    chk('INFO', 'free disk space here', $free === false ? 'unknown' : mb((int)$free));
} catch (Throwable $e) {
    chk('FAIL', 'path checks', $e->getMessage());
}

// 5. SQLite: works, and locks
try {
    if (extension_loaded('pdo_sqlite')) {
        $where = $candidates[0] ?? (is_writable(__DIR__) ? __DIR__ : sys_get_temp_dir());
        $db = rtrim($where, '/') . '/.fwdiag_' . bin2hex(random_bytes(4)) . '.sqlite';
        $a = $b = null;
        try {
            $opt = [PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION];
            $a = new PDO('sqlite:' . $db, null, null, $opt);
            $a->exec('CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT)');
            $a->prepare('INSERT INTO t(v) VALUES (?)')->execute(['hello']);
            $row = $a->query('SELECT v FROM t')->fetchColumn();
            $ver = $a->query('SELECT sqlite_version()')->fetchColumn();
            $jm = $a->query('PRAGMA journal_mode')->fetchColumn();
            chk($row === 'hello' ? 'PASS' : 'FAIL', 'SQLite create/insert/select', 'SQLite ' . $ver . ' in ' . $where . '; default journal_mode=' . $jm);

            $b = new PDO('sqlite:' . $db, null, null, $opt);
            $b->exec('PRAGMA busy_timeout=0');
            $a->exec('BEGIN IMMEDIATE');
            try {
                $b->exec("INSERT INTO t(v) VALUES ('second')");
                chk('WARN', 'SQLite write locking', 'a second connection wrote while the first held a write lock: locking is NOT enforced on this filesystem');
            } catch (PDOException $e) {
                chk('PASS', 'SQLite write locking', 'a competing writer was refused as it should be');
            }
            $a->exec('ROLLBACK');

            $w = (string)$a->query('PRAGMA journal_mode=WAL')->fetchColumn();
            $a->query('PRAGMA journal_mode=DELETE')->fetchColumn();
            chk('INFO', 'SQLite WAL mode', 'switch to WAL returned "' . $w . '" (the plan uses the default journal anyway)');
        } finally {
            $a = $b = null;
            foreach (['', '-wal', '-shm', '-journal'] as $s) {
                @unlink($db . $s);
            }
        }
    } else {
        chk('FAIL', 'SQLite', 'pdo_sqlite is not loaded');
    }
} catch (Throwable $e) {
    chk('FAIL', 'SQLite test', $e->getMessage());
}

// 6. Upload probe result (if the form below was just used)
if (($_SERVER['REQUEST_METHOD'] ?? '') === 'POST' && isset($_FILES['probe'])) {
    $f = $_FILES['probe'];
    $codes = [
        UPLOAD_ERR_OK => 'ok', UPLOAD_ERR_INI_SIZE => 'exceeds upload_max_filesize',
        UPLOAD_ERR_FORM_SIZE => 'exceeds form size', UPLOAD_ERR_PARTIAL => 'partial upload',
        UPLOAD_ERR_NO_FILE => 'no file', UPLOAD_ERR_NO_TMP_DIR => 'no temp dir',
        UPLOAD_ERR_CANT_WRITE => 'cannot write temp file', UPLOAD_ERR_EXTENSION => 'blocked by an extension',
    ];
    $e = (int)($f['error'] ?? -1);
    chk($e === UPLOAD_ERR_OK ? 'PASS' : 'FAIL', 'upload probe', ($codes[$e] ?? "error $e") . '; received ' . (int)($f['size'] ?? 0) . ' bytes of "' . ($f['name'] ?? '') . '"');
} elseif (($_SERVER['REQUEST_METHOD'] ?? '') === 'POST' && empty($_FILES) && (int)($_SERVER['CONTENT_LENGTH'] ?? 0) > 0) {
    chk('FAIL', 'upload probe', 'a ' . (int)$_SERVER['CONTENT_LENGTH'] . '-byte POST arrived with no files and no fields: it was larger than post_max_size, or was dropped by the host');
}

// 7. How this request looked
$https = !empty($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off';
chk($https ? 'PASS' : 'WARN', 'HTTPS', $https ? 'this request arrived over HTTPS' : 'this request was plain HTTP; the walls will use HTTPS');
chk('INFO', 'web server', (string)($_SERVER['SERVER_SOFTWARE'] ?? 'unknown') . ' | ' . (string)($_SERVER['SERVER_PROTOCOL'] ?? '') . ' | TLS: ' . (string)($_SERVER['SSL_PROTOCOL'] ?? 'not reported by the server'));
chk('INFO', 'your User-Agent', (string)($_SERVER['HTTP_USER_AGENT'] ?? '(none)'));
chk('INFO', 'server clock', gmdate('Y-m-d H:i:s') . ' UTC | PHP timezone ' . date_default_timezone_get());

$fails = count(array_filter($CHECKS, fn($c) => $c[0] === 'FAIL'));
$warns = count(array_filter($CHECKS, fn($c) => $c[0] === 'WARN'));

$scheme = $https ? 'https' : 'http';
$self = $scheme . '://' . (string)($_SERVER['HTTP_HOST'] ?? 'HOST') . strtok((string)($_SERVER['REQUEST_URI'] ?? '/diag.php'), '?');

header('Content-Type: text/html; charset=utf-8');
?>
<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="robots" content="noindex">
<title>FlightWall host diagnostics</title>
<style>
 body{font:15px/1.45 system-ui,sans-serif;margin:2rem auto;max-width:62rem;padding:0 1rem;color:#1a1a1a}
 table{border-collapse:collapse;width:100%} td,th{padding:.35rem .5rem;border-bottom:1px solid #ddd;vertical-align:top;text-align:left}
 .PASS{color:#0a6b2a;font-weight:600}.WARN{color:#8a5a00;font-weight:600}.FAIL{color:#b00020;font-weight:700}.INFO{color:#555}
 code,pre{background:#f3f3f3;padding:.1rem .3rem;border-radius:3px;font-size:13px} pre{padding:.6rem;overflow:auto}
 .sum{padding:.6rem .8rem;border-radius:6px;margin:1rem 0;background:#f3f3f3}
 td:first-child{white-space:nowrap}
</style></head><body>
<h1>FlightWall host diagnostics <small style="font-weight:400">v<?= DIAG_VERSION ?></small></h1>
<div class="sum"><strong><?= $fails ?> failed</strong>, <strong><?= $warns ?> warning<?= $warns === 1 ? '' : 's' ?></strong>.
 Copy this whole page (or screenshot it) back to the project, then delete the file.</div>

<table>
<tr><th>Result</th><th>Check</th><th>Detail</th></tr>
<?php foreach ($CHECKS as [$s, $l, $d]): ?>
<tr><td class="<?= h($s) ?>"><?= h($s) ?></td><td><?= h($l) ?></td><td><?= h($d) ?></td></tr>
<?php endforeach; ?>
</table>

<h2>Tests to run from your Mac</h2>
<p>These cover what PHP cannot see from inside. Use a firmware-style User-Agent, because a host firewall
 may treat curl and an ESP32 differently.</p>
<pre>
# 1. A device-style JSON POST (is it blocked or mangled?)
curl -sS -A "FlightWall/118" -H "Content-Type: application/json" \
  -d '{"device":"test","fw":118}' "<?= h($self) ?>?echo=1&amp;k=<?= h($K) ?>"

# 2. Upload size limit: make a 4 MB file and post it
head -c 4194304 /dev/zero &gt; /tmp/probe4.bin
curl -sS -A "FlightWall/118" -F "probe=@/tmp/probe4.bin" -F "k=<?= h($given) ?>" "<?= h($self) ?>?k=<?= h($K) ?>" | grep -A1 "upload probe"

# 3. TLS version this host accepts (the ESP32 speaks TLS 1.2 at most)
curl -sS -o /dev/null -w "TLS 1.2: %{http_code}\n" --tlsv1.2 --tls-max 1.2 "<?= h($self) ?>?echo=1&amp;k=<?= h($K) ?>"
</pre>
<p>Then check in <strong>cPanel</strong> (these cannot be detected from PHP): Advanced &rarr; <em>Terminal</em> /
 <em>SSH Access</em> and <em>Cron Jobs</em>; Software &rarr; <em>MultiPHP INI Editor</em>; Files &rarr;
 <em>Directory Privacy</em> and <em>FTP Accounts</em> (can an account be limited to one folder?);
 <em>Backup</em> (does it include files outside <code>public_html</code>?).</p>

<h2>Upload probe</h2>
<form method="post" enctype="multipart/form-data" action="?k=<?= h($K) ?>">
 <input type="hidden" name="k" value="<?= h($given) ?>">
 <input type="file" name="probe"> <button>Upload</button>
</form>

<h2>Finished?</h2>
<form method="post" action="?k=<?= h($K) ?>" onsubmit="return confirm('Delete diag.php from the server?')">
 <input type="hidden" name="k" value="<?= h($given) ?>"><input type="hidden" name="action" value="delete">
 <button>Delete diag.php</button>
</form>
</body></html>
