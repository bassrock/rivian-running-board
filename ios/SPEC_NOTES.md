# iOS client: notes on fw/PROTOCOL_V2.md

Where the spec leaves the client a choice, the iOS app does the following. Where possible it matches
`tools/wtctl/SPEC_NOTES.md` so that every client behaves the same. Section numbers refer to PROTOCOL_V2.md.

1. **Retries and resync (§3, §4).** A request is sent once and retransmitted up to 3 times (same `seq`, new
   counter) after the per-type timeout (1.5 s; 3 s for CFG_COMMIT, SET_MODE, CONFIRM, PAGE_END, PAGE_CRCS;
   6 s for FINISH). If all four go unanswered, the client restarts the session with HELLO/AUTH and sends the
   request **once more** in the new session. The response cache is gone after HELLO, so this can execute a
   request twice when only the response was lost; all app requests are idempotent.
2. **Requests that reset the device (§1).** ENTER_DFU, BOOT and REBOOT are never re-sent. If their response
   is lost (it can lose the race with the reset), the client waits 1 s, reconnects/re-authenticates and the
   caller decides from the HELLO `mode` and an authenticated FW_INFO. If the link stays up but the device is
   silent for two handshake rounds, the client drops the link and reconnects.
3. **HELLO retries (§3).** Every HELLO attempt uses a fresh `cn` and a new `seq`; only a HELLO_R with the
   matching `seq` is accepted (a late HELLO_R for an older `cn` would derive the wrong `Ks`). A 0x00 is sent
   before every HELLO.
4. **Wrong key.** A zero-tag `ERR(AUTH)` in answer to AUTH means the device could not verify our tag. The
   client stops immediately and reports "authentication failed" instead of retrying, because every attempt
   counts towards the 5-bad-tag lockout. A HELLO answered with zero-tag `ERR(LOCKED)` is reported as
   "locked out, wait 30 s".
5. **Lost device frames (§3).** Gaps between accepted device counters are summed per session; more than 16
   marks the session for resync before the next request. Three consecutive device frames that fail the tag
   check (window exceeded) do the same. Frames with a bad tag are otherwise dropped silently.
6. **DATA and `seq` (§4, §8).** Every DATA frame takes a new `seq` (and a counter), like a request.
7. **PAGE_END failures (§8, "status 3 or 5 failures").** Status 3 (flash) aborts at once. Otherwise a page is
   abandoned after 5 unsuccessful PAGE_END rounds (status 1 or 2, or `ERR(BUSY/STATE)`). Status 1 resends only
   the missing fragments; `missing` = 0xFF (buffer for another page) or 0 resends all 8. Status 2 resends all.
8. **OTA resume and recovery (§8).** Any other error (timeout, disconnect, reset) during an OTA restarts the
   flow from "connect, FW_INFO" up to 6 times; PAGE_CRCS then skips the pages already written. "Resume" in the
   UI does the same after the user retries.
9. **Which image is new (§8).** FW_INFO `version`, `git` and `size` of the running slot are compared with the
   descriptor inside the image for that slot (not with the manifest `git` string, whose format is not
   specified). Already running but unconfirmed → straight to CONFIRM. CONFIRM answered with `ERR(BUSY)` is
   retried every 2 s up to 15 times. Wrong running slot after BOOT → reported as a rollback, no CONFIRM.
10. **Single `.bin` import (§9).** Accepted when its descriptor is valid; the update fails with a clear message
    if it was built for the other slot than DFU_INFO's `target_slot`. A release `.zip` is checked against its
    manifest (hw_id 3445, sizes, SHA-256, descriptor version = manifest version, descriptor slot = A/B entry).
11. **Config validation (§7).** Blocking errors: the full CFG_COMMIT range list of §7 (`mode` ≤ 3, `bitrate_idx`
    ≤ 2, `dwell_ms` ≤ 10000, `max_run_ms` 500–3500, `oc_counts` ≤ 2300, `oc_hold_ms` 5–80, `oc_blank_ms` ≤ 800,
    `dead_ms` 200–2000, `weld_counts` 100–4095, `min_supply_dv` 90–150, `silent_ms` 500–10000,
    `silent_open_retract_s` 0 (never) or 300–7200, `max_deploys_per_min` 1–24, `n_rules` ≤ 12,
    `retract_delay_ms` ≤ 10000, per rule `debounce` ≤ 50 and `timeout_ms` 50–10000, `options` bits 0–1 only)
    plus structural rule checks (11-bit ids, byte indices ≤ 7, open/closed values inside the mask and
    different, side ≤ 2, csum ≤ 1, speed field inside the 8 data bytes). Advisory warnings (shown, not
    enforced): oc_counts ≥ 1 and rule/speed-rule sanity. The device stays authoritative (CFG_COMMIT reason 2).
    Unused rule slots are written as zeros. Options: bit0 "Disable sleep", bit1 "Sleep without 12 V" (bench).
12. **Config staging across resyncs (§6).** Staging is reset at every AUTH. If a resync happens between the
    CFG_SETs and CFG_COMMIT (detected by a session generation counter), the whole write is repeated once.
13. **Keepalive (§3).** While connected the client sends STATUS (app) or FW_INFO (bootloader) when 15 s passed
    without a request, whether or not a subscription is active, so the 60 s idle drop never happens while the
    app is open. After every HELLO/AUTH it re-sends SUBSCRIBE_STATUS and CAN_SUBSCRIBE.
14. **CAN watch.** CAN_SUBSCRIBE uses change mask 0xFF×8 and `min_interval_ms` = 100 for every watched id
    (max 8, the spec limit).
15. **CAN_SNAPSHOT (§6).** Op 0/1 and op 2 responses share a type; they are decoded by the op of the request.
    The op 0/1/3 status is decoded as 10 bytes; a 3-byte answer (firmware before the black box) is accepted with
    reason/trigger fields 0 (`hasTriggerInfo` false). The app reads frames when the state is frozen (2) or
    rolling (3, the live black box), marks frame `trigger_index` only for a frozen capture, and shows the
    trigger age for state 2 (and state 1 once a manual trigger has fired, where the device reports it).
16. **FW_INFO `boot_ver`.** Assumed to use the `fw_version` encoding (maj<<16 | min<<8 | patch).
17. **Pairing (§10).** The QR scanner and the key field accept `wt1:<serial>:<key hex>` and a bare 32-hex key
    (the serial then comes from the selected BLE advertisement). `devices.json` can be imported; unknown fields
    are ignored and not written back (the app keeps keys in the iOS Keychain, not in that file).
18. **BLE discovery (§1).** The scan accepts peripherals advertising FFE0 *or* a name starting with `WTTB`,
    because it is not confirmed whether the module puts FFE0 in its advertisement. The peripheral UUID is
    remembered per serial after the first connection; if iOS forgets it, the app scans for the name again.
19. **Status `fault` banner.** Shown when `fault_l/r` ≠ 0, a motor state is FAULT, or `safe_mode` is set.
20. **Black-box records (§6).** BUS_HEALTH's diagnostics extension is optional: it is decoded only when all of
    `16 + n_rules` bytes follow the rules (a partial tail is ignored), otherwise `diagnostics` is nil. WAKE
    latencies of 0xFFFF are shown as "none". RULE_STALE rule indices 0–3 are labelled FL/FR/RL/RR.
