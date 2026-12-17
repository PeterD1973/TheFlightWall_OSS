<?php
declare(strict_types=1);

namespace FlightWall;

/**
 * Checks a release folder the same way tools/ota_publish.py verify_dir() does,
 * and unpacks release zips safely. Trusts nothing except the public key.
 */
final class Verifier
{
    public const FORMAT = 1;
    public const SAFE_NAME = '/^[A-Za-z0-9][A-Za-z0-9_.\-\/]*$/D';
    public const LOGO_NAME = '/^[A-Za-z0-9]{2,8}$/D';
    public const HEX64 = '/^[0-9a-f]{64}$/D';
    public const LOGO_PATH_TEMPLATE = 'data/logos/{icao}.{h12}.bin';

    public static function safeName(string $name): bool
    {
        return preg_match(self::SAFE_NAME, $name) === 1
            && !str_contains($name, '..')
            && !str_contains($name, '//')
            && !str_ends_with($name, '/');
    }

    /** True when $sigB64 is a valid ECDSA-P256-SHA256 signature of $data under $pubPem. */
    public static function signatureOk(string $pubPem, string $data, string $sigB64): bool
    {
        $b64 = preg_replace('/\s+/', '', $sigB64);
        if ($b64 === null || $b64 === '') {
            return false;
        }
        $der = base64_decode($b64, true);
        if ($der === false || $der === '') {
            return false;
        }
        $key = openssl_pkey_get_public($pubPem);
        if ($key === false) {
            return false;
        }
        return openssl_verify($data, $der, $key, OPENSSL_ALGO_SHA256) === 1;
    }

    /**
     * @return array{problems: list<string>, manifest: ?array<string,mixed>, files: list<string>}
     *   problems empty means sound; files = every file the manifest references (not manifest.*)
     */
    public static function verifyDir(string $dir, string $pubPem): array
    {
        $out = ['problems' => [], 'manifest' => null, 'files' => []];
        $mp = $dir . '/manifest.json';
        $sp = $dir . '/manifest.sig';
        if (!is_file($mp) || !is_file($sp)) {
            $out['problems'][] = 'manifest.json or manifest.sig is missing';
            return $out;
        }
        $mbytes = (string)file_get_contents($mp);
        if (!self::signatureOk($pubPem, $mbytes, (string)file_get_contents($sp))) {
            $out['problems'][] = 'SIGNATURE DOES NOT VERIFY against this public key';
            return $out;
        }
        try {
            $m = json_decode($mbytes, true, 32, JSON_THROW_ON_ERROR);
        } catch (\JsonException $e) {
            $out['problems'][] = 'manifest.json is not valid JSON: ' . $e->getMessage();
            return $out;
        }
        if (!is_array($m)) {
            $out['problems'][] = 'manifest.json is not an object';
            return $out;
        }
        $out['manifest'] = $m;
        $p = &$out['problems'];
        $files = &$out['files'];

        if (($m['format'] ?? null) !== self::FORMAT) {
            $p[] = 'unsupported manifest format ' . self::show($m['format'] ?? null);
        }
        if (!is_int($m['seq'] ?? null) || $m['seq'] < 1) {
            $p[] = 'seq must be a positive integer';
        }

        $checkFile = static function (string $label, mixed $entry) use ($dir, &$p, &$files): ?string {
            if (!is_array($entry)) {
                $p[] = "$label: entry is not an object";
                return null;
            }
            $name = $entry['file'] ?? '';
            if (!is_string($name) || !self::safeName($name)) {
                $p[] = "$label: unsafe file name " . self::show($name);
                return null;
            }
            $path = $dir . '/' . $name;
            if (!is_file($path)) {
                $p[] = "$label: $name is missing";
                return null;
            }
            $files[] = $name;
            $data = (string)file_get_contents($path);
            if (($entry['size'] ?? null) !== strlen($data)) {
                $p[] = "$label: $name is " . strlen($data) . ' bytes, manifest says ' . self::show($entry['size'] ?? null);
            }
            $sha = $entry['sha256'] ?? '';
            if (!is_string($sha) || preg_match(self::HEX64, $sha) !== 1 || hash('sha256', $data) !== $sha) {
                $p[] = "$label: $name does not match its SHA-256";
            }
            return $data;
        };

        $fw = $m['firmware'] ?? [];
        foreach (is_array($fw) ? $fw : [] as $target => $e) {
            $data = $checkFile("firmware $target", $e);
            if ($data !== null && !str_starts_with($data, "\xE9")) {
                $p[] = "firmware $target: not an ESP32 image";
            }
            if (!is_array($e) || !is_int($e['build'] ?? null)) {
                $p[] = "firmware $target: build must be an integer";
            }
            if (!is_string($target) || preg_match('/^[A-Za-z0-9_\-]{1,32}$/D', $target) !== 1) {
                $p[] = 'firmware target name ' . self::show($target) . ' is unsafe';
            }
        }
        $assets = $m['assets'] ?? [];
        foreach (is_array($assets) ? $assets : [] as $name => $e) {
            if (!is_string($name) || !self::safeName($name)) {
                $p[] = 'asset name ' . self::show($name) . ' is unsafe';
            }
            if (!is_array($e) || !is_int($e['ver'] ?? null) || $e['ver'] < 1) {
                $p[] = "asset $name: ver must be a positive integer";
            }
            $data = $checkFile("asset $name", $e);
            if ($data !== null && (strlen($data) < 5 || ord($data[4]) !== ($e['fmt'] ?? null))) {
                $p[] = "asset $name: header version does not match fmt " . self::show($e['fmt'] ?? null);
            }
        }

        $lg = $m['logos'] ?? null;
        if (is_array($lg) && ($lg['path'] ?? null) !== self::LOGO_PATH_TEMPLATE) {
            $p[] = 'logos: unexpected path template ' . self::show($lg['path'] ?? null);
            $lg = null; // never expand a template the manifest chose
        }
        if (is_array($lg)) {
            if (!is_int($lg['ver'] ?? null) || $lg['ver'] < 1) {
                $p[] = 'logos: ver must be a positive integer';
            }
            $idx = $checkFile('logo index', $lg['index'] ?? null);
            if ($idx !== null) {
                $lines = preg_split('/\r\n|\n|\r/', rtrim($idx, "\r\n")) ?: [];
                if (($lines[0] ?? '') !== 'flightwall-logos 1') {
                    $p[] = 'logo index: bad header line';
                }
                $body = array_slice($lines, 1);
                if (count($body) !== ($lg['count'] ?? null)) {
                    $p[] = 'logo index lists ' . count($body) . ' logos, manifest says ' . self::show($lg['count'] ?? null);
                }
                foreach ($body as $line) {
                    $parts = explode(' ', $line);
                    if (count($parts) !== 2 || preg_match(self::LOGO_NAME, $parts[0]) !== 1
                        || preg_match('/^[0-9a-f]{32}$/D', $parts[1]) !== 1) {
                        $p[] = 'logo index: bad line ' . self::show($line);
                        continue;
                    }
                    $name = str_replace(['{icao}', '{h12}'], [$parts[0], substr($parts[1], 0, 12)], self::LOGO_PATH_TEMPLATE);
                    $path = $dir . '/' . $name;
                    if (!is_file($path)) {
                        $p[] = "logo {$parts[0]}: file is missing";
                        continue;
                    }
                    $files[] = $name;
                    $d = (string)file_get_contents($path);
                    if (strlen($d) !== ($lg['bytes'] ?? null) || substr(hash('sha256', $d), 0, 32) !== $parts[1]) {
                        $p[] = "logo {$parts[0]}: does not match the index";
                    }
                }
            }
        }
        $files = array_values(array_unique($files));
        unset($p, $files);   // drop the references into $out before handing it back
        return $out;
    }

    /**
     * Unpack a release zip into an empty $dest. Every entry name must be a plain safe
     * relative path (so no zip-slip, no hidden or macOS junk files), sizes are capped, and each
     * file is copied through a stream limited to its declared size.
     *
     * @return list<string> problems; empty on success
     */
    public static function unzip(string $zipPath, string $dest, int $maxFiles, int $maxUnpacked): array
    {
        $z = new \ZipArchive();
        $rc = $z->open($zipPath);
        if ($rc !== true) {
            return ["not a readable zip file (ZipArchive error $rc)"];
        }
        try {
            if ($z->numFiles < 1 || $z->numFiles > $maxFiles) {
                return ['zip holds ' . $z->numFiles . " entries (allowed 1 to $maxFiles)"];
            }
            $problems = [];
            $total = 0;
            $entries = [];
            for ($i = 0; $i < $z->numFiles; $i++) {
                $st = $z->statIndex($i);
                if ($st === false) {
                    return ["cannot read entry $i of the zip"];
                }
                $name = (string)$st['name'];
                if (str_ends_with($name, '/')) {
                    continue; // directory entry; folders are made on demand
                }
                if (!self::safeName($name)) {
                    $problems[] = 'zip contains an unsafe name ' . self::show($name);
                    continue;
                }
                if (isset($entries[$name])) {
                    $problems[] = 'zip contains ' . $name . ' twice';
                    continue;
                }
                $total += (int)$st['size'];
                $entries[$name] = [$i, (int)$st['size']];
            }
            if ($total > $maxUnpacked) {
                $problems[] = "zip would unpack to $total bytes (limit $maxUnpacked)";
            }
            if ($problems) {
                return $problems;
            }
            foreach ($entries as $name => [$i, $size]) {
                $target = $dest . '/' . $name;
                $folder = dirname($target);
                if (!is_dir($folder) && !@mkdir($folder, 0750, true) && !is_dir($folder)) {
                    return ["cannot create folder for $name"];
                }
                $in = $z->getStream($z->getNameIndex($i));
                $outFh = @fopen($target, 'xb');
                if ($in === false || $outFh === false) {
                    return ["cannot unpack $name"];
                }
                $written = 0;
                while (!feof($in)) {
                    $chunk = fread($in, 65536);
                    if ($chunk === false || $chunk === '') {
                        break;
                    }
                    $written += strlen($chunk);
                    if ($written > $size) { // the zip lied about its size
                        break;
                    }
                    fwrite($outFh, $chunk);
                }
                fclose($in);
                fclose($outFh);
                if ($written !== $size) {
                    return ["$name did not unpack to its declared size"];
                }
            }
            return [];
        } finally {
            $z->close();
        }
    }

    /** A short, printable, escaped-later rendering of an untrusted value for messages. */
    private static function show(mixed $v): string
    {
        $s = is_scalar($v) || $v === null ? var_export($v, true) : gettype($v);
        $s = preg_replace('/[^\x20-\x7E]/', '?', $s) ?? '?';
        return strlen($s) > 80 ? substr($s, 0, 77) . '...' : $s;
    }
}
