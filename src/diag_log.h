#pragma once
#include <Arduino.h>

// ---------------------------------------------------------------------------
// Diagnostic instrumentation — TEST BUILDS ONLY. Set SMGW_DIAG to 0 (or remove
// the call sites) for an official release. It answers two field questions on
// N41/TA7 without perturbing the measurement:
//   1. Is the myStrom really slow (>5/10 s) or does it fail some other way?
//   2. Is a meter telegram unusually long, or are the 3001 overflows just the
//      telegram task being starved (several telegrams piling up)?
//
// Timing and length are emitted as device_logs codes (no extra network, so they
// do not add contention on the single-core ESP32-C3). The raw telegram snippet
// is sent to the log.php live-trace endpoint at most every 5 min and can be read
// back from the server access log in Grafana/Loki.
//
//   myStrom read  -> code 200000 + idx*20000 + min(ms,19999)
//                    idx: 0 ok, 2 = 5003 (no response), 4 = 5005 (truncated)
//                    decode: idx = (code-200000)/20000 , ms = (code-200000)%20000
//   telegram len  -> code 400000 + min(len,99999)   (decode: len = code-400000)
//   telegram snip -> log.php ?id=<dev>&ev=tg&len=<n>&hex=<first bytes, hex>
// ---------------------------------------------------------------------------
#define SMGW_DIAG 1

#if SMGW_DIAG
#include <stddef.h>

// Fire-and-forget GET to the log.php live trace (unauthenticated; certificate
// check off). Synchronous, so only call it off the hot paths and rarely.
void Diag_LogPhp(const String& kv);

// Call once per loop(): every 5 min it sends the latest telegram snippet and
// flushes the pending device_logs (so the timing/length codes actually reach the
// backend even when nothing else forces an upload). Low, fixed rate -> no storm.
void Diag_Tick();

// Latest telegram, snapshotted at parse time in telegram.cpp.
extern volatile size_t  g_diag_tg_len;      // full length of the last parsed telegram
extern uint8_t          g_diag_tg_snip[48]; // its first bytes
extern volatile uint8_t g_diag_tg_snip_len;
#endif
