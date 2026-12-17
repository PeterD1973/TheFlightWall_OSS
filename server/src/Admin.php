<?php
declare(strict_types=1);

namespace FlightWall;

use PDO;

/**
 * The admin site: login, devices, releases, upload. Server-rendered HTML, no JavaScript.
 * Every value that came from a device or a file name goes through h() on output.
 */
final class Admin
{
    private Auth $auth;
    private Publisher $pub;
    /** @var array<string,mixed>|null */
    private ?array $live = null;

    public function __construct(private Config $cfg, private PDO $pdo)
    {
        $this->auth = new Auth($cfg, $pdo);
        $this->pub = new Publisher($cfg, $pdo);
    }

    public static function serve(Config $cfg): void
    {
        header('Cache-Control: no-store');
        header('X-Content-Type-Options: nosniff');
        header('X-Frame-Options: DENY');
        header('Referrer-Policy: no-referrer');
        header("Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'; base-uri 'none'");
        if (!Auth::isHttps() && !$cfg->bool('allow_http')) {
            http_response_code(403);
            header('Content-Type: text/plain');
            echo "The admin pages only work over HTTPS. Use the https:// address.\n";
            return;
        }
        (new self($cfg, Db::open($cfg)))->run();
    }

    // ------------------------------------------------------------------ routing

    private function run(): void
    {
        $this->auth->startSession();
        $method = $_SERVER['REQUEST_METHOD'] ?? 'GET';
        $ip = (string)($_SERVER['REMOTE_ADDR'] ?? '');

        if ($method === 'POST') {
            $act = (string)($_POST['act'] ?? '');
            if ($act === 'login') {
                $err = $this->auth->login((string)($_POST['password'] ?? ''), $ip);
                if ($err === null) {
                    $this->redirect('devices');
                }
                $this->page('Sign in', $this->loginForm($err));
                return;
            }
            if (!$this->auth->loggedIn()) {
                $this->redirect('login');
            }
            if (!$this->auth->csrfOk((string)($_POST['csrf'] ?? ''))) {
                http_response_code(403);
                $this->page('Refused', '<p class="bad">That form expired or did not come from this site. Go back and try again.</p>');
                return;
            }
            $this->post($act);
            return;
        }

        $p = (string)($_GET['p'] ?? 'devices');
        if ($p === 'login' || !$this->auth->loggedIn()) {
            $this->page('Sign in', $this->loginForm(null));
            return;
        }
        match ($p) {
            'device'   => $this->devicePage((string)($_GET['id'] ?? '')),
            'releases' => $this->releasesPage(),
            'upload'   => $this->uploadPage(isset($_GET['t']) ? (string)$_GET['t'] : null),
            default    => $this->devicesPage(),
        };
    }

    private function post(string $act): void
    {
        $id = (string)($_POST['id'] ?? '');
        switch ($act) {
            case 'logout':
                $this->auth->logout();
                $this->redirect('login');
                // no break: redirect() exits
            case 'device_save':
                $this->pdo->prepare('UPDATE devices SET label = ?, notes = ? WHERE id = ?')
                    ->execute([self::clip((string)($_POST['label'] ?? ''), 60), self::clip((string)($_POST['notes'] ?? ''), 500), $id]);
                $this->flash('Saved.');
                $this->redirect('device', ['id' => $id]);
                // no break
            case 'device_block':
                $v = (int)($_POST['value'] ?? 0) === 1 ? 1 : 0;
                $this->pdo->prepare('UPDATE devices SET blocked = ? WHERE id = ?')->execute([$v, $id]);
                $this->flash($v ? 'Blocked: its reports are now refused.' : 'Unblocked.');
                $this->redirect('device', ['id' => $id]);
                // no break
            case 'device_hide':
                $v = (int)($_POST['value'] ?? 0) === 1 ? 1 : 0;
                $this->pdo->prepare('UPDATE devices SET hidden = ? WHERE id = ?')->execute([$v, $id]);
                $this->flash($v ? 'Hidden from the list.' : 'Shown again.');
                $this->redirect($v ? 'devices' : 'device', $v ? [] : ['id' => $id]);
                // no break
            case 'device_forget':
                if (($_POST['confirm'] ?? '') !== '1') {
                    $this->flash('Tick the box to confirm forgetting a device.');
                    $this->redirect('device', ['id' => $id]);
                }
                $this->pdo->prepare('DELETE FROM checkins WHERE device_id = ?')->execute([$id]);
                $this->pdo->prepare('DELETE FROM devices WHERE id = ?')->execute([$id]);
                $this->flash('Forgotten. (If that wall is still running it will appear again at its next report; block it instead to keep it out.)');
                $this->redirect('devices');
                // no break
            case 'upload':
                $this->handleUpload();
                // no break
            case 'stage_incoming':
                $name = basename((string)($_POST['name'] ?? ''));
                $src = $this->cfg->dir('incoming') . '/' . $name;
                if (preg_match('/^[A-Za-z0-9][A-Za-z0-9._\-]*\.zip$/D', $name) !== 1 || !is_file($src)) {
                    $this->flash('That file is not in the incoming folder.');
                    $this->redirect('upload');
                }
                // Work on a copy so the original stays in incoming/ until it is published.
                $tmp = $this->cfg->dir('staging') . '/in-' . bin2hex(random_bytes(6)) . '.zip';
                copy($src, $tmp);
                $this->afterStage($this->pub->stage($tmp));
                // no break
            case 'delete_incoming':
                $name = basename((string)($_POST['name'] ?? ''));
                if (preg_match('/^[A-Za-z0-9][A-Za-z0-9._\-]*\.zip$/D', $name) === 1) {
                    @unlink($this->cfg->dir('incoming') . '/' . $name);
                    $this->flash("Deleted $name from the incoming folder.");
                }
                $this->redirect('upload');
                // no break
            case 'publish':
                $res = $this->pub->publish((string)($_POST['token'] ?? ''));
                if ($res['ok']) {
                    $this->flash("Published release {$res['seq']}: {$res['copied']} new file(s), {$res['skipped']} already live. Walls pick it up at their next poll.");
                    $this->redirect('releases');
                }
                $this->flash('NOT published: ' . implode('; ', $res['problems']));
                $this->redirect('upload');
                // no break
            case 'discard':
                $this->pub->discard((string)($_POST['token'] ?? ''));
                $this->flash('Discarded.');
                $this->redirect('upload');
                // no break
            default:
                $this->redirect('devices');
        }
    }

    private function handleUpload(): void
    {
        $f = $_FILES['zip'] ?? null;
        if (!is_array($f) || ($f['error'] ?? UPLOAD_ERR_NO_FILE) !== UPLOAD_ERR_OK || !is_uploaded_file((string)$f['tmp_name'])) {
            $code = is_array($f) ? (int)($f['error'] ?? 0) : -1;
            $this->flash('The upload did not arrive' . ($code === UPLOAD_ERR_INI_SIZE || $code === UPLOAD_ERR_FORM_SIZE
                ? ' (larger than PHP allows; put the zip in the incoming folder instead)' : '') . '.');
            $this->redirect('upload');
        }
        $tmp = $this->cfg->dir('staging') . '/up-' . bin2hex(random_bytes(6)) . '.zip';
        if (!move_uploaded_file((string)$f['tmp_name'], $tmp)) {
            $this->flash('Could not store the upload.');
            $this->redirect('upload');
        }
        $this->afterStage($this->pub->stage($tmp));
    }

    /** @param array<string,mixed> $res */
    private function afterStage(array $res): never
    {
        if ($res['token'] === null) {
            $_SESSION['rejected'] = ['problems' => $res['problems'], 'at' => time()];
            $this->flash('That release was rejected; nothing was changed.');
            $this->redirect('upload');
        }
        $this->redirect('upload', ['t' => $res['token']]);
    }

    private function redirect(string $page, array $q = []): never
    {
        $q = ['p' => $page] + $q;
        header('Location: ?' . http_build_query($q), true, 303);
        exit;
    }

    private function flash(string $msg): void
    {
        $_SESSION['flash'] = $msg;
    }

    // ------------------------------------------------------------------ pages

    private function devicesPage(): void
    {
        $now = time();
        $showHidden = ($_GET['hidden'] ?? '') === '1';
        $rows = $this->pdo->query('SELECT * FROM devices' . ($showHidden ? '' : ' WHERE hidden = 0'))->fetchAll();
        $counts = ['current' => 0, 'behind' => 0, 'quiet' => 0, 'blocked' => 0];
        foreach ($rows as &$d) {
            $d['_status'] = $this->status($d, $now);
            $counts[$d['_status']]++;
        }
        unset($d);
        $rank = ['quiet' => 0, 'behind' => 1, 'current' => 2, 'blocked' => 3];
        usort($rows, static fn($a, $b) => [$rank[$a['_status']], strtolower($a['label'] ?: $a['id'])] <=> [$rank[$b['_status']], strtolower($b['label'] ?: $b['id'])]);

        $live = $this->live();
        $html = '<div class="cards">'
            . $this->card((string)$counts['current'], 'up to date', 'ok')
            . $this->card((string)$counts['behind'], 'behind the live release', $counts['behind'] ? 'warn' : 'ok')
            . $this->card((string)$counts['quiet'], 'quiet (no report for ' . self::dur($this->cfg->staleAfter()) . ')', $counts['quiet'] ? 'bad' : 'ok')
            . '</div>';
        $html .= '<p class="muted">Live release: ' . ($live ? 'seq ' . h((string)($live['seq'] ?? '?')) . ', issued ' . h((string)($live['issued'] ?? '')) : 'none published yet') . '</p>';
        if (!$rows) {
            $html .= '<p>No walls have reported in yet. Enter the report key on a wall\'s config page and it will appear here after its next check-in.</p>';
        } else {
            $html .= '<table><tr><th>Wall</th><th>Status</th><th>Last seen</th><th>Firmware</th><th>Data files</th><th>Last update</th><th>WiFi</th></tr>';
            foreach ($rows as $d) {
                $html .= $this->deviceRow($d, $now);
            }
            $html .= '</table>';
        }
        $html .= '<p class="muted"><a href="?p=devices&amp;hidden=' . ($showHidden ? '0' : '1') . '">' . ($showHidden ? 'Hide hidden walls' : 'Show hidden walls') . '</a></p>';
        $this->page('Walls', $html);
    }

    /** @param array<string,mixed> $d */
    private function deviceRow(array $d, int $now): string
    {
        $name = $d['label'] !== '' ? $d['label'] : 'unnamed ' . substr((string)$d['id'], 0, 6);
        $live = $this->live();
        $fwLive = $live['firmware'][$d['fw_target']]['build'] ?? null;
        $fw = $d['fw_build'] === null ? '?' : 'build ' . (int)$d['fw_build'] . ($d['fw_dirty'] ? ' (dirty)' : '');
        if ($fwLive !== null && $d['fw_build'] !== null && (int)$d['fw_build'] < (int)$fwLive) {
            $fw .= ' <span class="warn">&rarr; ' . (int)$fwLive . '</span>';
        }
        return '<tr class="r-' . h($d['_status']) . '"><td><a href="?p=device&amp;id=' . h(urlencode((string)$d['id'])) . '">' . h($name) . '</a>'
            . ($d['hidden'] ? ' <span class="muted">(hidden)</span>' : '') . '</td>'
            . '<td>' . $this->badge($d['_status']) . '</td>'
            . '<td title="' . h(gmdate('Y-m-d H:i:s', (int)$d['last_seen'])) . ' UTC">' . h(self::ago($now - (int)$d['last_seen'])) . '</td>'
            . '<td>' . $fw . '</td>'
            . '<td>' . $this->assetSummary($d) . '</td>'
            . '<td>' . $this->otaSummary($d, $now) . '</td>'
            . '<td>' . ($d['rssi'] === null ? '?' : (int)$d['rssi'] . ' dBm') . '</td></tr>';
    }

    private function devicePage(string $id): void
    {
        $s = $this->pdo->prepare('SELECT * FROM devices WHERE id = ?');
        $s->execute([$id]);
        $d = $s->fetch();
        if ($d === false) {
            http_response_code(404);
            $this->page('Not found', '<p>No such wall.</p><p><a href="?p=devices">Back to the list</a></p>');
            return;
        }
        $now = time();
        $d['_status'] = $this->status($d, $now);
        $csrf = h($this->auth->csrf());
        $hid = h((string)$d['id']);
        $name = $d['label'] !== '' ? $d['label'] : 'Wall ' . substr((string)$d['id'], 0, 6);

        $rows = [
            ['Status', $this->badge($d['_status'])],
            ['Device id', '<code>' . $hid . '</code>'],
            ['First seen', h(gmdate('Y-m-d H:i', (int)$d['first_seen'])) . ' UTC'],
            ['Last seen', h(gmdate('Y-m-d H:i:s', (int)$d['last_seen'])) . ' UTC (' . h(self::ago($now - (int)$d['last_seen'])) . ')'],
            ['Firmware', $d['fw_build'] === null ? '?' : 'build ' . (int)$d['fw_build'] . ' &middot; ' . h((string)$d['fw_version']) . ($d['fw_dirty'] ? ' (dirty)' : '') . ' &middot; ' . h((string)$d['fw_target'])],
            ['Image', h((string)$d['partition']) . ', ' . h((string)$d['image_state'])],
            ['Last reset', h((string)$d['reset_reason']) . ($d['uptime_s'] !== null ? ', up ' . h(self::dur((int)$d['uptime_s'])) : '')],
            ['Data files', $this->assetSummary($d, true)],
            ['Last update', $this->otaSummary($d, $now, true)],
            ['Memory', $d['heap_free'] === null ? '?' : 'free ' . h(self::kb((int)$d['heap_free'])) . ', lowest ' . h(self::kb((int)$d['heap_min'])) . ', loop stack left ' . (int)$d['stack_left'] . ' B'],
            ['Flash space', $d['fs_free'] === null ? '?' : h(self::kb((int)$d['fs_free'])) . ' free'],
            ['WiFi', $d['rssi'] === null ? '?' : (int)$d['rssi'] . ' dBm'],
        ];
        $html = '<p><a href="?p=devices">&larr; All walls</a></p><table class="kv">';
        foreach ($rows as [$k, $v]) {
            $html .= '<tr><th>' . h($k) . '</th><td>' . $v . '</td></tr>';
        }
        $html .= '</table>';

        $html .= '<h2>Name and notes</h2><form method="post"><input type="hidden" name="csrf" value="' . $csrf . '">'
            . '<input type="hidden" name="act" value="device_save"><input type="hidden" name="id" value="' . $hid . '">'
            . '<p><label>Label<br><input name="label" maxlength="60" value="' . h((string)$d['label']) . '"></label></p>'
            . '<p><label>Notes<br><textarea name="notes" rows="3" maxlength="500">' . h((string)$d['notes']) . '</textarea></label></p>'
            . '<p><button>Save</button></p></form>';

        $html .= '<h2>Housekeeping</h2><div class="inline">'
            . $this->miniForm('device_hide', $hid, 'value', $d['hidden'] ? '0' : '1', $d['hidden'] ? 'Show in list' : 'Hide from list')
            . $this->miniForm('device_block', $hid, 'value', $d['blocked'] ? '0' : '1', $d['blocked'] ? 'Unblock' : 'Block this id')
            . '<form method="post"><input type="hidden" name="csrf" value="' . $csrf . '"><input type="hidden" name="act" value="device_forget">'
            . '<input type="hidden" name="id" value="' . $hid . '"><label><input type="checkbox" name="confirm" value="1"> delete its history</label> '
            . '<button>Forget</button></form></div>';

        $ev = $this->pdo->prepare('SELECT * FROM checkins WHERE device_id = ? AND event <> \'poll\' ORDER BY id DESC LIMIT 50');
        $ev->execute([$id]);
        $html .= '<h2>Events</h2>' . $this->checkinTable($ev->fetchAll(), 'Nothing but routine check-ins so far.');
        $ck = $this->pdo->prepare('SELECT * FROM checkins WHERE device_id = ? ORDER BY id DESC LIMIT 25');
        $ck->execute([$id]);
        $html .= '<h2>Recent check-ins</h2>' . $this->checkinTable($ck->fetchAll(), 'No check-ins.');
        $this->page($name, $html);
    }

    /** @param list<array<string,mixed>> $rows */
    private function checkinTable(array $rows, string $empty): string
    {
        if (!$rows) {
            return '<p class="muted">' . h($empty) . '</p>';
        }
        $t = '<table><tr><th>When (UTC)</th><th>Event</th><th>Detail</th><th>Build</th><th>WiFi</th><th>Free heap</th><th>Uptime</th></tr>';
        foreach ($rows as $r) {
            $bad = in_array($r['event'], ['failed', 'rolled_back'], true);
            $t .= '<tr' . ($bad ? ' class="r-quiet"' : '') . '><td>' . h(gmdate('Y-m-d H:i:s', (int)$r['at'])) . '</td><td>' . h((string)$r['event'])
                . '</td><td>' . h((string)$r['detail']) . '</td><td>' . ($r['fw_build'] === null ? '' : (int)$r['fw_build'])
                . '</td><td>' . ($r['rssi'] === null ? '' : (int)$r['rssi']) . '</td><td>' . ($r['heap_free'] === null ? '' : h(self::kb((int)$r['heap_free'])))
                . '</td><td>' . ($r['uptime_s'] === null ? '' : h(self::dur((int)$r['uptime_s']))) . '</td></tr>';
        }
        return $t . '</table>';
    }

    private function releasesPage(): void
    {
        $live = $this->live();
        $html = '';
        if ($live === null) {
            $html .= '<p>Nothing is published yet. <a href="?p=upload">Upload the first release.</a></p>';
        } else {
            $html .= '<h2>Live now</h2><table class="kv"><tr><th>Sequence</th><td>' . h((string)($live['seq'] ?? '?')) . '</td></tr>'
                . '<tr><th>Issued</th><td>' . h((string)($live['issued'] ?? '')) . '</td></tr>'
                . '<tr><th>Channel</th><td>' . h((string)($live['channel'] ?? '')) . '</td></tr>';
            foreach (($live['firmware'] ?? []) as $t => $e) {
                $html .= '<tr><th>Firmware ' . h((string)$t) . '</th><td>build ' . h((string)($e['build'] ?? '?')) . ' &middot; ' . h((string)($e['version'] ?? '')) . ' &middot; ' . h(self::kb((int)($e['size'] ?? 0))) . '</td></tr>';
            }
            foreach (($live['assets'] ?? []) as $n => $e) {
                $html .= '<tr><th>' . h((string)$n) . '</th><td>version ' . h((string)($e['ver'] ?? '?')) . ' &middot; ' . h(self::kb((int)($e['size'] ?? 0))) . '</td></tr>';
            }
            if (isset($live['logos'])) {
                $html .= '<tr><th>Logos</th><td>version ' . h((string)($live['logos']['ver'] ?? '?')) . ' &middot; ' . h((string)($live['logos']['count'] ?? '?')) . ' logos</td></tr>';
            }
            $html .= '</table>';
            $html .= '<p>' . $this->adoption($live) . '</p>';
        }
        $rel = $this->pdo->query('SELECT * FROM releases ORDER BY seq DESC LIMIT 30')->fetchAll();
        if ($rel) {
            $html .= '<h2>History</h2><table><tr><th>Seq</th><th>Published (UTC)</th><th>Channel</th><th>Firmware</th><th>Data</th></tr>';
            foreach ($rel as $r) {
                $s = json_decode((string)$r['summary_json'], true) ?: [];
                $fw = [];
                foreach (($s['firmware'] ?? []) as $t => $e) {
                    $fw[] = h((string)$t) . ' build ' . h((string)($e['build'] ?? '?'));
                }
                $as = [];
                foreach (($s['assets'] ?? []) as $n => $v) {
                    $as[] = h(preg_replace('/\.bin$/D', '', (string)$n) ?? '') . ' v' . h((string)$v);
                }
                if (isset($s['logos'])) {
                    $as[] = 'logos v' . h((string)$s['logos']);
                }
                $html .= '<tr><td>' . (int)$r['seq'] . '</td><td>' . h(gmdate('Y-m-d H:i', (int)$r['published_at'])) . '</td><td>' . h((string)$r['channel'])
                    . '</td><td>' . implode(', ', $fw) . '</td><td>' . implode(', ', $as) . '</td></tr>';
            }
            $html .= '</table>';
        }
        $html .= '<p><a href="?p=upload">Upload a new release</a></p>';
        $this->page('Releases', $html);
    }

    private function adoption(array $live): string
    {
        $now = time();
        $total = $current = 0;
        foreach ($this->pdo->query('SELECT * FROM devices WHERE hidden = 0 AND blocked = 0')->fetchAll() as $d) {
            $total++;
            if ($this->status($d, $now) === 'current') {
                $current++;
            }
        }
        return h("$current of $total walls are on the live release.");
    }

    private function uploadPage(?string $token): void
    {
        $this->pub->cleanStaging();
        $csrf = h($this->auth->csrf());
        $html = '';
        if (isset($_SESSION['rejected'])) {
            $html .= '<div class="box bad"><strong>Rejected:</strong><ul>';
            foreach ((array)$_SESSION['rejected']['problems'] as $p) {
                $html .= '<li>' . h((string)$p) . '</li>';
            }
            $html .= '</ul></div>';
            unset($_SESSION['rejected']);
        }
        if ($token !== null) {
            $dir = $this->pub->stagedDir($token);
            if ($dir === null) {
                $html .= '<p class="bad">That staged release has expired.</p>';
            } else {
                $html .= $this->preview($dir, $token);
            }
        }
        $html .= '<h2>Upload release.zip</h2>'
            . '<form method="post" enctype="multipart/form-data"><input type="hidden" name="csrf" value="' . $csrf . '"><input type="hidden" name="act" value="upload">'
            . '<p><input type="file" name="zip" accept=".zip" required> <button>Upload and check</button></p>'
            . '<p class="muted">Made by <code>tools/ota_publish.py release</code>. Nothing goes live until you press Publish on the next screen. This host accepts uploads up to '
            . h((string)ini_get('upload_max_filesize')) . '.</p></form>';

        $inc = $this->pub->incoming();
        $html .= '<h2>Or use the incoming folder</h2><p class="muted">Copy a zip into <code>' . h($this->cfg->dir('incoming')) . '</code> by SFTP or the cPanel File Manager.</p>';
        if (!$inc) {
            $html .= '<p class="muted">Nothing waiting.</p>';
        } else {
            $html .= '<table><tr><th>File</th><th>Size</th><th>Modified (UTC)</th><th></th></tr>';
            foreach ($inc as $f) {
                $html .= '<tr><td>' . h($f['name']) . '</td><td>' . h(self::kb($f['size'])) . '</td><td>' . h(gmdate('Y-m-d H:i', $f['mtime'])) . '</td><td class="inline">'
                    . $this->miniForm('stage_incoming', '', 'name', $f['name'], 'Check')
                    . $this->miniForm('delete_incoming', '', 'name', $f['name'], 'Delete') . '</td></tr>';
            }
            $html .= '</table>';
        }
        $this->page('Upload a release', $html);
    }

    private function preview(string $dir, string $token): string
    {
        $v = Verifier::verifyDir($dir, $this->cfg->publicKey());
        $m = $v['manifest'] ?? [];
        $live = $this->pub->liveSeq();
        $csrf = h($this->auth->csrf());
        $t = h($token);
        $ok = !$v['problems'] && is_int($m['seq'] ?? null) && $m['seq'] > $live;
        $h = '<div class="box ' . ($ok ? 'ok' : 'bad') . '"><h2>' . ($ok ? 'Ready to publish' : 'Cannot be published') . '</h2>';
        if ($v['problems']) {
            $h .= '<ul>';
            foreach ($v['problems'] as $p) {
                $h .= '<li>' . h($p) . '</li>';
            }
            $h .= '</ul>';
        } else {
            $h .= '<p>Signature verifies against the public key; every file matches its size and SHA-256.</p>';
        }
        $h .= '<table class="kv"><tr><th>Sequence</th><td>' . h((string)($m['seq'] ?? '?')) . ' (live is ' . $live . ')</td></tr>'
            . '<tr><th>Issued</th><td>' . h((string)($m['issued'] ?? '')) . '</td></tr>';
        foreach (($m['firmware'] ?? []) as $tg => $e) {
            $h .= '<tr><th>Firmware ' . h((string)$tg) . '</th><td>build ' . h((string)($e['build'] ?? '?')) . ' &middot; ' . h((string)($e['version'] ?? '')) . '</td></tr>';
        }
        $liveM = $this->live();
        foreach (($m['assets'] ?? []) as $n => $e) {
            $old = $liveM['assets'][$n]['ver'] ?? null;
            $h .= '<tr><th>' . h((string)$n) . '</th><td>version ' . h((string)($e['ver'] ?? '?'))
                . ($old === null ? ' (new)' : ((int)$old === (int)($e['ver'] ?? 0) ? ' (unchanged)' : ' (was ' . h((string)$old) . ')')) . '</td></tr>';
        }
        if (isset($m['logos'])) {
            $h .= '<tr><th>Logos</th><td>version ' . h((string)($m['logos']['ver'] ?? '?')) . ' &middot; ' . h((string)($m['logos']['count'] ?? '?')) . ' logos'
                . (isset($liveM['logos']['ver']) ? ' (was v' . h((string)$liveM['logos']['ver']) . ')' : '') . '</td></tr>';
        }
        $h .= '</table>';
        if ($ok) {
            $h .= '<form method="post" class="inline"><input type="hidden" name="csrf" value="' . $csrf . '"><input type="hidden" name="act" value="publish"><input type="hidden" name="token" value="' . $t . '"><button class="primary">Publish</button></form> ';
        }
        $h .= '<form method="post" class="inline"><input type="hidden" name="csrf" value="' . $csrf . '"><input type="hidden" name="act" value="discard"><input type="hidden" name="token" value="' . $t . '"><button>Discard</button></form></div>';
        return $h;
    }

    // ------------------------------------------------------------------ bits and pieces

    /** @return array<string,mixed>|null the live manifest */
    private function live(): ?array
    {
        return $this->live ??= $this->pub->liveManifest();
    }

    /** @param array<string,mixed> $d */
    private function status(array $d, int $now): string
    {
        if ((int)$d['blocked'] === 1) {
            return 'blocked';
        }
        if ($now - (int)$d['last_seen'] > $this->cfg->staleAfter()) {
            return 'quiet';
        }
        return $this->behindReasons($d) ? 'behind' : 'current';
    }

    /** @return list<string> what this wall lacks compared with the live manifest */
    private function behindReasons(array $d): array
    {
        $live = $this->live();
        if ($live === null) {
            return [];
        }
        $why = [];
        $fw = $live['firmware'][$d['fw_target']]['build'] ?? null;
        if ($fw !== null && $d['fw_build'] !== null && (int)$d['fw_build'] < (int)$fw) {
            $why[] = 'firmware';
        }
        $have = json_decode((string)$d['assets_json'], true);
        $have = is_array($have) ? $have : [];
        foreach (($live['assets'] ?? []) as $name => $e) {
            if (isset($have[$name]) && (int)$have[$name] < (int)($e['ver'] ?? 0)) {
                $why[] = (string)$name;
            }
        }
        if (isset($live['logos']['ver']) && $d['logos_ver'] !== null && (int)$d['logos_ver'] < (int)$live['logos']['ver']) {
            $why[] = 'logos';
        }
        return $why;
    }

    /** @param array<string,mixed> $d */
    private function assetSummary(array $d, bool $long = false): string
    {
        $have = json_decode((string)$d['assets_json'], true);
        $have = is_array($have) ? $have : [];
        $live = $this->live();
        if (!$have && $d['logos_ver'] === null) {
            return '<span class="muted">not reported</span>';
        }
        $parts = [];
        foreach ($have as $name => $ver) {
            $want = $live['assets'][$name]['ver'] ?? null;
            $behind = $want !== null && (int)$ver < (int)$want;
            $label = $long ? (string)$name : (string)preg_replace('/\.bin$/D', '', (string)$name);
            $parts[] = '<span class="' . ($behind ? 'warn' : 'ok') . '">' . h($label) . ' ' . ((int)$ver === 0 ? 'none' : 'v' . (int)$ver)
                . ($behind ? ' &rarr; v' . (int)$want : '') . '</span>';
        }
        if ($d['logos_ver'] !== null) {
            $want = $live['logos']['ver'] ?? null;
            $behind = $want !== null && (int)$d['logos_ver'] < (int)$want;
            $parts[] = '<span class="' . ($behind ? 'warn' : 'ok') . '">logos v' . (int)$d['logos_ver'] . ($behind ? ' &rarr; v' . (int)$want : '') . '</span>';
        }
        return implode($long ? '<br>' : ', ', $parts);
    }

    /** @param array<string,mixed> $d */
    private function otaSummary(array $d, int $now, bool $long = false): string
    {
        if ($d['ota_at'] === null) {
            return '<span class="muted">none</span>';
        }
        $bad = in_array($d['ota_result'], ['failed', 'rolled_back'], true);
        $s = '<span class="' . ($bad ? 'bad' : '') . '">' . h((string)$d['ota_result']) . '</span>';
        if ($d['ota_detail'] !== '') {
            $s .= ': ' . h((string)$d['ota_detail']);
        }
        return $s . ' <span class="muted">' . h(self::ago($now - (int)$d['ota_at'])) . '</span>';
    }

    private function badge(string $status): string
    {
        $text = ['current' => 'up to date', 'behind' => 'behind', 'quiet' => 'quiet', 'blocked' => 'blocked'][$status] ?? $status;
        return '<span class="badge b-' . h($status) . '">' . h($text) . '</span>';
    }

    private function card(string $n, string $label, string $cls): string
    {
        return '<div class="card ' . $cls . '"><div class="n">' . h($n) . '</div><div>' . h($label) . '</div></div>';
    }

    private function miniForm(string $act, string $id, string $field, string $value, string $label): string
    {
        return '<form method="post" class="inline"><input type="hidden" name="csrf" value="' . h($this->auth->csrf()) . '"><input type="hidden" name="act" value="' . h($act) . '">'
            . ($id !== '' ? '<input type="hidden" name="id" value="' . h($id) . '">' : '')
            . '<input type="hidden" name="' . h($field) . '" value="' . h($value) . '"><button>' . h($label) . '</button></form>';
    }

    private function loginForm(?string $err): string
    {
        return ($err !== null ? '<p class="bad">' . h($err) . '</p>' : '')
            . '<form method="post"><input type="hidden" name="act" value="login">'
            . '<p><label>Password<br><input type="password" name="password" autocomplete="current-password" autofocus required></label></p>'
            . '<p><button class="primary">Sign in</button></p></form>';
    }

    private function page(string $title, string $body): void
    {
        header('Content-Type: text/html; charset=utf-8');
        $flash = '';
        if (isset($_SESSION['flash'])) {
            $flash = '<div class="box flash">' . h((string)$_SESSION['flash']) . '</div>';
            unset($_SESSION['flash']);
        }
        $nav = '';
        if ($this->auth->loggedIn()) {
            $nav = '<nav><a href="?p=devices">Walls</a> <a href="?p=releases">Releases</a> <a href="?p=upload">Upload</a>'
                . '<form method="post" class="inline right"><input type="hidden" name="csrf" value="' . h($this->auth->csrf()) . '"><input type="hidden" name="act" value="logout"><button>Sign out</button></form></nav>';
        }
        echo '<!doctype html><html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">'
            . '<meta name="robots" content="noindex"><title>' . h($title) . ' &middot; FlightWall</title><style>' . self::css() . '</style></head><body>'
            . '<header><strong>FlightWall</strong> updates</header>' . $nav . '<main><h1>' . h($title) . '</h1>' . $flash . $body . '</main></body></html>';
    }

    private static function css(): string
    {
        return 'body{font:15px/1.45 system-ui,sans-serif;margin:0;color:#1c2024;background:#f6f7f9}header{background:#12202e;color:#fff;padding:10px 20px}'
            . 'nav{background:#fff;border-bottom:1px solid #d9dde3;padding:8px 20px;display:flex;gap:18px;align-items:center}nav .right{margin-left:auto}'
            . 'main{max-width:1100px;margin:0 auto;padding:12px 20px 40px}h1{font-size:22px}h2{font-size:17px;margin-top:28px}'
            . 'table{border-collapse:collapse;width:100%;background:#fff}th,td{border:1px solid #d9dde3;padding:6px 9px;text-align:left;vertical-align:top}th{background:#eef0f4;font-weight:600}'
            . 'table.kv th{width:170px}a{color:#0b5cad}code{background:#eef0f4;padding:1px 4px;border-radius:3px}.muted{color:#6b7480}'
            . '.ok{color:#17692f}.warn{color:#a15c00}.bad{color:#b3261e}.box{border:1px solid #d9dde3;background:#fff;border-radius:6px;padding:10px 14px;margin:12px 0}'
            . '.box.ok{border-color:#9bd0aa;background:#f1faf3;color:inherit}.box.bad{border-color:#e6a8a3;background:#fdf3f2;color:inherit}.flash{background:#fff8e1;border-color:#e6d28f}'
            . '.cards{display:flex;gap:12px;flex-wrap:wrap}.card{background:#fff;border:1px solid #d9dde3;border-radius:6px;padding:10px 16px;min-width:140px}.card .n{font-size:28px;font-weight:700}'
            . '.badge{padding:2px 8px;border-radius:10px;font-size:13px;color:#fff;background:#6b7480}.b-current{background:#17692f}.b-behind{background:#c77700}.b-quiet{background:#b3261e}'
            . '.r-quiet td{background:#fdf3f2}.r-behind td{background:#fffaf0}.inline{display:inline-flex;gap:8px;align-items:center;margin:0}'
            . 'input,textarea{font:inherit;padding:5px 7px;border:1px solid #b9c0ca;border-radius:4px;width:min(420px,100%);box-sizing:border-box}input[type=checkbox],input[type=file]{width:auto}'
            . 'button{font:inherit;padding:5px 12px;border:1px solid #8b95a3;border-radius:4px;background:#fff;cursor:pointer}button.primary{background:#0b5cad;border-color:#0b5cad;color:#fff}';
    }

    // ------------------------------------------------------------------ formatting

    private static function clip(string $s, int $max): string
    {
        return trim(substr(preg_replace('/[\x00-\x08\x0B\x0C\x0E-\x1F\x7F]/', ' ', $s) ?? '', 0, $max));
    }

    public static function ago(int $s): string
    {
        if ($s < 0) {
            $s = 0;
        }
        return $s < 90 ? 'just now' : self::dur($s) . ' ago';
    }

    public static function dur(int $s): string
    {
        if ($s < 3600) {
            return max(1, intdiv($s, 60)) . ' min';
        }
        if ($s < 172800) {
            return round($s / 3600, 1) . ' h';
        }
        return intdiv($s, 86400) . ' days';
    }

    public static function kb(int $b): string
    {
        return $b >= 1048576 ? round($b / 1048576, 2) . ' MB' : ($b >= 1024 ? round($b / 1024, 1) . ' KB' : $b . ' B');
    }
}

/** HTML-escape for output. */
function h(string $s): string
{
    return htmlspecialchars($s, ENT_QUOTES | ENT_SUBSTITUTE, 'UTF-8');
}
