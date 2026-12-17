<?php
// Admin site entry point (old-syntax guard first; see report.php for why).
if (!defined('PHP_VERSION_ID') || PHP_VERSION_ID < 80100) {
    header('HTTP/1.1 500 Internal Server Error');
    header('Content-Type: text/plain');
    echo "FlightWall needs PHP 8.1 or newer; this server is running " . PHP_VERSION . ".\n";
    exit;
}
$fwApp = getenv('FLIGHTWALL_APP');
if (!$fwApp) {
    $fwApp = dirname(__DIR__, 3) . '/flightwall-app';
}
if (!is_file($fwApp . '/src/bootstrap.php')) {
    header('HTTP/1.1 500 Internal Server Error');
    header('Content-Type: text/plain');
    echo "FlightWall app folder not found. See server/README.md.\n";
    exit;
}
define('FW_APP', $fwApp);
require $fwApp . '/src/bootstrap.php';
try {
    FlightWall\Admin::serve(FlightWall\Config::load($fwApp));
} catch (Throwable $e) {
    error_log('flightwall admin: ' . $e);
    if (!headers_sent()) {
        http_response_code(500);
        header('Content-Type: text/plain');
    }
    echo "Something went wrong. The details are in the server's error_log.\n";
}
