<?php

include("credentials.php");

function authenticate(): string {
    global $_link;
    $id    = $_GET['ID']    ?? '';
    $token = $_SERVER['HTTP_X_AUTH_TOKEN'] ?? '';
    $stmt = mysqli_prepare($_link, "SELECT token FROM clients WHERE device_id = ? LIMIT 1");
    mysqli_stmt_bind_param($stmt, "s", $id);
    mysqli_stmt_execute($stmt);
    $result = mysqli_stmt_get_result($stmt);
    $row    = mysqli_fetch_assoc($result);
    mysqli_stmt_close($stmt);
    if (!$row || !hash_equals($row['token'], hash('sha256', $token))) {
        http_response_code(403);
        echo "Access denied.";
        exit;
    }
    return $id;
}

// Sends $data as JSON with an explicit Content-Length (prevents chunked transfer
// encoding, which the ESP32 response reader does not decode) and ends the script.
function json_response(array $data, int $status = 200): void {
    http_response_code($status);
    $body = json_encode($data);
    header('Content-Type: application/json');
    header('Content-Length: ' . strlen($body));
    echo $body;
    exit;
}

// Acknowledgement for an uploaded binary payload. The device compares both
// values with what it sent and only discards its buffer if they match, so a
// misconfigured server that answers 200 without running this code cannot make
// the device drop data. Must only be sent after the payload was fully processed.
function payload_ack(string $raw): array {
    return ['bytes' => strlen($raw), 'crc32' => hash('crc32b', $raw)];
}

// ---------------------------------------------------------------------------
// Firmware assignment (firmware >= 1.4.0, see FW_UPDATE.md)
// Both the assignment and the release binaries live next to this file, i.e.
// outside the web root, so neither is publicly readable.
// ---------------------------------------------------------------------------
define('FW_TARGETS_FILE', __DIR__ . '/fw_targets.php');
define('FW_RELEASES_DIR', __DIR__ . '/fw_releases');

// Value of a version/target URL parameter (fw, hw, version), or null if
// absent or invalid. Only these characters can reach file paths and responses.
function fw_param(string $name): ?string {
    $v = $_GET[$name] ?? '';
    return (is_string($v) && preg_match('/^[0-9A-Za-z._-]{1,32}$/', $v)) ? $v : null;
}

// Firmware version assigned to a device: its own entry in fw_targets.php,
// otherwise 'default'. An explicit null entry exempts the device from 'default'.
function fw_target_version(string $id): ?string {
    if (!is_file(FW_TARGETS_FILE)) return null;
    $targets = include FW_TARGETS_FILE;
    if (!is_array($targets)) return null;
    $devices = $targets['devices'] ?? [];
    $v = array_key_exists($id, $devices) ? $devices[$id] : ($targets['default'] ?? null);
    return (is_string($v) && $v !== '') ? $v : null;
}

// Release manifest for fw_releases/v<version>/<hw>/manifest.json (same layout
// as manifests/ in the firmware repo), with 'path' set to the binary. Returns
// null if the release is missing or inconsistent.
function fw_release_manifest(?string $version, ?string $hw): ?array {
    if ($version === null || $hw === null) return null;
    if (!preg_match('/^[0-9A-Za-z._-]{1,32}$/', $version) || !preg_match('/^[0-9A-Za-z_-]{1,32}$/', $hw)) return null;
    $dir  = FW_RELEASES_DIR . "/v$version/$hw";
    $json = @file_get_contents("$dir/manifest.json");
    $m    = $json !== false ? json_decode($json, true) : null;
    if (!is_array($m) || ($m['version'] ?? '') !== $version) return null;
    $file   = basename($m['filename'] ?? '');
    $sha256 = strtolower($m['sha256'] ?? '');
    if ($file === '' || !is_file("$dir/$file") || !preg_match('/^[0-9a-f]{64}$/', $sha256)) return null;
    if ((int)($m['size'] ?? -1) !== filesize("$dir/$file")) return null;
    $m['sha256'] = $sha256;
    $m['path']   = "$dir/$file";
    return $m;
}

// Stepping stones: versions a device must have run before it is updated past
// them. A device below a stone gets the stone first, whatever version it is
// assigned; after it has validated the stone and reports it, the next call
// offers the next stone or the assigned version. Downgrades go direct.
// Kept here (in git), not in fw_targets.php, because a stone is a property of
// the releases, not of a deployment. Every stone needs its release in
// fw_releases/ for every build target.
//   1.5.4  creates the rescue copy of the connection settings and the
//          backend config backup, which 1.6.0 (IotWebConf removal) relies on.
const FW_STEPPING_STONES = ['1.5.4'];

// Version to offer a device running $fw that is assigned $target.
function fw_next_step(string $fw, string $target): string {
    if (version_compare($target, $fw, '<=')) return $target;
    $stones = FW_STEPPING_STONES;
    usort($stones, 'version_compare');
    foreach ($stones as $stone) {
        if (version_compare($fw, $stone, '<') && version_compare($stone, $target, '<')) return $stone;
    }
    return $target;
}

// fw_update object for a response, or null if the device runs its assigned
// version. Firmware before 1.4.0 sends no fw/hw and is handled by the old
// per-device fwupdate/<ID>/manifest.json instead.
function fw_update_for(string $id, ?string $fw, ?string $hw): ?array {
    if ($fw === null || $hw === null) return null;
    $target = fw_target_version($id);
    if ($target === null || $target === $fw) return null;
    $offer = fw_next_step($fw, $target);
    $m = fw_release_manifest($offer, $hw);
    if ($m === null) {
        error_log("fw_update: release v$offer/$hw missing or invalid (device $id, assigned $target)");
        return null;
    }
    // Firmware >= 1.5.4 reports the size of its app partition (app=). Most field
    // devices still have the old 1310720-byte slot; a larger image would be
    // refused by the device anyway, so it is not offered at all.
    $app = $_GET['app'] ?? '';
    if (is_string($app) && preg_match('/^[0-9]{1,10}$/', $app) && (int)$m['size'] > (int)$app) {
        error_log("fw_update: v$offer/$hw ({$m['size']} bytes) does not fit the app partition of $id ($app bytes)");
        return null;
    }
    return ['version' => $offer, 'sha256' => $m['sha256'], 'size' => (int)$m['size']];
}

// Config backup (FW >= 1.5.4): the device sends its non-secret settings as JSON
// in the X-Cfg-Backup header (percent-encoded JSON) once after boot, after a
// config save and once a day. Stored re-encoded for a later restore. Separate statement and
// all errors caught: a missing column (migration not yet run) or a bad value
// must never break the meter upload.
function store_cfg_backup(string $id): void {
    global $_link;
    $raw = $_SERVER['HTTP_X_CFG_BACKUP'] ?? null;
    if ($raw === null || $raw === '' || strlen($raw) > 8000) return;
    $cfg = json_decode(rawurldecode($raw), true);
    if (!is_array($cfg)) { error_log("cfg_backup: invalid JSON from $id"); return; }
    $json = json_encode($cfg, JSON_UNESCAPED_SLASHES | JSON_UNESCAPED_UNICODE);
    try {
        $stmt = mysqli_prepare($_link, "UPDATE clients SET cfg_backup = ?, cfg_backup_at = NOW() WHERE device_id = ?");
        if ($stmt === false) { error_log("cfg_backup: prepare failed (column missing?)"); return; }
        mysqli_stmt_bind_param($stmt, "ss", $json, $id);
        mysqli_stmt_execute($stmt);
        mysqli_stmt_close($stmt);
    } catch (Throwable $e) {
        error_log("cfg_backup: " . $e->getMessage());
    }
}

function update_client_endpoint(string $id, ?string $wireframe = null, ?string $fw_version = null, ?string $cfg_version = null): void {
    global $_link;
    $scheme   = (!empty($_SERVER['HTTPS']) && $_SERVER['HTTPS'] !== 'off') ? 'https' : 'http';
    $endpoint = $scheme . '://' . ($_SERVER['HTTP_HOST'] ?? 'unknown') . ($_SERVER['SCRIPT_NAME'] ?? '');
    // IP param: current firmware sends the full IPv4 ("192.168.0.3"); older firmware
    // sends only the last octet as an integer (0..255). Accept both.
    $ip_in    = isset($_GET['IP']) ? trim($_GET['IP']) : '';
    $ip_full  = null;
    $ip_octet = null;
    if (filter_var($ip_in, FILTER_VALIDATE_IP, FILTER_FLAG_IPV4)) {
        $ip_full  = $ip_in;
        $parts    = explode('.', $ip_in);
        $ip_octet = (int)end($parts);                 // keep ip_last_octet populated for compatibility
    } elseif ($ip_in !== '' && ctype_digit($ip_in)) {
        $o = (int)$ip_in;
        if ($o >= 0 && $o <= 255) $ip_octet = $o;     // legacy firmware: octet only
    }

    // RSSI param: WiFi signal strength in dBm (negative). Store only a plausible value.
    $rssi = null;
    if (isset($_GET['RSSI']) && is_numeric($_GET['RSSI'])) {
        $r = (int)$_GET['RSSI'];
        if ($r <= 0 && $r >= -120) $rssi = $r;
    }

    $sets   = ["endpoint = ?", "last_reading = NOW()"];
    $types  = "s";
    $params = [$endpoint];

    if ($ip_full !== null)     { $sets[] = "ip_address = ?";    $types .= "s"; $params[] = $ip_full; }
    if ($ip_octet !== null)    { $sets[] = "ip_last_octet = ?"; $types .= "i"; $params[] = $ip_octet; }
    if ($rssi !== null)        { $sets[] = "rssi = ?";         $types .= "i"; $params[] = $rssi; }
    if ($wireframe !== null)   { $sets[] = "wireframe = ?";     $types .= "s"; $params[] = $wireframe; }
    if ($fw_version !== null)  { $sets[] = "fw_version = ?";    $types .= "s"; $params[] = $fw_version; }
    if ($cfg_version !== null) { $sets[] = "cfg_version = ?";   $types .= "s"; $params[] = $cfg_version; }

    $params[] = $id;
    $types   .= "s";

    $stmt = mysqli_prepare($_link, "UPDATE clients SET " . implode(", ", $sets) . " WHERE device_id = ?");
    mysqli_stmt_bind_param($stmt, $types, ...$params);
    mysqli_stmt_execute($stmt);
    mysqli_stmt_close($stmt);
}
