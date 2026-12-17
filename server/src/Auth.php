<?php
declare(strict_types=1);

namespace FlightWall;

use PDO;

/** One admin password, a session cookie, CSRF tokens and login throttling. */
final class Auth
{
    private const MAX_FAILS_PER_IP = 5;
    private const MAX_FAILS_TOTAL = 30;
    private const WINDOW_S = 900;

    public function __construct(private Config $cfg, private PDO $pdo)
    {
    }

    public static function isHttps(): bool
    {
        $h = $_SERVER['HTTPS'] ?? '';
        return ($h !== '' && strtolower((string)$h) !== 'off') || (int)($_SERVER['SERVER_PORT'] ?? 0) === 443;
    }

    public function startSession(): void
    {
        if (session_status() === PHP_SESSION_ACTIVE) {
            return;
        }
        session_name('fwadmin');
        session_save_path($this->cfg->dir('sessions'));
        session_set_cookie_params([
            'lifetime' => 0,
            'path'     => '/',
            'secure'   => self::isHttps(),
            'httponly' => true,
            'samesite' => 'Strict',
        ]);
        ini_set('session.use_strict_mode', '1');
        ini_set('session.use_only_cookies', '1');
        ini_set('session.gc_maxlifetime', (string)$this->cfg->int('session_idle_s'));
        ini_set('session.gc_probability', '1');
        ini_set('session.gc_divisor', '50');
        session_start();
        $idle = $this->cfg->int('session_idle_s');
        if (isset($_SESSION['last']) && time() - (int)$_SESSION['last'] > $idle) {
            $this->logout();
            session_start();
        }
        if (isset($_SESSION['user'])) {
            $_SESSION['last'] = time();
        }
    }

    public function loggedIn(): bool
    {
        return ($_SESSION['user'] ?? false) === true;
    }

    public function csrf(): string
    {
        if (!isset($_SESSION['csrf'])) {
            $_SESSION['csrf'] = bin2hex(random_bytes(24));
        }
        return (string)$_SESSION['csrf'];
    }

    public function csrfOk(string $given): bool
    {
        return isset($_SESSION['csrf']) && $given !== '' && hash_equals((string)$_SESSION['csrf'], $given);
    }

    /** @return string|null an error message, or null on success */
    public function login(string $password, string $ip, ?int $now = null): ?string
    {
        $now ??= time();
        $hash = $this->cfg->str('admin_hash');
        if ($hash === '') {
            return 'No admin password is set; run setup.php first.';
        }
        if ($this->locked($ip, $now)) {
            return 'Too many failed attempts. Wait 15 minutes and try again.';
        }
        if (!password_verify($password, $hash)) {
            $this->pdo->prepare('INSERT INTO login_attempts (ip, at) VALUES (?, ?)')->execute([$ip, $now]);
            return 'Wrong password.';
        }
        session_regenerate_id(true);
        $_SESSION = ['user' => true, 'last' => $now, 'csrf' => bin2hex(random_bytes(24))];
        $this->pdo->prepare('DELETE FROM login_attempts WHERE ip = ?')->execute([$ip]);
        return null;
    }

    public function locked(string $ip, int $now): bool
    {
        $since = $now - self::WINDOW_S;
        $s = $this->pdo->prepare('SELECT COUNT(*) FROM login_attempts WHERE ip = ? AND at > ?');
        $s->execute([$ip, $since]);
        if ((int)$s->fetchColumn() >= self::MAX_FAILS_PER_IP) {
            return true;
        }
        $t = $this->pdo->prepare('SELECT COUNT(*) FROM login_attempts WHERE at > ?');
        $t->execute([$since]);
        return (int)$t->fetchColumn() >= self::MAX_FAILS_TOTAL;
    }

    public function logout(): void
    {
        $_SESSION = [];
        if (session_status() === PHP_SESSION_ACTIVE) {
            session_destroy();
        }
    }
}
