<?php
declare(strict_types=1);

namespace FlightWall;

use PDO;

/**
 * SQLite through PDO, schema created on first use. Everything that touches the
 * database goes through Store, so swapping to MySQL later is contained.
 */
final class Db
{
    public const SCHEMA_VERSION = 1;

    public static function open(Config $cfg): PDO
    {
        $path = $cfg->dir('db') . '/flightwall.sqlite';
        $new = !is_file($path);
        $pdo = new PDO('sqlite:' . $path, null, null, [
            PDO::ATTR_ERRMODE            => PDO::ERRMODE_EXCEPTION,
            PDO::ATTR_DEFAULT_FETCH_MODE => PDO::FETCH_ASSOC,
            PDO::ATTR_EMULATE_PREPARES   => false,
        ]);
        if ($new) {
            @chmod($path, 0640);
        }
        // Wait for a competing writer rather than failing; keep the default rollback journal.
        $pdo->exec('PRAGMA busy_timeout = 5000');
        $pdo->exec('PRAGMA foreign_keys = ON');
        self::migrate($pdo);
        return $pdo;
    }

    private static function migrate(PDO $pdo): void
    {
        $have = (int)$pdo->query('PRAGMA user_version')->fetchColumn();
        if ($have >= self::SCHEMA_VERSION) {
            return;
        }
        $pdo->exec('BEGIN IMMEDIATE');
        try {
            if ($have < 1) {
                $pdo->exec('CREATE TABLE devices (
                    id            TEXT PRIMARY KEY,
                    label         TEXT NOT NULL DEFAULT \'\',
                    notes         TEXT NOT NULL DEFAULT \'\',
                    first_seen    INTEGER NOT NULL,
                    last_seen     INTEGER NOT NULL,
                    blocked       INTEGER NOT NULL DEFAULT 0,
                    hidden        INTEGER NOT NULL DEFAULT 0,
                    fw_build      INTEGER,
                    fw_version    TEXT NOT NULL DEFAULT \'\',
                    fw_dirty      INTEGER NOT NULL DEFAULT 0,
                    fw_target     TEXT NOT NULL DEFAULT \'\',
                    partition     TEXT NOT NULL DEFAULT \'\',
                    image_state   TEXT NOT NULL DEFAULT \'\',
                    reset_reason  TEXT NOT NULL DEFAULT \'\',
                    uptime_s      INTEGER,
                    heap_free     INTEGER,
                    heap_min      INTEGER,
                    stack_left    INTEGER,
                    rssi          INTEGER,
                    fs_free       INTEGER,
                    assets_json   TEXT NOT NULL DEFAULT \'{}\',
                    logos_ver     INTEGER,
                    ota_seq       INTEGER,
                    ota_result    TEXT NOT NULL DEFAULT \'\',
                    ota_detail    TEXT NOT NULL DEFAULT \'\',
                    ota_at        INTEGER,
                    last_event    TEXT NOT NULL DEFAULT \'\',
                    last_event_at INTEGER
                )');
                $pdo->exec('CREATE TABLE checkins (
                    id        INTEGER PRIMARY KEY AUTOINCREMENT,
                    device_id TEXT NOT NULL,
                    at        INTEGER NOT NULL,
                    event     TEXT NOT NULL,
                    detail    TEXT NOT NULL DEFAULT \'\',
                    fw_build  INTEGER,
                    rssi      INTEGER,
                    heap_free INTEGER,
                    uptime_s  INTEGER
                )');
                $pdo->exec('CREATE INDEX checkins_device ON checkins (device_id, id)');
                $pdo->exec('CREATE TABLE releases (
                    seq           INTEGER PRIMARY KEY,
                    published_at  INTEGER NOT NULL,
                    issued        TEXT NOT NULL DEFAULT \'\',
                    channel       TEXT NOT NULL DEFAULT \'\',
                    summary_json  TEXT NOT NULL DEFAULT \'{}\',
                    manifest_sha  TEXT NOT NULL DEFAULT \'\'
                )');
                $pdo->exec('CREATE TABLE login_attempts (
                    ip TEXT NOT NULL,
                    at INTEGER NOT NULL
                )');
                $pdo->exec('CREATE INDEX login_attempts_at ON login_attempts (at)');
            }
            $pdo->exec('PRAGMA user_version = ' . self::SCHEMA_VERSION);
            $pdo->exec('COMMIT');
        } catch (\Throwable $e) {
            $pdo->exec('ROLLBACK');
            throw $e;
        }
    }
}
