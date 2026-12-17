<?php
declare(strict_types=1);

namespace FlightWall;

/**
 * Settings, read from <app>/config.php (see config.sample.php). Plain array in, typed getters out.
 */
final class Config
{
    /** @var array<string,mixed> */
    private array $v;

    /** @param array<string,mixed> $values */
    public function __construct(array $values, private string $appDir)
    {
        $this->v = $values + self::defaults($appDir);
    }

    public static function load(string $appDir): self
    {
        $file = $appDir . '/config.php';
        if (!is_file($file)) {
            throw new \RuntimeException('config.php is missing in ' . $appDir . ' (run setup.php, or copy config.sample.php)');
        }
        $values = require $file;
        if (!is_array($values)) {
            throw new \RuntimeException('config.php must return an array');
        }
        return new self($values, $appDir);
    }

    /** @return array<string,mixed> */
    private static function defaults(string $appDir): array
    {
        return [
            'var_dir'         => $appDir . '/var',
            'live_dir'        => null,          // where devices fetch files: the public flightwall folder
            'admin_hash'      => '',
            'report_key'      => '',
            'public_key_pem'  => null,
            'poll_interval_s' => 21600,         // what the walls are set to; staleness is 2x this
            'max_devices'     => 200,
            'max_zip_bytes'   => 24 * 1024 * 1024,
            'max_unpacked'    => 48 * 1024 * 1024,
            'max_files'       => 1500,
            'allow_http'      => false,         // local testing only; admin refuses plain HTTP otherwise
            'session_idle_s'  => 7200,
        ];
    }

    public function appDir(): string
    {
        return $this->appDir;
    }

    public function str(string $k): string
    {
        return (string)($this->v[$k] ?? '');
    }

    public function int(string $k): int
    {
        return (int)($this->v[$k] ?? 0);
    }

    public function bool(string $k): bool
    {
        return (bool)($this->v[$k] ?? false);
    }

    public function varDir(): string
    {
        return rtrim($this->str('var_dir'), '/');
    }

    public function liveDir(): string
    {
        $d = $this->v['live_dir'];
        if (!is_string($d) || $d === '') {
            throw new \RuntimeException('config.php: live_dir is not set');
        }
        return rtrim($d, '/');
    }

    public function publicKey(): string
    {
        $k = $this->v['public_key_pem'];
        if (is_string($k) && $k !== '') {
            return $k;
        }
        return (string)require __DIR__ . '/public_key.php';
    }

    /** A wall counts as quiet after two missed polls. */
    public function staleAfter(): int
    {
        return max(60, 2 * $this->int('poll_interval_s'));
    }

    /** Make a sub-folder of var/ (0700-ish) and return its path. */
    public function dir(string $name): string
    {
        $p = $this->varDir() . '/' . $name;
        if (!is_dir($p) && !@mkdir($p, 0750, true) && !is_dir($p)) {
            throw new \RuntimeException('cannot create ' . $p);
        }
        return $p;
    }
}
