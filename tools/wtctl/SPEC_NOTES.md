# wtctl: notes on fw/PROTOCOL_V2.md

Places where the spec leaves a choice to the client, and what `wtctl` (and the vendored copy in the Home
Assistant integration) does. Section numbers refer to PROTOCOL_V2.md.

1. **HELLO retries (§3, §4).** HELLO_R does not echo `cn`, and HELLO is never answered from the cache. The
   client therefore sends every HELLO attempt with a fresh `cn` **and a new `seq`**, and accepts only a
   HELLO_R whose `seq` matches the latest attempt. A late HELLO_R for an earlier attempt is ignored (it
   would derive the wrong `Ks`).
2. **DATA and `seq` (§4, §8).** DATA is treated as a request for numbering: every DATA frame takes a new
   `seq` (and consumes a counter, as every tagged frame does). Nothing in the bootloader depends on it.
3. **"Status 3 or 5 failures on one page: abort" (§8).** Read as: PAGE_END status 3 (flash) aborts at once;
   otherwise a page is abandoned after 5 unsuccessful PAGE_END rounds (status 1/2, or `ERR(STATE|BUSY)`).
   *Proposed wording:* "Status 3 on a page, or 5 unsuccessful attempts on one page: abort and report."
4. **Retry after resync (§3, §4).** When all retransmissions time out (or a zero-tag `ERR(AUTH)` arrives),
   the client re-runs HELLO/AUTH and re-sends the request **once** in the new session. The response cache
   is cleared by HELLO, so this can execute a request twice if only the response was lost; every app
   request is idempotent (a MOVE to the end stop is). BOOT is never retried: its response can lose the race
   with the reset, so the client reconnects and decides from FW_INFO.
5. **Lost device frames (§3).** "More than 16 lost device frames" is counted cumulatively per session from
   the gaps in accepted device counters; the next request then starts with HELLO.
6. **Keepalive (§3).** While a subscription (STATUS, CAN, or `log --follow`) is active the client sends
   STATUS whenever 15 s passed without a request. After a resync it re-sends SUBSCRIBE_STATUS /
   CAN_SUBSCRIBE, because HELLO cleared them on the device.
7. **CAN_SNAPSHOT responses (§6).** The op 0/1/3 and op 2 responses cannot be told apart by type; the client
   decodes by the op of its own request. A 3-byte status (firmware before the black box) is accepted, with
   `reason`/`trigger_index`/`trigger_age_ms` 0. The firmware reports a manual capture that is past its trigger as
   state 1 (armed) with a nonzero `trigger_age_ms`; the client treats the trigger fields as meaningful in states
   2 and 4 and in that case. `trigger_index` = `count` (the bus went silent after the trigger) is shown as
   "trigger after the last frame".
8. **Config ranges (§7).** `Config.validate()` implements the complete CFG_COMMIT range list of §7 (the same
   as `tools/wtimage.py validate_config` and `fw/app/core/config.c`), including `silent_open_retract_s` 0 (never)
   or 300..7200 (default 1800), the rule checks for the first `n_rules` rules only, and `options` bits 0 (sleep
   disabled) and 1 (sleep without 12 V, bench only; also reported by `Config.warnings()`). The remaining
   plausibility checks (over-current threshold ≥ 1, an enabled rule with mask 0, values outside the mask) are only
   warnings (`Config.warnings()`, printed by `config set`). Unused rule slots are zero bytes; only the first
   `n_rules` are shown.
9. **LOG_READ `max` = 0.** Not used by the client (the CLI reads `max` = 1 to learn `head`/`oldest`).
10. **Which image is "the new one" (§8).** The client compares FW_INFO `version` **and** `git` of the running
    slot with the descriptor inside the image (not the manifest strings; the manifest `git` format is not
    specified). The bundle's manifest `version` must match the descriptors, sizes and sha256 must match.
    Running `ota` again with an image that is already running and confirmed is a no-op; already running but
    unconfirmed goes straight to CONFIRM.
11. **FW_INFO `boot_ver`.** Assumed to use the `fw_version` encoding (maj<<16 | min<<8 | patch).
12. **Transport resets (§1).** After REBOOT / ENTER_DFU / BOOT the client waits 1 s and sends HELLO on the
    existing link if it is still up, otherwise reconnects; if the link is up but the device stays silent it
    drops and reconnects. The TCP simulator is not paced (pass `pace=True` to `TcpTransport` to emulate BLE).
13. **Key QR.** `wtctl keys add wt1:<serial>:<hex>` and the HA config flow accept the provisioning QR text
    of `tools/provision.py`.
14. **Unused bits.** Unknown `caps` bits, longer structs and unknown notification types are ignored.
15. **BUS_HEALTH extension (§6).** Decoded only when the whole extension (16 + `n_rules` bytes) is present;
    otherwise the counters are `None` (older firmware). Bytes after it are ignored.
16. **Event records (§6).** Unknown types and unknown cause/source/reason codes are shown raw. WAKE latencies of
    0xFFFF are shown as "none". RULE_STALE and DOOR `side` is a config rule index, named FL/FR/RL/RR for 0..3
    (the default rules) and `#i` beyond.
