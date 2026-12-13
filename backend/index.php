<?php
// Uncomment the lines below for verbose error output during development.
// Never enable these on a production server.
// ini_set('display_errors', 1);
// ini_set('display_startup_errors', 1);
// error_reporting(E_ALL);

include("../config.php");

// ---------------------------------------------------------------------------
// Authentication
// The client ID is always passed as a URL parameter.
// The token must be passed as the X-Auth-Token header.
// ---------------------------------------------------------------------------
$id = authenticate();

// Firmware >= 1.4.0 reports its version and build target with every call.
$fw_version = fw_param('fw');
$fw_hw      = fw_param('hw');

// ---------------------------------------------------------------------------
// Early-exit for connectivity tests
// The ESP32 calls this endpoint with backend_test=true after an OTA update
// (validation), from the "Test Backend Connection" page and from the
// "Check Remote FW Update" page. Firmware >= 1.4.0 requires ok/id in the body,
// so a server that answers 200 without running this script is not mistaken
// for a working backend. Firmware before 1.4.0 only checks for HTTP 200.
// ---------------------------------------------------------------------------
if (isset($_GET['backend_test']) && $_GET['backend_test'] === "true") {
    $resp = ['ok' => true, 'id' => $id];
    $fw_update = fw_update_for($id, $fw_version, $fw_hw);
    if ($fw_update !== null) $resp['fw_update'] = $fw_update;
    json_response($resp);
}

// ---------------------------------------------------------------------------
// Field manifest parser  (Written by Claude)
//
// New clients send a self-describing "fields=" URL parameter that lists every
// field present in each binary entry in order:
//
//   fields=ts[,m180][,temp][,solar01|solar][,m280]
//   (m180 always present before firmware 1.6.0-t18)
//
// This replaces the old PV_included / 280_included boolean flags and makes
// the protocol forward-compatible: adding a new field only requires adding a
// new token here, without touching the entry-size logic.
//
// Backward compatibility: old clients that do not send "fields=" are handled
// by the legacy fallback block below, which reconstructs the field list from
// the old PV_included and 280_included parameters.
// ---------------------------------------------------------------------------

// Known field tokens and their byte sizes
$known_fields = [
    'ts'    => 4,   // Unix timestamp (uint32_t)
    'm180'  => 4,   // OBIS 1.8.0 consumption counter (uint32_t, unit: 0.1 Wh)
    'temp'  => 4,   // temperature * 100 (int32_t, signed, e.g. 2150 = 21.50 degC, -523 = -5.23 degC)
    'solar' => 4,   // myStrom energy counter, Ws (firmware < 1.4.7)
    'solar01' => 4, // myStrom energy counter, 0.1 Wh, signed (firmware >= 1.4.7)
    'm280'  => 4,   // OBIS 2.8.0 feed-in counter (uint32_t, unit: 0.1 Wh)
];

if (isset($_GET['fields']) && $_GET['fields'] !== '') {
    // --- New protocol: parse the self-describing field manifest ---
    $field_tokens = explode(',', $_GET['fields']);
    $active_fields = [];
    foreach ($field_tokens as $token) {
        $token = trim($token);
        if (isset($known_fields[$token])) {
            $active_fields[$token] = $known_fields[$token];
        }
        // Unknown tokens are silently ignored for forward-compatibility.
        // If a future firmware adds a new field, old backends simply skip it —
        // UNLESS it changes the byte size of existing fields, which it won't.
    }
} else {
    // --- Legacy fallback: reconstruct field list from old boolean flags ---
    // Clients that pre-date the "fields=" parameter send separate flags.
    // ts and m180 are always present in the old protocol.
    $active_fields = ['ts' => 4, 'm180' => 4];

    // Old clients always stored temperature; include it in the legacy path.
    // Note: if an old client sent PV_included without 280_included, the old
    // backend had a bug (it hardcoded offset 16 for 280). This is fixed here.
    $active_fields['temp'] = 4;

    if (isset($_GET['PV_included'])  && $_GET['PV_included']  === "true") {
        $active_fields['solar'] = 4;
    }
    if (isset($_GET['280_included']) && $_GET['280_included'] === "true") {
        $active_fields['m280'] = 4;
    }
}

// Calculate entry size in bytes from the active field list
$entrySize = array_sum($active_fields);

// Reject manifests that contain no known fields (would cause division by zero below).
if ($entrySize === 0) {
    http_response_code(400);
    echo "No valid fields in manifest.";
    exit;
}

// ---------------------------------------------------------------------------
// Read and validate the raw binary POST body.
// The ESP32 sends the entire packed ring-buffer in one request, including
// uninitialised (zero-filled) slots. Those are filtered out below.
// ---------------------------------------------------------------------------

// Reject oversized payloads before reading them into memory.
$contentLength = (int)($_SERVER['CONTENT_LENGTH'] ?? 0);
if ($contentLength > 36864) {
    http_response_code(413);
    echo "Payload too large.";
    exit;
}

$rawData = file_get_contents('php://input');
$rawLen  = strlen($rawData);

// Reject payloads whose length is not an exact multiple of the entry size.
// A mismatch means the field manifest in the URL does not match the firmware,
// or the request body was truncated. An empty body is valid: firmware >= 1.4.0
// calls the backend even without stored values, so it still receives
// fw_update and the call shows up in clients.last_reading.
if (($rawLen % $entrySize) !== 0) {
    http_response_code(400);
    $fields_str = implode(',', array_keys($active_fields));
    echo "Invalid data length: $rawLen bytes, entry size $entrySize (fields: $fields_str).";
    exit;
}

$dataCount = $rawLen / $entrySize;

// ---------------------------------------------------------------------------
// Parse binary entries  (Written by Claude)
//
// Each entry is read field by field using the ordered $active_fields map.
// The running byte offset advances by each field's size, so the parser is
// correct for any combination of enabled fields without hardcoded offsets.
// ---------------------------------------------------------------------------
$entries = [];

for ($i = 0; $i < $dataCount; $i++) {

    $o = $i * $entrySize; // byte offset of this entry in the raw buffer
    $parsed = [];

    foreach ($active_fields as $field_name => $field_size) {
        // "V" = unsigned 32-bit little-endian, matching uint32_t on the ESP32
        $raw = unpack("V", substr($rawData, $o, $field_size))[1];

        // 'temp' is signed on the firmware (int32_t, negative for sub-zero
        // readings). PHP has no portable signed-LE unpack code ("l" depends
        // on machine byte order), so convert manually via two's complement.
        // This works for firmware sent before and after the int32_t struct
        // fix, since the wire bytes are identical either way.
        // myStrom counts both directions (e.g. a battery), so 'solar' and
        // 'solar01' are signed as well; firmware < 1.4.7 sent negative values
        // wrapped to uint32_t, which this undoes too.
        // 0x80000000 (INT32_MIN) in 'temp' / 'solar01' means "no value read"
        // (firmware >= 1.4.7, METER_VALUE_NONE) and is stored as NULL.
        // Deliberately NOT for 'm180': the old SML parser misreads 1.8.0 as
        // exactly 0x80000000 in the valTime window every 18 h 12 min (AB4,
        // TE6). Mapped to NULL it skipped all plausibility checks and was
        // stored together with the garbage 2.8.0 of the same telegram. A
        // missing 1.8.0 is sent by leaving m180 out of the manifest (t18+).
        if (in_array($field_name, ['temp', 'solar01'], true) && $raw === 0x80000000) {
            $raw = null;
        } elseif (in_array($field_name, ['temp', 'solar', 'solar01'], true) && $raw >= 0x80000000) {
            $raw -= 0x100000000;
        }

        $parsed[$field_name] = $raw;
        $o += $field_size;
    }

    // Assign parsed fields to named variables with safe defaults
    $timestamp   = $parsed['ts']    ?? 0;
    // NULL = 1.8.0 not measured: m180 not in the manifest (firmware >=
    // 1.6.0-t18 with "Netzbezug" off).
    // array_key_exists, not ??: a NULL 1.8.0 must stay NULL, not become 0.
    $meter       = array_key_exists('m180', $parsed) ? $parsed['m180'] : null;
    $temperature = $parsed['temp']  ?? null; // NULL: not sent or no value read
    // Always stored in Ws, as before: firmware >= 1.4.7 sends 0.1 Wh (no int32
    // overflow at ~596 kWh), 1 * 0.1 Wh = 360 Ws.
    $meter_solar = array_key_exists('solar01', $parsed)
        ? ($parsed['solar01'] !== null ? $parsed['solar01'] * 360 : null)
        : ($parsed['solar'] ?? null);
    $obis280     = $parsed['m280']  ?? null;

    // TA0, TE0 and TA1 send(t) raw kWh integers (scaler ignored by firmware SML parser).
    // Multiply by 10000 to convert kWh → 0.1 Wh, matching the DB unit.
    // Below 1,000,000 a value can only be raw kWh: in 0.1 Wh it would mean a
    // meter below 100 kWh. (The limits used to be just above the meter
    // readings, e.g. 25000 for TA0; once TA0 passed 25,000 kWh on 2026-11-14
    // its raw values were stored as is and rejected as meter_rollback.)
    if (in_array($id, ['TA0', 'TE0', 'TA1'], true) && $meter !== null && $meter < 1000000)
        {
            $meter *= 10000;
            if ($obis280 !== null) $obis280 *= 10000;
        }

    // -16…-1 in the old 'solar' field are error sentinels from old firmware
    // (the myStrom function returned -1…-5 on failure, sent as uint32_t
    // 0xFFFFFFFF…0xFFFFFFFB) and are treated as "no valid reading" → NULL.
    if (isset($parsed['solar']) && $meter_solar >= -16 && $meter_solar <= -1) $meter_solar = null;

    // Skip uninitialised / empty slots.
    // The ESP32 zeroes the entire buffer on init and after a successful send,
    // so meter_value_180 == 0 reliably identifies an unused slot.
    if ($timestamp === 0 && ($meter === 0 || $meter === null)) continue;

    $entries[] = [
        "timestamp"   => $timestamp,
        "meter"       => $meter,
        "temperature" => $temperature,
        "meter_solar" => $meter_solar,
        "obis280"     => $obis280,
    ];
}

// ---------------------------------------------------------------------------
// Sort entries by client timestamp ascending before inserting.
// The ring-buffer on the ESP32 is not guaranteed to be in chronological
// order: TAF7 (override) entries fill from index 0 upward while TAF14
// (non-override) entries fill from the last index downward, so the two
// groups can interleave in the raw payload.
// ---------------------------------------------------------------------------
usort($entries, fn($a, $b) => $a["timestamp"] <=> $b["timestamp"]);

// ---------------------------------------------------------------------------
// Optional file logging (disabled by default)  
// Set $enable_file_log = true and adjust $log_id to enable CSV logging
// for a specific client ID. Useful for debugging a single device without
// touching the database. Files are written to the log/ subdirectory.
// CSV columns: timestamp;meter;temperature;meter_solar;obis280
// ---------------------------------------------------------------------------
$enable_file_log  = false; // set to true to enable
$log_id           = "BF1"; // only log entries from this client ID
$enable_entry_log = false; // set to true to echo each entry (timestamp meter solar) — breaks the JSON acknowledgement, so devices >= 1.4.0 keep resending

if ($enable_file_log && $id === $log_id && count($entries) > 0) {
    $filename = date("y-m-d-H-i-s") . "-" . $id . ".txt";
    $file = fopen("log/" . $filename, "w");
    if ($file !== false) {
        foreach ($entries as $entry) {
            $line = implode(";", [
                $entry["timestamp"],
                $entry["meter"],
                $entry["temperature"] ?? "",
                $entry["meter_solar"] ?? "",
                $entry["obis280"]     ?? "",
            ]) . "\n";
            fwrite($file, $line);
        }
        fclose($file);
    }
}

// ---------------------------------------------------------------------------
// Database: update client metadata
// ---------------------------------------------------------------------------
$wireframe_str = implode(',', array_keys($active_fields));
update_client_endpoint($id, $wireframe_str, $fw_version);
store_cfg_backup($id);

// ---------------------------------------------------------------------------
// Database: fetch the last known state for this client
// ---------------------------------------------------------------------------
$prev = ["timestamp" => 0, "meter" => 0, "meter_solar" => null, "obis280" => null];

// Time at which the meter value last changed (first row with the current
// value). The power plausibility check below uses it instead of the last row:
// a meter without PIN only shows whole kWh, and with rows every minute (e.g.
// because of a changing myStrom value) one kWh step against the row one minute
// earlier would look like 60 kW. Looked up within the last 200 rows; if the
// value did not change in that span, the oldest of them is used (the computed
// power is then lower, which the check only bounds from above).
$prev_change_ts = 0;

// Use a prepared statement to prevent SQL injection on the $id field.
// The original code built the query with string concatenation, which allowed
// an attacker with a valid token to manipulate the query via the ID parameter.
$stmt = mysqli_prepare($_link,
    "SELECT `meter_value`, `meter_value_PV`, `obis280`, `timestamp_client`
     FROM `sml_v1`
     WHERE `id` = ?
     ORDER BY `timestamp_client` DESC
     LIMIT 200"
);
mysqli_stmt_bind_param($stmt, "s", $id);
mysqli_stmt_execute($stmt);
$result = mysqli_stmt_get_result($stmt);
$rows = [];
while ($row = mysqli_fetch_array($result)) $rows[] = $row;
if ($rows) {
    $prev["meter_solar"] = $rows[0]['meter_value_PV'] !== null ? (float)$rows[0]['meter_value_PV'] : null;
    $prev["obis280"]     = $rows[0]['obis280'] !== null ? (int)$rows[0]['obis280'] : null;
    $prev["timestamp"]   = $rows[0]['timestamp_client'];
    // 1.8.0 can be NULL (not measured). The checks below compare against the
    // last real value; NULL if there is none in the window (then unchecked).
    $prev["meter"] = null;
    foreach ($rows as $r) {
        if ($r['meter_value'] === null) continue;
        if ($prev["meter"] === null) {
            $prev["meter"]  = $r['meter_value'];
            $prev_change_ts = $r['timestamp_client'];
        } elseif ($r['meter_value'] == $prev["meter"]) {
            $prev_change_ts = $r['timestamp_client'];
        } else {
            break;
        }
    }
}
mysqli_stmt_close($stmt);

// ---------------------------------------------------------------------------
// Database: insert valid entries
// The INSERT statement is prepared once and executed for each valid entry
// to avoid re-parsing overhead and to keep the code safe from injection.
// ---------------------------------------------------------------------------
$insert = mysqli_prepare($_link,
    "INSERT INTO `sml_v1`
        (`i`, `id`, `timestamp_server2`, `timestamp_client`,
         `meter_value`, `meter_value_PV`, `temperature`, `obis280`)
     VALUES
        (NULL, ?, ?, ?, ?, ?, ?, ?)"
);

$current_time = time(); // single server timestamp for all inserts in this batch
$inserted  = 0;
$diag_rows = []; // collects all entries with validation result for diagnostic log

// Detect whether this meter sends sub-kWh precision (PIN unlocked).
// Without PIN, meter_value is always a multiple of 10,000 (whole kWh in 0.1 Wh units).
// We look at the 3 most recent distinct meter_value readings: if any is non-divisible
// by 10,000, the meter has PIN precision and 0W readings must not be filtered out.
$is_pin_meter = false;
if ($id !== 'tks') {
    $stmt_pin = mysqli_prepare($_link,
        "SELECT COUNT(*) FROM (
             SELECT DISTINCT meter_value
             FROM (SELECT meter_value FROM `sml_v1` WHERE `id` = ? ORDER BY `i` DESC LIMIT 100) r
             LIMIT 3
         ) d
         WHERE d.meter_value % 10000 != 0"
    );
    mysqli_stmt_bind_param($stmt_pin, "s", $id);
    mysqli_stmt_execute($stmt_pin);
    mysqli_stmt_bind_result($stmt_pin, $decimal_count);
    mysqli_stmt_fetch($stmt_pin);
    mysqli_stmt_close($stmt_pin);
    $is_pin_meter = ($decimal_count > 0);

    $stmt_upd = mysqli_prepare($_link, "UPDATE `clients` SET `pin_meter` = ? WHERE `device_id` = ?");
    $pin_val = $is_pin_meter ? 1 : 0;
    mysqli_stmt_bind_param($stmt_upd, "is", $pin_val, $id);
    mysqli_stmt_execute($stmt_upd);
    mysqli_stmt_close($stmt_upd);
}

// All inserts of a batch run in one transaction: one commit instead of one per
// row, and either the whole batch is stored or none of it. On a database error
// the script answers 500 without an acknowledgement, so the device keeps its
// buffer and resends it on the next call.
mysqli_begin_transaction($_link);
try {
    foreach ($entries as $item) {

        if ($enable_entry_log) echo $item["timestamp"] . " " . $item["meter"] . " " . ($item["meter_solar"] ?? "null") . "\n";

        $rejection = null;

        // Timestamps in the future come from a device clock that is not set
        // correctly (e.g. garbage system time after a software reset). Stored,
        // such an entry would become $prev and every later, correct entry
        // would be rejected as older_than_db_prev. 10 min tolerance for clock drift.
        if ($item["timestamp"] > $current_time + 600) {
            $rejection = "future_timestamp";
        }
        // Entries older than the last known DB entry arrived out of order —
        // typically a TAF14 reading buffered before a TAF7 entry that was already
        // inserted in a previous backend call (e.g. connection dropped after the
        // server responded 200 but before the ESP received it).
        // Skip without advancing $prev so the next newer entry validates correctly.
        elseif ($item["timestamp"] < $prev["timestamp"]) {
            $rejection = "older_than_db_prev";
        }
        // Skip duplicate timestamps — the client may retry a failed send
        elseif ($item["timestamp"] == $prev["timestamp"]) {
            $rejection = "duplicate_timestamp";
        }
        // Skip entries where both meter counters are unchanged — no new energy was measured.
        // Only applies to meters without PIN (whole-kWh precision): on those, identical values
        // carry no information. PIN meters can legitimately report 0 W (e.g. during vacation)
        // with unchanged readings, so we keep those entries.
        // "tks" (fridge thermometer) is excluded entirely — it always reports the same meter value.
        elseif ($id !== 'tks' && !$is_pin_meter && $item["meter"] !== null && $item["meter"] == $prev["meter"] && ($item["meter_solar"] ?? null) === $prev["meter_solar"] && ($item["obis280"] ?? null) === $prev["obis280"]) {
            $rejection = "identical_meter_values";
        }

        // Rollback and power checks only between two real 1.8.0 values.
        if ($rejection === null && $item["meter"] !== null && $prev["meter"] !== null) {
            // Average power since the meter reached its previous value (see
            // $prev_change_ts). meter values are in 0.1 Wh units; timestamps are Unix seconds.
            $delta_energy = ($item["meter"] - $prev["meter"]) / 10.0;          // Wh
            $delta_time   = ($item["timestamp"] - $prev_change_ts) / 3600.0;   // hours
            $power        = ($delta_time > 0) ? ($delta_energy / $delta_time) : 0;

            if ($prev["meter"] > $item["meter"]) {
                $rejection = "meter_rollback(prev=" . $prev["meter"] . ")";
                $power = 0;
            } elseif ($power < 0 || $power > 40000) {
                $rejection = "power_out_of_range(" . round($power) . "W)";
                $power = 0;
            }
        } else {
            $power = 0;
            $delta_energy = 0;
            $delta_time   = 0;
        }

        // Record row for diagnostic log regardless of outcome
        $diag_rows[] = [
            'ts'      => $item["timestamp"],
            'ts_fmt'  => date("Y-m-d H:i:s", $item["timestamp"]),
            // sml_diag.meter / prev_meter are NOT NULL: a NULL 1.8.0 shows as 0 there.
            'meter'   => $item["meter"] ?? 0,
            'solar'   => $item["meter_solar"] ?? "",
            'obis280' => $item["obis280"] ?? "",
            'temp'    => isset($item["temperature"]) ? round($item["temperature"] / 100.0, 2) : "",
            'power_w' => round($power),
            'prev_ts' => $prev["timestamp"],
            'prev_m'  => $prev["meter"] ?? 0,
            'status'  => $rejection ?? "OK",
        ];

        if ($rejection !== null) {
            // do not advance prev, do not insert
            continue;
        }

        // Advance the "previous" pointer so the next entry is validated against
        // this one, not the one loaded from the database
        // A NULL 1.8.0 does not replace the last real value.
        if ($item["meter"] !== null) {
            if ($item["meter"] != $prev["meter"]) $prev_change_ts = $item["timestamp"];
            $prev["meter"] = $item["meter"];
        }
        $prev["timestamp"]   = $item["timestamp"];
        $prev["meter_solar"] = $item["meter_solar"] ?? null;
        $prev["obis280"]     = $item["obis280"] ?? null;

        // Clamp meter value to zero just in case (should never be negative here)
        $meter_val = $item["meter"] !== null ? max(0, $item["meter"]) : null;

        // Temperature is stored as integer * 100 on the ESP32 (e.g. 2150 = 21.50 degC)
        // NULL when no value was read or the field was not sent (vs. 0.0 = a real 0 degC)
        $temp_val = isset($item["temperature"]) ? ($item["temperature"] / 100.0) : null;

        // Optional fields are NULL when not included in this payload (vs. 0 which is a valid reading)
        $solar_val   = $item["meter_solar"] ?? null;
        $obis280_val = $item["obis280"]     ?? null;

        mysqli_stmt_bind_param($insert, "siidddd",
            $id,
            $current_time,
            $item["timestamp"],
            $meter_val,
            $solar_val,
            $temp_val,
            $obis280_val
        );
        if (!mysqli_stmt_execute($insert)) throw new RuntimeException(mysqli_stmt_error($insert));
        $inserted++;
    }
    mysqli_commit($_link);
} catch (Throwable $e) {
    mysqli_rollback($_link);
    error_log("index.php: insert failed for $id, batch rolled back: " . $e->getMessage());
    http_response_code(500);
    echo "Database error.";
    exit;
}

mysqli_stmt_close($insert);


// ---------------------------------------------------------------------------
// Diagnostic log — persisted to sml_diag whenever at least one entry was
// rejected. Stores both accepted and rejected rows for full batch context.
// Entries older than 30 days are removed on a rolling basis.
// ---------------------------------------------------------------------------
$batch_received = count($diag_rows);
$batch_rejected = $batch_received - $inserted;

if ($batch_rejected > 0) {
    $stmt = mysqli_prepare($_link,
        "DELETE FROM sml_diag WHERE device_id = ? AND received_at < NOW() - INTERVAL 30 DAY");
    mysqli_stmt_bind_param($stmt, "s", $id);
    mysqli_stmt_execute($stmt);
    mysqli_stmt_close($stmt);

    // ALTER TABLE sml_diag ADD COLUMN obis280 DOUBLE DEFAULT NULL AFTER solar;
    $stmt = mysqli_prepare($_link,
        "INSERT INTO sml_diag
            (device_id, received_at, batch_received, batch_inserted, batch_rejected,
             entry_index, timestamp_client, meter, solar, obis280, temp_c, power_w,
             prev_ts, prev_meter, status, is_ok)
         VALUES (?, NOW(), ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");

    foreach ($diag_rows as $i => $r) {
        $solar   = ($r['solar']   !== "") ? (float)$r['solar']   : null;
        $obis280 = ($r['obis280'] !== "") ? (float)$r['obis280'] : null;
        $temp_c  = ($r['temp']    !== "") ? (float)$r['temp']    : null;
        $is_ok   = ($r['status'] === "OK") ? 1 : 0;
        $idx     = $i + 1;

        // Types: s device_id, i×6 batch/entry ints, d×3 solar+obis280+temp (nullable),
        //        i×3 power/prev ints, s status, i is_ok
        mysqli_stmt_bind_param($stmt, "siiiiiidddiiisi",
            $id, $batch_received, $inserted, $batch_rejected,
            $idx, $r['ts'], $r['meter'], $solar, $obis280, $temp_c,
            $r['power_w'], $r['prev_ts'], $r['prev_m'], $r['status'], $is_ok
        );
        mysqli_stmt_execute($stmt);
    }
    mysqli_stmt_close($stmt);
}

// ---------------------------------------------------------------------------
// Response body
// bytes/crc32 acknowledge the payload (firmware >= 1.4.0 only clears its
// buffer if they match what it sent). fw_update is set when the device runs a
// different version than assigned in fw_targets.php.
// ota_check is for firmware before 1.4.0: true when a manifest file exists for
// this device ID, signalling the client to fetch fwupdate/<ID>/manifest.json.
// ---------------------------------------------------------------------------
$manifest_path = __DIR__ . '/fwupdate/' . $id . '/manifest.json';
$resp = array_merge([
    'received'  => $batch_received,
    'inserted'  => $inserted,
    'rejected'  => $batch_rejected,
    'ota_check' => file_exists($manifest_path),
], payload_ack($rawData));
$fw_update = fw_update_for($id, $fw_version, $fw_hw);
if ($fw_update !== null) $resp['fw_update'] = $fw_update;
json_response($resp);
?>
