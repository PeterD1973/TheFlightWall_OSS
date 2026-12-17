<?php
declare(strict_types=1);

/*
 * Loaded by the tiny entry scripts in public/ after their PHP-version check.
 * Defines FW_APP (the app folder, which lives OUTSIDE the web root) and a
 * simple autoloader for the FlightWall\ namespace.
 */

if (!defined('FW_APP')) {
    define('FW_APP', dirname(__DIR__));
}

spl_autoload_register(static function (string $class): void {
    $prefix = 'FlightWall\\';
    if (strncmp($class, $prefix, strlen($prefix)) !== 0) {
        return;
    }
    $file = __DIR__ . '/' . str_replace('\\', '/', substr($class, strlen($prefix))) . '.php';
    if (is_file($file)) {
        require $file;
    }
});

// Never show PHP errors to a visitor; they go to the host's error_log.
ini_set('display_errors', '0');
error_reporting(E_ALL);
