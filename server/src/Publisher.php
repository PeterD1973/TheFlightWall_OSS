<?php
declare(strict_types=1);

namespace FlightWall;

use PDO;

/**
 * Staging, previewing and publishing release zips.
 *
 *   stage():   zip -> var/staging/<token>/ unpacked and verified (nothing live changes)
 *   publish(): re-verify, then put files live. Referenced files first, manifest LAST: the
 *              manifest is the commit, so a device never sees a manifest whose files are not there.
 */
final class Publisher
{
    private const TOKEN = '/^[0-9a-f]{32}$/D';

    public function __construct(private Config $cfg, private PDO $pdo)
    {
    }

    /** The manifest currently being served, or null before the first release. */
    public function liveManifest(): ?array
    {
        $f = $this->cfg->liveDir() . '/manifest.json';
        if (!is_file($f)) {
            return null;
        }
        $m = json_decode((string)file_get_contents($f), true);
        return is_array($m) ? $m : null;
    }

    public function liveSeq(): int
    {
        $m = $this->liveManifest();
        return $m !== null && is_int($m['seq'] ?? null) ? $m['seq'] : 0;
    }

    /** @return list<array{name:string,size:int,mtime:int}> zips waiting in var/incoming/ */
    public function incoming(): array
    {
        $dir = $this->cfg->dir('incoming');
        $out = [];
        foreach (scandir($dir) ?: [] as $n) {
            if (preg_match('/^[A-Za-z0-9][A-Za-z0-9._\-]*\.zip$/D', $n) === 1 && is_file("$dir/$n")) {
                $out[] = ['name' => $n, 'size' => (int)filesize("$dir/$n"), 'mtime' => (int)filemtime("$dir/$n")];
            }
        }
        usort($out, static fn($a, $b) => $b['mtime'] <=> $a['mtime']);
        return $out;
    }

    /**
     * Unpack and verify a zip file (which this method takes over: it is moved or deleted).
     *
     * @return array{token:?string, problems:list<string>, notes:list<string>, manifest:?array, plan:?array}
     */
    public function stage(string $zipPath): array
    {
        $this->cleanStaging();
        $res = ['token' => null, 'problems' => [], 'notes' => [], 'manifest' => null, 'plan' => null];
        if ((int)filesize($zipPath) > $this->cfg->int('max_zip_bytes')) {
            @unlink($zipPath);
            $res['problems'][] = 'zip is larger than the ' . $this->cfg->int('max_zip_bytes') . ' byte limit';
            return $res;
        }
        $token = bin2hex(random_bytes(16));
        $dir = $this->cfg->dir('staging') . '/' . $token;
        mkdir($dir, 0750);
        $problems = Verifier::unzip($zipPath, $dir, $this->cfg->int('max_files'), $this->cfg->int('max_unpacked'));
        @unlink($zipPath);
        if (!$problems) {
            $v = Verifier::verifyDir($dir, $this->cfg->publicKey());
            $problems = $v['problems'];
            $res['manifest'] = $v['manifest'];
            if (!$problems) {
                $live = $this->liveSeq();
                $seq = (int)$v['manifest']['seq'];
                if ($seq <= $live) {
                    $problems[] = "release seq $seq is not above the live seq $live; devices would ignore it. Build a new release.";
                }
                $res['plan'] = $this->plan($dir, $v['files']);
                foreach ($res['plan']['conflicts'] as $c) {
                    $problems[] = "$c is already live with different content; refusing to overwrite a published file";
                }
                $extra = $this->unreferenced($dir, $v['files']);
                if ($extra) {
                    $res['notes'][] = count($extra) . ' file(s) in the zip are not in the manifest and will be ignored: '
                        . implode(', ', array_slice($extra, 0, 5));
                }
            }
        }
        $res['problems'] = $problems;
        if ($problems) {
            self::rmTree($dir);
            return $res;
        }
        $res['token'] = $token;
        return $res;
    }

    /** What publishing would do: which files are new and which are already live. */
    private function plan(string $dir, array $files): array
    {
        $live = $this->cfg->liveDir();
        $new = $same = $conflicts = [];
        $bytes = 0;
        foreach ($files as $name) {
            $dest = $live . '/' . $name;
            if (is_file($dest)) {
                if (hash_file('sha256', $dest) === hash_file('sha256', $dir . '/' . $name)) {
                    $same[] = $name;
                } else {
                    $conflicts[] = $name;
                }
            } else {
                $new[] = $name;
                $bytes += (int)filesize($dir . '/' . $name);
            }
        }
        return ['new' => $new, 'same' => $same, 'conflicts' => $conflicts, 'new_bytes' => $bytes];
    }

    /** @return list<string> */
    private function unreferenced(string $dir, array $referenced): array
    {
        $known = array_flip(array_merge($referenced, ['manifest.json', 'manifest.sig']));
        $extra = [];
        $it = new \RecursiveIteratorIterator(new \RecursiveDirectoryIterator($dir, \FilesystemIterator::SKIP_DOTS));
        foreach ($it as $f) {
            $rel = substr($f->getPathname(), strlen($dir) + 1);
            if ($f->isFile() && !isset($known[$rel])) {
                $extra[] = $rel;
            }
        }
        sort($extra);
        return $extra;
    }

    /** Is $token a staging folder we made? Returns its path or null. */
    public function stagedDir(string $token): ?string
    {
        if (preg_match(self::TOKEN, $token) !== 1) {
            return null;
        }
        $d = $this->cfg->dir('staging') . '/' . $token;
        return is_dir($d) ? $d : null;
    }

    public function discard(string $token): void
    {
        $d = $this->stagedDir($token);
        if ($d !== null) {
            self::rmTree($d);
        }
    }

    /**
     * Put a staged release live.
     *
     * @return array{ok:bool, problems:list<string>, seq:?int, copied:int, skipped:int}
     */
    public function publish(string $token): array
    {
        $fail = static fn(string ...$p) => ['ok' => false, 'problems' => array_values($p), 'seq' => null, 'copied' => 0, 'skipped' => 0];
        $dir = $this->stagedDir($token);
        if ($dir === null) {
            return $fail('that staged release no longer exists; upload it again');
        }
        $lock = fopen($this->cfg->dir('lock') . '/publish.lock', 'c');
        if ($lock === false || !flock($lock, LOCK_EX)) {
            return $fail('could not take the publish lock');
        }
        try {
            // Verify again from the files on disk; do not trust the earlier preview.
            $v = Verifier::verifyDir($dir, $this->cfg->publicKey());
            if ($v['problems']) {
                return ['ok' => false, 'problems' => $v['problems'], 'seq' => null, 'copied' => 0, 'skipped' => 0];
            }
            $m = $v['manifest'];
            $seq = (int)$m['seq'];
            $live = $this->liveSeq();
            if ($seq <= $live) {
                return $fail("release seq $seq is not above the live seq $live");
            }
            $plan = $this->plan($dir, $v['files']);
            if ($plan['conflicts']) {
                return $fail('would overwrite published file(s): ' . implode(', ', $plan['conflicts']));
            }
            $liveDir = $this->cfg->liveDir();
            foreach ($plan['new'] as $name) {
                $this->place($dir . '/' . $name, $liveDir . '/' . $name);
            }
            // History copy (outside the web root), then the commit: signature, then manifest.
            $hist = $this->cfg->dir('releases') . '/' . sprintf('%04d', $seq);
            if (!is_dir($hist)) {
                mkdir($hist, 0750, true);
            }
            copy($dir . '/manifest.json', $hist . '/manifest.json');
            copy($dir . '/manifest.sig', $hist . '/manifest.sig');
            $this->place($dir . '/manifest.sig', $liveDir . '/manifest.sig', true);
            $this->place($dir . '/manifest.json', $liveDir . '/manifest.json', true);

            $st = $this->pdo->prepare('INSERT OR REPLACE INTO releases (seq, published_at, issued, channel, summary_json, manifest_sha)
                VALUES (?, ?, ?, ?, ?, ?)');
            $st->execute([
                $seq, time(), (string)($m['issued'] ?? ''), (string)($m['channel'] ?? ''),
                json_encode(self::summary($m), JSON_UNESCAPED_SLASHES),
                hash_file('sha256', $dir . '/manifest.json'),
            ]);
            self::rmTree($dir);
            return ['ok' => true, 'problems' => [], 'seq' => $seq, 'copied' => count($plan['new']), 'skipped' => count($plan['same'])];
        } finally {
            flock($lock, LOCK_UN);
            fclose($lock);
        }
    }

    /** Compact description of a manifest for the Releases page. */
    public static function summary(array $m): array
    {
        $fw = [];
        foreach (($m['firmware'] ?? []) as $t => $e) {
            $fw[$t] = ['build' => $e['build'] ?? null, 'version' => $e['version'] ?? ''];
        }
        $assets = [];
        foreach (($m['assets'] ?? []) as $n => $e) {
            $assets[$n] = $e['ver'] ?? null;
        }
        return ['firmware' => $fw, 'assets' => $assets, 'logos' => $m['logos']['ver'] ?? null, 'logo_count' => $m['logos']['count'] ?? null];
    }

    /** Copy to a temporary name beside the destination, then rename into place. */
    private function place(string $src, string $dest, bool $overwrite = false): void
    {
        $folder = dirname($dest);
        if (!is_dir($folder) && !@mkdir($folder, 0755, true) && !is_dir($folder)) {
            throw new \RuntimeException("cannot create $folder");
        }
        if (!$overwrite && is_file($dest)) {
            return;
        }
        $tmp = $dest . '.tmp-' . bin2hex(random_bytes(4));
        if (!copy($src, $tmp)) {
            throw new \RuntimeException("cannot write $dest");
        }
        @chmod($tmp, 0644);
        if (!rename($tmp, $dest)) {
            @unlink($tmp);
            throw new \RuntimeException("cannot move $dest into place");
        }
    }

    /** Remove staging folders older than a day (no cron: done whenever the upload page loads). */
    public function cleanStaging(): void
    {
        $base = $this->cfg->dir('staging');
        foreach (scandir($base) ?: [] as $n) {
            if (preg_match(self::TOKEN, $n) === 1 && filemtime("$base/$n") < time() - 86400) {
                self::rmTree("$base/$n");
            }
        }
    }

    public static function rmTree(string $dir): void
    {
        if (!is_dir($dir) || is_link($dir)) {
            return;
        }
        $it = new \RecursiveIteratorIterator(
            new \RecursiveDirectoryIterator($dir, \FilesystemIterator::SKIP_DOTS),
            \RecursiveIteratorIterator::CHILD_FIRST
        );
        foreach ($it as $f) {
            $f->isDir() && !$f->isLink() ? @rmdir($f->getPathname()) : @unlink($f->getPathname());
        }
        @rmdir($dir);
    }
}
