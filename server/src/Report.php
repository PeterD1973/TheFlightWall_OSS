<?php
declare(strict_types=1);

namespace FlightWall;

use PDO;

/**
 * Device status reports (POST /report.php).
 *
 * Advisory only: a leaked report key lets someone post junk status, never change
 * what a wall runs (walls trust the signed manifest, not this channel).
 *
 * Body: JSON, at most 4 KB. Header X-Sig: hex HMAC-SHA256(body, report_key).
 * Shape (everything except `id` is optional; unknown keys are ignored):
 *   { "id": "<16-32 hex>", "event": "poll|boot|update_started|installed|asset_installed|failed|rolled_back",
 *     "detail": "short text",
 *     "fw":   {"build":118,"version":"abc123","dirty":false,"target":"esp32dev"},
 *     "image":{"partition":"app0","state":"valid"},
 *     "boot": {"reset_reason":"poweron","uptime_s":1234},
 *     "heap": {"free":150000,"min_free":90000,"loop_stack_left":4000},
 *     "wifi": {"rssi":-61}, "fs": {"free":61440},
 *     "assets": {"aircraft.bin":3,"owners.bin":0}, "logos": 2,
 *     "ota":  {"seq":7,"result":"ok","error":""} }
 */
final class Report
{
    public const MAX_BODY = 4096;
    public const EVENTS = ['poll', 'boot', 'update_started', 'installed', 'asset_installed', 'failed', 'rolled_back'];
    private const KEEP_POLLS = 300;     // per device
    private const KEEP_ROWS = 1000;     // per device, any kind
    private const HOURLY_LIMIT = 120;   // reports per device per hour
    private const MIN_GAP_S = 5;        // between two routine polls

    public function __construct(private Config $cfg, private PDO $pdo)
    {
    }

    /** Entry point for report.php: reads the request, prints the response. */
    public static function serve(Config $cfg): void
    {
        header('Content-Type: application/json');
        header('Cache-Control: no-store');
        header('X-Content-Type-Options: nosniff');
        if (($_SERVER['REQUEST_METHOD'] ?? '') !== 'POST') {
            header('Allow: POST');
            self::reply(405, ['ok' => false, 'error' => 'POST only']);
            return;
        }
        $body = (string)file_get_contents('php://input', false, null, 0, self::MAX_BODY + 1);
        $sig = (string)($_SERVER['HTTP_X_SIG'] ?? '');
        [$code, $payload] = (new self($cfg, Db::open($cfg)))->handle($body, $sig);
        self::reply($code, $payload);
    }

    private static function reply(int $code, array $payload): void
    {
        http_response_code($code);
        echo json_encode($payload, JSON_UNESCAPED_SLASHES);
    }

    /** @return array{0:int, 1:array<string,mixed>} HTTP status and JSON body */
    public function handle(string $body, string $sigHeader, ?int $now = null): array
    {
        $now ??= time();
        $key = $this->cfg->str('report_key');
        if ($key === '') {
            return [503, ['ok' => false, 'error' => 'reporting is not configured']];
        }
        if (strlen($body) > self::MAX_BODY) {
            return [413, ['ok' => false, 'error' => 'body too large']];
        }
        $expect = hash_hmac('sha256', $body, $key);
        if (!hash_equals($expect, strtolower(trim($sigHeader)))) {
            return [401, ['ok' => false, 'error' => 'bad signature']];
        }
        try {
            $j = json_decode($body, true, 8, JSON_THROW_ON_ERROR);
        } catch (\JsonException) {
            return [400, ['ok' => false, 'error' => 'not JSON']];
        }
        if (!is_array($j) || array_is_list($j) && $j !== []) {
            return [400, ['ok' => false, 'error' => 'expected a JSON object']];
        }
        $r = self::clean($j);
        if (is_string($r)) {
            return [400, ['ok' => false, 'error' => $r]];
        }

        $id = $r['id'];
        $dev = $this->pdo->prepare('SELECT blocked, last_seen FROM devices WHERE id = ?');
        $dev->execute([$id]);
        $row = $dev->fetch();
        if ($row !== false && (int)$row['blocked'] === 1) {
            return [403, ['ok' => false, 'error' => 'blocked']];
        }
        if ($row === false) {
            $n = (int)$this->pdo->query('SELECT COUNT(*) FROM devices')->fetchColumn();
            if ($n >= $this->cfg->int('max_devices')) {
                return [429, ['ok' => false, 'error' => 'too many devices']];
            }
        } else {
            if ($r['event'] === 'poll' && $now - (int)$row['last_seen'] < self::MIN_GAP_S) {
                return [429, ['ok' => false, 'error' => 'too frequent']];
            }
            $c = $this->pdo->prepare('SELECT COUNT(*) FROM checkins WHERE device_id = ? AND at > ?');
            $c->execute([$id, $now - 3600]);
            if ((int)$c->fetchColumn() >= self::HOURLY_LIMIT) {
                return [429, ['ok' => false, 'error' => 'rate limit']];
            }
        }

        $this->pdo->exec('BEGIN IMMEDIATE');
        try {
            $this->store($r, $now);
            $this->pdo->exec('COMMIT');
        } catch (\Throwable $e) {
            $this->pdo->exec('ROLLBACK');
            throw $e;
        }
        if (random_int(1, 25) === 1) {
            $this->prune($id);
        }
        return [200, ['ok' => true, 't' => $now, 'live_seq' => $this->liveSeq()]];
    }

    /**
     * Type-check and clamp. Returns the cleaned record, or an error string.
     *
     * @param array<string,mixed> $j
     * @return array<string,mixed>|string
     */
    public static function clean(array $j): array|string
    {
        $id = $j['id'] ?? null;
        if (!is_string($id) || preg_match('/^[0-9a-f]{16,32}$/D', $id) !== 1) {
            return 'id must be 16 to 32 lowercase hex characters';
        }
        $event = $j['event'] ?? 'poll';
        if (!is_string($event) || !in_array($event, self::EVENTS, true)) {
            return 'unknown event';
        }
        $sub = static fn(string $k): array => is_array($j[$k] ?? null) ? $j[$k] : [];
        $fw = $sub('fw');
        $image = $sub('image');
        $boot = $sub('boot');
        $heap = $sub('heap');
        $wifi = $sub('wifi');
        $fs = $sub('fs');
        $ota = $sub('ota');

        $assets = [];
        foreach (array_slice(is_array($j['assets'] ?? null) ? $j['assets'] : [], 0, 16, true) as $name => $ver) {
            $name = (string)$name;
            if (preg_match('/^[A-Za-z0-9][A-Za-z0-9_.\-]{0,31}$/D', $name) === 1) {
                $v = self::int($ver, 0, 1000000);
                if ($v !== null) {
                    $assets[$name] = $v;
                }
            }
        }
        return [
            'id'          => $id,
            'event'       => $event,
            'detail'      => self::text($j['detail'] ?? '', 160),
            'fw_build'    => self::int($fw['build'] ?? null, 0, 100000000),
            'fw_version'  => self::text($fw['version'] ?? '', 40),
            'fw_dirty'    => !empty($fw['dirty']) ? 1 : 0,
            'fw_target'   => self::text($fw['target'] ?? '', 32),
            'partition'   => self::text($image['partition'] ?? '', 16),
            'image_state' => self::text($image['state'] ?? '', 24),
            'reset_reason' => self::text($boot['reset_reason'] ?? '', 32),
            'uptime_s'    => self::int($boot['uptime_s'] ?? null, 0, 4000000000),
            'heap_free'   => self::int($heap['free'] ?? null, 0, 100000000),
            'heap_min'    => self::int($heap['min_free'] ?? null, 0, 100000000),
            'stack_left'  => self::int($heap['loop_stack_left'] ?? null, 0, 100000000),
            'rssi'        => self::int($wifi['rssi'] ?? null, -150, 20),
            'fs_free'     => self::int($fs['free'] ?? null, 0, 1000000000),
            'assets'      => $assets,
            'logos_ver'   => self::int($j['logos'] ?? null, 0, 1000000),
            'ota_seq'     => self::int($ota['seq'] ?? null, 0, 1000000000),
            'ota_result'  => self::text($ota['result'] ?? '', 24),
            'ota_error'   => self::text($ota['error'] ?? '', 160),
        ];
    }

    /** Integer within range, else null (floats, numeric strings and bools are rejected). */
    private static function int(mixed $v, int $min, int $max): ?int
    {
        return is_int($v) && $v >= $min && $v <= $max ? $v : null;
    }

    /** Printable text, no control characters, cut to $max bytes. */
    private static function text(mixed $v, int $max): string
    {
        if (!is_string($v)) {
            return '';
        }
        $v = preg_replace('/[\x00-\x1F\x7F]/', ' ', $v) ?? '';
        return trim(substr($v, 0, $max));
    }

    /** @param array<string,mixed> $r */
    private function store(array $r, int $now): void
    {
        $assetsJson = json_encode($r['assets'], JSON_UNESCAPED_SLASHES);
        $isEvent = $r['event'] !== 'poll' && $r['event'] !== 'boot';
        $cols = [
            'last_seen' => $now, 'fw_build' => $r['fw_build'], 'fw_version' => $r['fw_version'],
            'fw_dirty' => $r['fw_dirty'], 'fw_target' => $r['fw_target'], 'partition' => $r['partition'],
            'image_state' => $r['image_state'], 'reset_reason' => $r['reset_reason'], 'uptime_s' => $r['uptime_s'],
            'heap_free' => $r['heap_free'], 'heap_min' => $r['heap_min'], 'stack_left' => $r['stack_left'],
            'rssi' => $r['rssi'], 'fs_free' => $r['fs_free'], 'assets_json' => $assetsJson,
            'logos_ver' => $r['logos_ver'], 'ota_seq' => $r['ota_seq'],
        ];
        if ($isEvent || $r['ota_result'] !== '') {
            $cols['ota_result'] = $r['ota_result'] !== '' ? $r['ota_result'] : $r['event'];
            $cols['ota_detail'] = $r['ota_error'] !== '' ? $r['ota_error'] : $r['detail'];
            $cols['ota_at'] = $now;
        }
        if ($r['event'] !== 'poll') {
            $cols['last_event'] = $r['event'];
            $cols['last_event_at'] = $now;
        }
        // Insert-if-absent, then update: two first reports from one wall at once cannot collide.
        $this->pdo->prepare('INSERT OR IGNORE INTO devices (id, first_seen, last_seen) VALUES (?, ?, ?)')
            ->execute([$r['id'], $now, $now]);
        $sql = 'UPDATE devices SET ' . implode(',', array_map(static fn($c) => "$c = ?", array_keys($cols))) . ' WHERE id = ?';
        $this->pdo->prepare($sql)->execute([...array_values($cols), $r['id']]);

        $detail = $r['detail'] !== '' ? $r['detail'] : $r['ota_error'];
        $this->pdo->prepare('INSERT INTO checkins (device_id, at, event, detail, fw_build, rssi, heap_free, uptime_s)
            VALUES (?, ?, ?, ?, ?, ?, ?, ?)')
            ->execute([$r['id'], $now, $r['event'], $detail, $r['fw_build'], $r['rssi'], $r['heap_free'], $r['uptime_s']]);
    }

    /** Keep each device's trail short. Runs on a random 1 in 25 of reports, so no cron is needed. */
    public function prune(string $id): void
    {
        $this->pdo->prepare('DELETE FROM checkins WHERE device_id = ? AND event = \'poll\'
            AND id NOT IN (SELECT id FROM checkins WHERE device_id = ? AND event = \'poll\' ORDER BY id DESC LIMIT ' . self::KEEP_POLLS . ')')
            ->execute([$id, $id]);
        $this->pdo->prepare('DELETE FROM checkins WHERE device_id = ?
            AND id NOT IN (SELECT id FROM checkins WHERE device_id = ? ORDER BY id DESC LIMIT ' . self::KEEP_ROWS . ')')
            ->execute([$id, $id]);
        $this->pdo->prepare('DELETE FROM login_attempts WHERE at < ?')->execute([time() - 86400]);
    }

    private function liveSeq(): int
    {
        try {
            $f = $this->cfg->liveDir() . '/manifest.json';
            $m = is_file($f) ? json_decode((string)file_get_contents($f), true) : null;
            return is_array($m) && is_int($m['seq'] ?? null) ? $m['seq'] : 0;
        } catch (\Throwable) {
            return 0;
        }
    }
}
