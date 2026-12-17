<?php
declare(strict_types=1);

/*
 * Tests for the FlightWall server. Plain PHP, no framework:
 *
 *     php server/tests/run.php          (from the repository root; needs PHP 8.1+ with openssl, pdo_sqlite, zip)
 *
 * Uses throwaway keys and temp folders, and starts PHP's built-in web server on a random local
 * port for the HTTP section. Touches nothing outside the temp folder.
 */

use FlightWall\Auth;
use FlightWall\Config;
use FlightWall\Db;
use FlightWall\Publisher;
use FlightWall\Report;
use FlightWall\Verifier;

if (PHP_SAPI !== 'cli') {
    exit("Run this from the command line.\n");
}
define('FW_APP', dirname(__DIR__));
require dirname(__DIR__) . '/src/bootstrap.php';
require_once dirname(__DIR__) . '/src/Admin.php';

// ---------------------------------------------------------------- tiny harness

$pass = $fail = 0;
function ok(bool $cond, string $what): void
{
    global $pass, $fail;
    if ($cond) {
        $pass++;
    } else {
        $fail++;
        echo "  FAIL: $what\n";
    }
}
function eq(mixed $a, mixed $b, string $what): void
{
    ok($a === $b, $what . ' (got ' . json_encode($a) . ', wanted ' . json_encode($b) . ')');
}
function has(array $problems, string $needle): bool
{
    foreach ($problems as $p) {
        if (str_contains($p, $needle)) {
            return true;
        }
    }
    return false;
}
function section(string $n): void
{
    echo "$n\n";
}
function tmpdir(): string
{
    $d = sys_get_temp_dir() . '/fwtest-' . bin2hex(random_bytes(6));
    mkdir($d, 0750, true);
    return $d;
}
function rmrf(string $d): void
{
    Publisher::rmTree($d);
}
function unzipTo(string $zip, string $dest): array
{
    mkdir($dest, 0750, true);
    return Verifier::unzip($zip, $dest, 1500, 48 * 1024 * 1024);
}

/** A throwaway ECDSA P-256 key. @return array{0:\OpenSSLAsymmetricKey,1:string} private key, public PEM */
function newKey(): array
{
    $k = openssl_pkey_new(['private_key_type' => OPENSSL_KEYTYPE_EC, 'curve_name' => 'prime256v1']);
    return [$k, openssl_pkey_get_details($k)['key']];
}

/**
 * Build a release folder the way tools/ota_publish.py does.
 * @param array<string,string> $files name => bytes (added to the manifest only if listed in $manifest)
 */
function makeRelease(string $dir, \OpenSSLAsymmetricKey $key, array $manifest, array $files, ?string $sigOverride = null): void
{
    foreach ($files as $name => $data) {
        $p = "$dir/$name";
        @mkdir(dirname($p), 0750, true);
        file_put_contents($p, $data);
    }
    $mb = json_encode($manifest, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES) . "\n";
    openssl_sign($mb, $sig, $key, OPENSSL_ALGO_SHA256);
    file_put_contents("$dir/manifest.json", $mb);
    file_put_contents("$dir/manifest.sig", $sigOverride ?? base64_encode($sig));
}

function zipDir(string $dir, string $zip, array $extra = []): void
{
    $z = new ZipArchive();
    $z->open($zip, ZipArchive::CREATE | ZipArchive::OVERWRITE);
    $it = new RecursiveIteratorIterator(new RecursiveDirectoryIterator($dir, FilesystemIterator::SKIP_DOTS));
    foreach ($it as $f) {
        $z->addFile($f->getPathname(), substr($f->getPathname(), strlen($dir) + 1));
    }
    foreach ($extra as $name => $data) {
        $z->addFromString($name, $data);
    }
    $z->close();
}

/** A minimal valid manifest with one firmware image and one asset. */
function simpleRelease(string $dir, \OpenSSLAsymmetricKey $key, int $seq, ?string $fwBytes = null, array $mutate = []): void
{
    $fw = $fwBytes ?? ("\xE9" . "firmware$seq");
    $asset = "FWAC" . chr(2) . "table";
    $m = [
        'format' => 1, 'seq' => $seq, 'issued' => '2026-12-17T10:00:00Z', 'channel' => 'stable',
        'firmware' => ['esp32dev' => ['build' => 100 + $seq, 'version' => "v$seq", 'min_prev_build' => 0,
            'file' => 'fw/esp32dev-' . (100 + $seq) . '.bin', 'size' => strlen($fw), 'sha256' => hash('sha256', $fw)]],
        'assets' => ['aircraft.bin' => ['ver' => $seq, 'fmt' => 2, 'min_fw' => 0, 'file' => "data/aircraft-$seq.bin",
            'size' => strlen($asset), 'sha256' => hash('sha256', $asset)]],
    ];
    $files = ['fw/esp32dev-' . (100 + $seq) . '.bin' => $fw, "data/aircraft-$seq.bin" => $asset];
    foreach ($mutate as $fn) {
        [$m, $files] = $fn($m, $files);
    }
    makeRelease($dir, $key, $m, $files);
}

/** @return array{Config, PDO, string, string} config, pdo, app dir, live dir */
function newApp(string $pubPem): array
{
    $app = tmpdir();
    $live = "$app/live";
    mkdir($live);
    $cfg = new Config([
        'live_dir' => $live, 'public_key_pem' => $pubPem, 'report_key' => 'k3y-for-tests',
        'admin_hash' => password_hash('correct horse battery', PASSWORD_DEFAULT), 'poll_interval_s' => 3600,
        'allow_http' => true,
    ], $app);
    return [$cfg, Db::open($cfg), $app, $live];
}

$fixtures = __DIR__ . '/fixtures';
$fixPub = (string)file_get_contents("$fixtures/public.pem");
$root = tmpdir();
register_shutdown_function(static fn() => rmrf($root));

// ---------------------------------------------------------------- public key matches the firmware

section('public key');
$hdr = (string)file_get_contents(dirname(__DIR__, 2) . '/firmware/config/OtaSigningKey.h');
preg_match('/-----BEGIN PUBLIC KEY-----.*?-----END PUBLIC KEY-----/s', $hdr, $mm);
$fwKey = preg_replace('/"\s*\n\s*"|\\\\n|"/', '', $mm[0] ?? '');
$phpKey = (string)require dirname(__DIR__) . '/src/public_key.php';
$norm = static fn(string $s): string => preg_replace('/\s+/', '', $s) ?? '';
ok($mm !== [], 'found the key in OtaSigningKey.h');
eq($norm($phpKey), $norm($fwKey), 'src/public_key.php equals the key compiled into the firmware');
ok(openssl_pkey_get_public($phpKey) !== false, 'the key parses');

// ---------------------------------------------------------------- verifier, on what Python signed

section('verifier: python-signed fixtures');
$d1 = "$root/py1";
eq(unzipTo("$fixtures/flightwall-release-0001.zip", $d1), [], 'fixture 1 unzips');
$v = Verifier::verifyDir($d1, $fixPub);
eq($v['problems'], [], 'python-signed release verifies in PHP');
eq(count($v['files']), 10, 'manifest references 10 files (1 firmware, 5 assets, index, 3 logos)');
eq($v['manifest']['seq'] ?? null, 1, 'seq read');
[, $otherPub] = newKey();
ok(has(Verifier::verifyDir($d1, $otherPub)['problems'], 'SIGNATURE'), 'wrong public key is refused');

$t = "$root/t1";
Publisher::rmTree($t);
mkdir($t);
copy("$d1/manifest.json", "$t/manifest.json");
copy("$d1/manifest.sig", "$t/manifest.sig");
file_put_contents("$t/manifest.json", str_replace('"seq": 1', '"seq": 9', (string)file_get_contents("$t/manifest.json")));
ok(has(Verifier::verifyDir($t, $fixPub)['problems'], 'SIGNATURE'), 'edited manifest fails its signature');
file_put_contents("$t/manifest.sig", 'not base64 !!');
ok(has(Verifier::verifyDir($t, $fixPub)['problems'], 'SIGNATURE'), 'garbage signature refused');
unlink("$t/manifest.sig");
ok(has(Verifier::verifyDir($t, $fixPub)['problems'], 'missing'), 'missing signature refused');

// tamper with a file, then remove one
$d1b = "$root/py1b";
unzipTo("$fixtures/flightwall-release-0001.zip", $d1b);
$fwFile = array_values(array_filter($v['files'], fn($f) => str_starts_with($f, 'fw/')))[0];
file_put_contents("$d1b/$fwFile", "\xE9tampered");
$p = Verifier::verifyDir($d1b, $fixPub)['problems'];
ok(has($p, 'does not match its SHA-256') && has($p, 'bytes, manifest says'), 'tampered firmware: hash and size mismatch');
$logo = array_values(array_filter($v['files'], fn($f) => str_starts_with($f, 'data/logos/')))[0];
unlink("$d1b/$logo");
ok(has(Verifier::verifyDir($d1b, $fixPub)['problems'], 'file is missing'), 'missing logo noticed');

// ---------------------------------------------------------------- verifier: crafted manifests

section('verifier: crafted manifests');
[$k1, $pub1] = newKey();
$base = "$root/c0";
simpleRelease($base, $k1, 1);
eq(Verifier::verifyDir($base, $pub1)['problems'], [], 'PHP-signed simple release verifies');

$cases = [
    'format 2'           => [fn($m, $f) => [['format' => 2] + $m, $f], 'unsupported manifest format'],
    'seq 0'              => [fn($m, $f) => [['seq' => 0] + $m, $f], 'seq must be'],
    'seq as string'      => [fn($m, $f) => [['seq' => '5'] + $m, $f], 'seq must be'],
    'unsafe fw name'     => [function ($m, $f) {
        $m['firmware']['esp32dev']['file'] = '../evil.bin';
        return [$m, $f];
    }, 'unsafe file name'],
    'absolute name'      => [function ($m, $f) {
        $m['assets']['aircraft.bin']['file'] = '/etc/passwd';
        return [$m, $f];
    }, 'unsafe file name'],
    'bad asset key'      => [function ($m, $f) {
        $m['assets']['../x'] = $m['assets']['aircraft.bin'];
        return [$m, $f];
    }, 'is unsafe'],
    'bad fmt'            => [function ($m, $f) {
        $m['assets']['aircraft.bin']['fmt'] = 3;
        return [$m, $f];
    }, 'header version'],
    'not an esp32 image' => [function ($m, $f) {
        $n = 'fw/esp32dev-101.bin';
        $f[$n] = 'MZ-not-esp32';
        $m['firmware']['esp32dev']['size'] = strlen($f[$n]);
        $m['firmware']['esp32dev']['sha256'] = hash('sha256', $f[$n]);
        return [$m, $f];
    }, 'not an ESP32 image'],
    'build as string'    => [function ($m, $f) {
        $m['firmware']['esp32dev']['build'] = '101';
        return [$m, $f];
    }, 'build must be an integer'],
    'size as string'     => [function ($m, $f) {
        $m['firmware']['esp32dev']['size'] = (string)$m['firmware']['esp32dev']['size'];
        return [$m, $f];
    }, 'manifest says'],
    'odd logo template'  => [function ($m, $f) {
        $m['logos'] = ['ver' => 1, 'count' => 0, 'bytes' => 2048, 'path' => '../{icao}', 'index' => ['file' => 'x', 'size' => 0, 'sha256' => '']];
        return [$m, $f];
    }, 'unexpected path template'],
];
foreach ($cases as $label => [$fn, $needle]) {
    $d = "$root/case-" . preg_replace('/\W+/', '-', $label);
    simpleRelease($d, $k1, 1, null, [$fn]);
    $p = Verifier::verifyDir($d, $pub1)['problems'];
    ok(has($p, $needle), "$label is rejected ($needle); got " . json_encode($p));
}

// ---------------------------------------------------------------- unzip safety

section('zip safety');
$zdir = "$root/zsrc";
simpleRelease($zdir, $k1, 1);
foreach ([
    'dot-dot'   => ['../escape.txt', 'unsafe name'],
    'absolute'  => ['/tmp/escape.txt', 'unsafe name'],
    'nested'    => ['fw/../../escape.txt', 'unsafe name'],
    'macosx'    => ['__MACOSX/._manifest.json', 'unsafe name'],
    'hidden'    => ['.htaccess', 'unsafe name'],
    'backslash' => ['fw\\evil.bin', 'unsafe name'],
] as $label => [$name, $needle]) {
    $zip = "$root/z-$label.zip";
    zipDir($zdir, $zip, [$name => 'x']);
    $dest = "$root/zo-$label";
    $p = unzipTo($zip, $dest);
    ok(has($p, $needle), "zip entry '$name' refused");
    ok(!file_exists("$root/escape.txt") && !file_exists('/tmp/escape.txt'), "nothing escaped the folder ($label)");
}
$zip = "$root/ok.zip";
zipDir($zdir, $zip);
eq(unzipTo($zip, "$root/zo-ok"), [], 'a normal zip unpacks');
eq(Verifier::verifyDir("$root/zo-ok", $pub1)['problems'], [], '... and verifies');
ok(has(Verifier::unzip($zip, "$root/zo-cap", 1, 1000), 'entries'), 'file-count cap');
mkdir("$root/zo-cap2");
ok(has(Verifier::unzip($zip, "$root/zo-cap2", 100, 10), 'would unpack'), 'unpacked-size cap');
file_put_contents("$root/notzip.zip", 'hello');
ok(has(unzipTo("$root/notzip.zip", "$root/zo-nz"), 'not a readable zip'), 'a non-zip is refused');

// ---------------------------------------------------------------- publisher

section('publisher');
[$cfg, $pdo, $app, $live] = newApp($fixPub);
$pub = new Publisher($cfg, $pdo);
eq($pub->liveSeq(), 0, 'nothing live at first');

$s1 = $pub->stage(copyOf("$fixtures/flightwall-release-0001.zip", $root));
eq($s1['problems'], [], 'release 1 stages cleanly');
ok(is_string($s1['token']) && strlen($s1['token']) === 32, 'a staging token is issued');
eq(count($s1['plan']['new']), 10, 'ten new files planned');
ok(!is_file("$live/manifest.json"), 'staging changes nothing live');
$r = $pub->publish($s1['token']);
eq($r['ok'], true, 'release 1 publishes: ' . json_encode($r['problems']));
eq($pub->liveSeq(), 1, 'live seq is 1');
ok(is_file("$live/manifest.sig") && is_file("$live/manifest.json"), 'manifest and signature are live');
eq(Verifier::verifyDir($live, $fixPub)['problems'], [], 'the live folder verifies as a whole');
eq(substr(sprintf('%o', fileperms("$live/manifest.json")), -3), '644', 'live files are world-readable');
eq(glob("$live/*.tmp-*") ?: [], [], 'no temp files left behind');
ok(!is_dir($cfg->dir('staging') . '/' . $s1['token']), 'staging folder removed after publish');
ok(is_file($cfg->dir('releases') . '/0001/manifest.json'), 'history copy kept');
eq((int)$pdo->query('SELECT COUNT(*) FROM releases')->fetchColumn(), 1, 'release row recorded');
eq($pub->publish($s1['token'])['ok'], false, 'a token cannot be published twice');

$again = $pub->stage(copyOf("$fixtures/flightwall-release-0001.zip", $root));
ok(has($again['problems'], 'not above the live seq'), 'replaying release 1 is refused');
eq($again['token'], null, '... with no token');
eq(array_values(array_filter(scandir($cfg->dir('staging')), fn($n) => $n[0] !== '.')), [], 'a rejected release leaves no staging folder');

$s2 = $pub->stage(copyOf("$fixtures/flightwall-release-0002.zip", $root));
eq($s2['problems'], [], 'release 2 stages');
ok(count($s2['plan']['same']) >= 8, 'release 2 shares most files with release 1 (' . count($s2['plan']['same']) . ' same)');
$r2 = $pub->publish($s2['token']);
eq($r2['ok'], true, 'release 2 publishes');
eq($pub->liveSeq(), 2, 'live seq is 2');
eq(Verifier::verifyDir($live, $fixPub)['problems'], [], 'live folder still verifies (old files kept for walls mid-update)');

// bad token shapes
eq($pub->stagedDir('../../etc'), null, 'staging token is validated');
eq($pub->publish('nonsense')['ok'], false, 'nonsense token refused');

// conflict: same file name live with different content
[$cfgC, $pdoC, , $liveC] = newApp($pub1);
$pubC = new Publisher($cfgC, $pdoC);
mkdir("$liveC/fw", 0755);
file_put_contents("$liveC/fw/esp32dev-101.bin", "\xE9someone-elses-bytes");
simpleRelease("$root/conf", $k1, 1);
zipDir("$root/conf", "$root/conf.zip");
$sc = $pubC->stage("$root/conf.zip");
ok(has($sc['problems'], 'already live with different content'), 'refuses to overwrite a published file with different bytes');
eq(file_get_contents("$liveC/fw/esp32dev-101.bin"), "\xE9someone-elses-bytes", 'the live file is untouched');

// signed by the wrong key, through the full stage path
[$cfgW, $pdoW] = newApp($pub1);
[$kBad] = newKey();
simpleRelease("$root/wrongkey", $kBad, 1);
zipDir("$root/wrongkey", "$root/wrongkey.zip");
ok(has((new Publisher($cfgW, $pdoW))->stage("$root/wrongkey.zip")['problems'], 'SIGNATURE'), 'a release signed by another key is refused at upload');

// extra files in the zip are ignored, not published
[$cfgX, $pdoX, , $liveX] = newApp($pub1);
simpleRelease("$root/extra", $k1, 1);
zipDir("$root/extra", "$root/extra.zip", ['notes.txt' => 'stray']);
$pubX = new Publisher($cfgX, $pdoX);
$sx = $pubX->stage("$root/extra.zip");
eq($sx['problems'], [], 'extra file does not fail the release');
ok(has($sx['notes'], 'not in the manifest'), '... but is reported');
$pubX->publish($sx['token']);
ok(!is_file("$liveX/notes.txt"), 'extra file was not published');

// incoming folder
file_put_contents($cfg->dir('incoming') . '/rel.zip', 'x');
file_put_contents($cfg->dir('incoming') . '/bad name.zip', 'x');
file_put_contents($cfg->dir('incoming') . '/notes.txt', 'x');
eq(array_column($pub->incoming(), 'name'), ['rel.zip'], 'only well-named zips are offered from incoming/');

function copyOf(string $src, string $root): string
{
    $dst = $root . '/copy-' . bin2hex(random_bytes(4)) . '.zip';
    copy($src, $dst);
    return $dst;
}

// ---------------------------------------------------------------- report endpoint

section('report');
[$rcfg, $rpdo] = newApp($pub1);
$rep = new Report($rcfg, $rpdo);
$key = 'k3y-for-tests';
$sign = static fn(string $body): string => hash_hmac('sha256', $body, $key);
$id = str_repeat('ab', 8);
$payload = [
    'id' => $id, 'event' => 'poll',
    'fw' => ['build' => 118, 'version' => 'abc1234', 'dirty' => false, 'target' => 'esp32dev'],
    'image' => ['partition' => 'app0', 'state' => 'valid'],
    'boot' => ['reset_reason' => 'poweron', 'uptime_s' => 3600],
    'heap' => ['free' => 150000, 'min_free' => 90000, 'loop_stack_left' => 4000],
    'wifi' => ['rssi' => -61], 'fs' => ['free' => 61440],
    'assets' => ['aircraft.bin' => 3, 'owners.bin' => 0], 'logos' => 2,
];
$body = json_encode($payload);
$T = 1_800_000_000;

[$code, $out] = $rep->handle($body, $sign($body), $T);
eq($code, 200, 'valid report accepted');
eq($out['ok'] ?? null, true, '... ok:true');
$row = $rpdo->query('SELECT * FROM devices')->fetch();
eq([$row['id'], $row['fw_build'], $row['rssi'], $row['fs_free'], $row['logos_ver']], [$id, 118, -61, 61440, 2], 'device row stored');
eq(json_decode($row['assets_json'], true), ['aircraft.bin' => 3, 'owners.bin' => 0], 'asset versions stored');
eq((int)$rpdo->query('SELECT COUNT(*) FROM checkins')->fetchColumn(), 1, 'check-in stored');

eq($rep->handle($body, 'deadbeef', $T + 10)[0], 401, 'wrong signature refused');
eq($rep->handle($body, '', $T + 10)[0], 401, 'missing signature refused');
eq($rep->handle($body . ' ', $sign($body), $T + 10)[0], 401, 'body changed after signing refused');
eq($rep->handle($body, strtoupper($sign($body)), $T + 10)[0], 200, 'hex case does not matter');
$big = json_encode($payload + ['pad' => str_repeat('x', 5000)]);
eq($rep->handle($big, $sign($big), $T + 20)[0], 413, 'oversize body refused');
eq($rep->handle('not json', $sign('not json'), $T + 20)[0], 400, 'non-JSON refused');
eq($rep->handle('[1,2]', $sign('[1,2]'), $T + 20)[0], 400, 'JSON list refused');
foreach (['', 'XYZ', 'ABCDEF0123456789', str_repeat('a', 40), '../../x', 'abcdef01'] as $bad) {
    $b = json_encode(['id' => $bad] + $payload);
    eq($rep->handle($b, $sign($b), $T + 30)[0], 400, 'bad id refused: ' . var_export($bad, true));
}
$b = json_encode(['id' => $id . "\n"] + $payload);
eq($rep->handle($b, $sign($b), $T + 30)[0], 400, 'an id with a trailing newline is refused');
ok(!Verifier::safeName("fw/a.bin\n") && !Verifier::safeName('a//b') && !Verifier::safeName('a/../b') && Verifier::safeName('data/logos/AAL.0123456789ab.bin'), 'safeName: newline, //, .. refused; normal path accepted');
$b = json_encode(['event' => 'rm -rf'] + $payload);
eq($rep->handle($b, $sign($b), $T + 30)[0], 400, 'unknown event refused');

// too frequent polls
$b = json_encode($payload);
eq($rep->handle($b, $sign($b), $T + 11)[0], 429, 'poll within 5 s of the last is refused');
eq($rep->handle($b, $sign($b), $T + 100)[0], 200, '... fine later');

// events always get through the gap rule and update last_ota
$ev = json_encode(['event' => 'failed', 'detail' => 'hash mismatch on airports.bin'] + $payload);
eq($rep->handle($ev, $sign($ev), $T + 101)[0], 200, 'event accepted straight after a poll');
$row = $rpdo->query('SELECT * FROM devices')->fetch();
eq([$row['ota_result'], $row['ota_detail'], $row['last_event']], ['failed', 'hash mismatch on airports.bin', 'failed'], 'failure recorded on the device');
eq($row['last_seen'], $T + 101, 'last_seen moves');

// types are enforced, text is cleaned
$weird = ['id' => str_repeat('cd', 8), 'event' => 'failed', 'detail' => "line1\nline2\x00<script>alert(1)</script>" . str_repeat('y', 500),
    'fw' => ['build' => '118', 'version' => str_repeat('v', 200), 'target' => ['x']],
    'wifi' => ['rssi' => 55.5], 'heap' => ['free' => -4], 'assets' => ['ok.bin' => 2, '../bad' => 3, 'f.bin' => 'two']];
$wb = json_encode($weird);
eq($rep->handle($wb, $sign($wb), $T + 200)[0], 200, 'a malformed but well-signed report is accepted and clamped');
$w = $rpdo->query("SELECT * FROM devices WHERE id = '" . str_repeat('cd', 8) . "'")->fetch();
eq([$w['fw_build'], $w['rssi'], $w['heap_free'], $w['fw_target']], [null, null, null, ''], 'wrong-typed numbers become null, wrong-typed text becomes empty');
eq(strlen($w['fw_version']), 40, 'text is cut to its limit');
ok(!preg_match('/[\x00-\x1F]/', $w['ota_detail']) && strlen($w['ota_detail']) <= 160, 'control characters stripped, detail cut to 160');
eq(json_decode($w['assets_json'], true), ['ok.bin' => 2], 'only well-formed asset names and integer versions kept');

// output escaping (the stored text is raw; the pages escape it)
eq(FlightWall\h($w['ota_detail']) === $w['ota_detail'], false, 'h() escapes the stored <script> text');
ok(!str_contains(FlightWall\h('<script>"\'&'), '<'), 'h() leaves no raw angle bracket');

// block, device cap
$rpdo->prepare('UPDATE devices SET blocked = 1 WHERE id = ?')->execute([$id]);
eq($rep->handle($b, $sign($b), $T + 500)[0], 403, 'a blocked id is refused');
$capCfg = new Config(['live_dir' => '/x', 'report_key' => $key, 'max_devices' => 2, 'public_key_pem' => $pub1], newApp($pub1)[2]);
$capDb = Db::open($capCfg);
$cap = new Report($capCfg, $capDb);
foreach (['11', '22', '33'] as $i => $pair) {
    $cb = json_encode(['id' => str_repeat($pair, 8)]);
    eq($cap->handle($cb, $sign($cb), $T + $i)[0], $i < 2 ? 200 : 429, "device cap: report $i");
}
$nokey = new Report(new Config(['live_dir' => '/x'], sys_get_temp_dir()), $capDb);
eq($nokey->handle($b, $sign($b), $T)[0], 503, 'no report_key configured means reporting is off');

// hourly limit
[$hcfg, $hdb] = newApp($pub1);
$hrep = new Report($hcfg, $hdb);
$hid = str_repeat('ee', 8);
$codes = [];
for ($i = 0; $i < 130; $i++) {
    $hb = json_encode(['id' => $hid, 'event' => 'boot']);
    $codes[] = $hrep->handle($hb, $sign($hb), $T + $i)[0];
}
eq($codes[0], 200, 'hourly limit: first accepted');
eq(array_count_values($codes)[200] ?? 0, 120, 'hourly limit: 120 accepted');
eq($codes[129], 429, 'hourly limit: then refused');

// pruning keeps the trail short
$prid = str_repeat('f0', 8);
$ins = $hdb->prepare('INSERT INTO checkins (device_id, at, event) VALUES (?, ?, ?)');
$hdb->exec('BEGIN');
for ($i = 0; $i < 400; $i++) {
    $ins->execute([$prid, $T + $i, 'poll']);
}
for ($i = 0; $i < 5; $i++) {
    $ins->execute([$prid, $T + $i, 'failed']);
}
$hdb->exec('COMMIT');
$hrep->prune($prid);
eq((int)$hdb->query("SELECT COUNT(*) FROM checkins WHERE device_id = '$prid' AND event = 'poll'")->fetchColumn(), 300, 'prune keeps 300 polls');
eq((int)$hdb->query("SELECT COUNT(*) FROM checkins WHERE device_id = '$prid' AND event = 'failed'")->fetchColumn(), 5, '... and every event');

// ---------------------------------------------------------------- auth

section('auth');
[$acfg, $adb] = newApp($pub1);
$auth = new Auth($acfg, $adb);
ok(!$auth->locked('1.2.3.4', $T), 'not locked at first');
for ($i = 0; $i < 5; $i++) {
    $auth->login('wrong', '1.2.3.4', $T + $i);
}
ok($auth->locked('1.2.3.4', $T + 10), 'five failures lock that address');
ok(!$auth->locked('5.6.7.8', $T + 10), '... but not another one');
ok(str_contains((string)$auth->login('correct horse battery', '1.2.3.4', $T + 11), 'Too many'), 'even the right password is refused while locked');
ok(!$auth->locked('1.2.3.4', $T + 1000), 'the lock expires');
$flood = $adb->prepare('INSERT INTO login_attempts (ip, at) VALUES (?, ?)');
for ($i = 0; $i < 30; $i++) {
    $flood->execute(['9.9.9.' . $i, $T + 2000]);
}
ok($auth->locked('8.8.8.8', $T + 2001), 'a flood from many addresses locks everyone for a while');
ok(str_contains((string)(new Auth(new Config(['admin_hash' => ''], $app), $adb))->login('x', '1.1.1.1', $T), 'No admin password'), 'no hash configured means no login');

// ---------------------------------------------------------------- HTTP smoke test

section('http');
httpTests($root, $pub1, $k1);

function httpTests(string $root, string $pubPem, \OpenSSLAsymmetricKey $key): void
{
    [$cfg, , $app, $live] = newApp($pubPem);
    $cfgFile = "<?php\nreturn " . var_export([
        'live_dir' => $live, 'public_key_pem' => $pubPem, 'report_key' => 'http-key',
        'admin_hash' => password_hash('correct horse battery', PASSWORD_DEFAULT), 'poll_interval_s' => 3600, 'allow_http' => true,
    ], true) . ";\n";
    file_put_contents("$app/config.php", $cfgFile);
    // The app dir needs src/ beside config.php, like the real layout.
    symlink(dirname(__DIR__) . '/src', "$app/src");
    $port = random_int(20000, 40000);
    $env = ['FLIGHTWALL_APP' => $app, 'PATH' => getenv('PATH') ?: ''];
    $proc = proc_open([PHP_BINARY, '-n', '-d', 'extension_dir=', '-S', "127.0.0.1:$port", '-t', dirname(__DIR__) . '/public'],
        [1 => ['file', '/dev/null', 'w'], 2 => ['file', "$app/server.log", 'w']], $pipes, null, $env);
    $started = false;
    for ($i = 0; $i < 50 && !$started; $i++) {
        usleep(100000);
        $started = @fsockopen('127.0.0.1', $port, $en, $es, 0.2) !== false;
    }
    ok($started, 'built-in web server started');
    if (!$started) {
        return;
    }
    try {
        $base = "http://127.0.0.1:$port";
        $jar = [];
        $http = static function (string $method, string $path, array $form = [], array $headers = [], ?string $raw = null) use ($base, &$jar): array {
            $h = $headers;
            if ($jar) {
                $h[] = 'Cookie: ' . implode('; ', array_map(fn($k, $v) => "$k=$v", array_keys($jar), $jar));
            }
            $content = $raw ?? ($form ? http_build_query($form) : '');
            if ($method === 'POST' && $raw === null) {
                $h[] = 'Content-Type: application/x-www-form-urlencoded';
            }
            $ctx = stream_context_create(['http' => ['method' => $method, 'header' => implode("\r\n", $h), 'content' => $content,
                'ignore_errors' => true, 'follow_location' => 0, 'timeout' => 10]]);
            $body = (string)@file_get_contents($base . $path, false, $ctx);
            $status = 0;
            $hdrs = [];
            foreach ($http_response_header ?? [] as $line) {
                if (preg_match('#^HTTP/\S+ (\d+)#', $line, $m)) {
                    $status = (int)$m[1];
                } elseif (str_contains($line, ':')) {
                    [$n, $v] = explode(':', $line, 2);
                    $hdrs[strtolower(trim($n))][] = trim($v);
                    if (strtolower(trim($n)) === 'set-cookie' && preg_match('/^([^=]+)=([^;]*)/', trim($v), $c)) {
                        $jar[$c[1]] = $c[2];
                    }
                }
            }
            return [$status, $hdrs, $body];
        };

        // report.php
        $rb = json_encode(['id' => str_repeat('a1', 8), 'event' => 'boot', 'fw' => ['build' => 5, 'target' => 'esp32dev'], 'assets' => ['aircraft.bin' => 1]]);
        [$st, , $body] = $http('POST', '/report.php', [], ['X-Sig: ' . hash_hmac('sha256', $rb, 'http-key'), 'Content-Type: application/json'], $rb);
        eq($st, 200, 'POST /report.php accepted');
        eq(json_decode($body, true)['ok'] ?? null, true, '... body ok');
        eq($http('GET', '/report.php')[0], 405, 'GET /report.php refused');
        eq($http('POST', '/report.php', [], ['X-Sig: nope'], $rb)[0], 401, 'bad signature over HTTP refused');

        // admin
        [$st, $hd, $body] = $http('GET', '/admin/');
        eq($st, 200, 'admin login page');
        ok(str_contains($body, 'type="password"'), 'login form shown when signed out');
        ok(!str_contains($body, 'Walls</a>'), 'no navigation when signed out');
        ok(str_contains(implode(' ', $hd['content-security-policy'] ?? []), "default-src 'none'"), 'CSP header sent');
        ok(str_contains(implode(' ', $hd['cache-control'] ?? []), 'no-store'), 'no-store header sent');
        [$st, , $body] = $http('GET', '/admin/?p=devices');
        ok(!str_contains($body, 'str_repeat') && !str_contains($body, 'a1a1a1a1'), 'device list not shown signed out');

        [, , $body] = $http('POST', '/admin/', ['act' => 'login', 'password' => 'wrong']);
        ok(str_contains($body, 'Wrong password'), 'wrong password refused');
        [$st, $hd] = $http('POST', '/admin/', ['act' => 'login', 'password' => 'correct horse battery']);
        eq($st, 303, 'right password redirects');
        $cookie = implode(' ', $hd['set-cookie'] ?? []);
        ok(str_contains($cookie, 'HttpOnly') && str_contains($cookie, 'SameSite=Strict'), 'session cookie is HttpOnly and SameSite=Strict');

        [$st, , $body] = $http('GET', '/admin/?p=devices');
        eq($st, 200, 'devices page when signed in');
        ok(str_contains($body, 'unnamed a1a1a1'), 'the reporting wall is listed');
        ok(str_contains($body, 'quiet') || str_contains($body, 'up to date'), 'status shown');
        preg_match('/name="csrf" value="([0-9a-f]+)"/', $body, $cm);
        $csrf = $cm[1] ?? '';
        ok($csrf !== '', 'a CSRF token is in the page');

        // device page, XSS-proof labels
        $dev = str_repeat('a1', 8);
        eq($http('POST', '/admin/', ['act' => 'device_save', 'id' => $dev, 'label' => '<img src=x onerror=alert(1)>', 'notes' => 'n'])[0], 403, 'POST without CSRF token refused');
        eq($http('POST', '/admin/', ['csrf' => $csrf, 'act' => 'device_save', 'id' => $dev, 'label' => '<img src=x onerror=alert(1)>', 'notes' => "<b>n</b>"])[0], 303, 'save label with the token');
        [, , $body] = $http('GET', "/admin/?p=device&id=$dev");
        ok(!str_contains($body, '<img src=x') && str_contains($body, '&lt;img src=x'), 'label is escaped on the device page');
        [, , $body] = $http('GET', '/admin/?p=devices');
        ok(!str_contains($body, '<img src=x') && str_contains($body, '&lt;img'), 'label is escaped in the list');
        eq($http('GET', '/admin/?p=device&id=nosuch')[0], 404, 'unknown device is a 404');

        // releases + upload through the page
        [, , $body] = $http('GET', '/admin/?p=releases');
        ok(str_contains($body, 'Nothing is published yet'), 'releases page before any release');
        simpleRelease("$root/http-rel", $key, 1);
        zipDir("$root/http-rel", "$root/http-rel.zip");
        $zipBytes = (string)file_get_contents("$root/http-rel.zip");
        $boundary = 'fwboundary' . bin2hex(random_bytes(4));
        $mp = "--$boundary\r\nContent-Disposition: form-data; name=\"csrf\"\r\n\r\n$csrf\r\n"
            . "--$boundary\r\nContent-Disposition: form-data; name=\"act\"\r\n\r\nupload\r\n"
            . "--$boundary\r\nContent-Disposition: form-data; name=\"zip\"; filename=\"r.zip\"\r\nContent-Type: application/zip\r\n\r\n$zipBytes\r\n--$boundary--\r\n";
        [$st, $hd] = $http('POST', '/admin/', [], ["Content-Type: multipart/form-data; boundary=$boundary"], $mp);
        eq($st, 303, 'upload redirects to the preview');
        $loc = $hd['location'][0] ?? '';
        ok(str_contains($loc, 'p=upload') && str_contains($loc, 't='), 'redirect carries the staging token: ' . $loc);
        [, , $body] = $http('GET', '/admin/' . $loc);
        ok(str_contains($body, 'Ready to publish'), 'preview says ready');
        ok(str_contains($body, 'aircraft.bin'), 'preview lists the assets');
        preg_match('/name="token" value="([0-9a-f]{32})"/', $body, $tm);
        $tok = $tm[1] ?? '';
        ok($tok !== '', 'a token is in the publish form');
        ok(!is_file("$live/manifest.json"), 'nothing live before Publish is pressed');
        eq($http('POST', '/admin/', ['act' => 'publish', 'token' => $tok])[0], 403, 'Publish without CSRF token refused');
        [$st, $hd] = $http('POST', '/admin/', ['csrf' => $csrf, 'act' => 'publish', 'token' => $tok]);
        eq($st, 303, 'Publish redirects');
        ok(is_file("$live/manifest.json"), 'manifest is live after Publish');
        [, , $body] = $http('GET', '/admin/?p=releases');
        ok(str_contains($body, 'Published release 1') && str_contains($body, 'Live now'), 'releases page shows it with the flash message');
        [, , $body] = $http('GET', '/admin/?p=devices');
        ok(str_contains($body, 'behind') || str_contains($body, 'up to date'), 'device list classifies against the live release');

        // a rejected upload
        $bad = "--$boundary\r\nContent-Disposition: form-data; name=\"csrf\"\r\n\r\n$csrf\r\n"
            . "--$boundary\r\nContent-Disposition: form-data; name=\"act\"\r\n\r\nupload\r\n"
            . "--$boundary\r\nContent-Disposition: form-data; name=\"zip\"; filename=\"r.zip\"\r\nContent-Type: application/zip\r\n\r\nthis is not a zip\r\n--$boundary--\r\n";
        $http('POST', '/admin/', [], ["Content-Type: multipart/form-data; boundary=$boundary"], $bad);
        [, , $body] = $http('GET', '/admin/?p=upload');
        ok(str_contains($body, 'Rejected') && str_contains($body, 'not a readable zip'), 'rejected upload explained on the page');

        // what a wall fetches is plain files written into live_dir (served by the web server, not PHP)
        ok(is_file("$live/fw/esp32dev-101.bin") && is_file("$live/data/aircraft-1.bin") && is_file("$live/manifest.sig"), 'release files are in the live folder');

        // sign out
        eq($http('POST', '/admin/', ['csrf' => $csrf, 'act' => 'logout'])[0], 303, 'sign out');
        [, , $body] = $http('GET', '/admin/?p=devices');
        ok(str_contains($body, 'type="password"'), 'signed out again');
    } finally {
        proc_terminate($proc);
        proc_close($proc);
    }
    $log = (string)@file_get_contents("$app/server.log");
    ok(!preg_match('/PHP (Warning|Fatal|Notice|Deprecated|Parse)/', $log), 'no PHP warnings or errors in the server log' . (preg_match('/PHP (Warning|Fatal|Notice|Deprecated|Parse)[^\n]*/', $log, $lm) ? ': ' . $lm[0] : ''));
}

echo "\n$pass passed, $fail failed\n";
exit($fail === 0 ? 0 : 1);
