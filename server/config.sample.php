<?php
/*
 * Copy to <app folder>/config.php (setup.php does this for you), outside the web root.
 * Keep it private: it holds the admin password hash and the report key.
 */
return [
    // Where devices fetch manifest.json, fw/ and data/ from: the public flightwall folder.
    'live_dir' => '/home/USER/additional_domains/daleynet.co.uk/public_html/flightwall',

    // Database, staging area, incoming/ drop folder, sessions. Outside the web root.
    // 'var_dir' => '/home/USER/additional_domains/daleynet.co.uk/flightwall-app/var',

    // password_hash() of the admin password. setup.php makes this; or:  php -r 'echo password_hash("pw", PASSWORD_DEFAULT);'
    'admin_hash' => '',

    // Shared secret the walls use to sign their reports (HMAC-SHA256). Enter the same value on each wall.
    'report_key' => '',

    // How often the walls poll, in seconds. A wall is "quiet" after twice this with no report.
    'poll_interval_s' => 21600,

    // 'public_key_pem' => null,   // defaults to src/public_key.php (the key in the firmware)
    // 'max_devices' => 200,
    // 'allow_http' => false,      // true only for testing on localhost
];
