# Running Boards (iOS)

SwiftUI app for the open firmware of the WT1075N running-board controller. It speaks protocol v2
(`fw/PROTOCOL_V2.md`) over Bluetooth LE, over TCP to the host simulator, or to an in-app demo controller.
iOS 17+, Swift 6 with strict concurrency, no third-party dependencies (CryptoKit, CoreBluetooth, AVFoundation,
Network, Compression).

```
ios/
  project.yml                 xcodegen spec (generates RunningBoards.xcodeproj, committed)
  RunningBoards.xcodeproj
  RunningBoards/              the app
    App/                      entry point, launch arguments
    Transport/                BLE (FFE0/FFE1, paced writes), TCP (host simulator)
    Model/                    AppModel, DeviceSession (UI state), DeviceStore (Keychain + paired devices)
    Views/                    Home, Settings, Event log, CAN tools, Firmware, Diagnostics, pairing, QR scanner
  WTProtocol/                 local Swift package
    Sources/WTProtocol/       pure codec: CRCs, COBS, frames, HMAC session, messages, config blob, DFU, bundles
    Sources/WTClient/         DeviceClient (requests, retries, resync, resets), OTAUpdater, DemoDevice
    Tests/                    Swift Testing suites for both
  SPEC_NOTES.md               how the client resolves the spec's open choices
```

## Build and run

Requirements: Xcode 16 or later (built here with Xcode 27.3), an iOS 17+ simulator or device.

```sh
open ios/RunningBoards.xcodeproj            # then Run (⌘R)
# or from the command line:
cd ios
xcodebuild -project RunningBoards.xcodeproj -scheme RunningBoards \
  -destination 'platform=iOS Simulator,name=iPhone 16' build
```

If you change `project.yml` (or add files and want a clean project), regenerate with `brew install xcodegen`
and `cd ios && xcodegen`. The bundle id `com.bassrock.runningboards` is the maintainer's; change it and pass `DEVELOPMENT_TEAM=<your team>` (or set your team under
Signing & Capabilities) to run on a phone. Bluetooth only works on a real device; the iOS Simulator has none.

### Without hardware

- **Demo controller** (in-app): on the device list tap *Add demo device*, or launch with `-demo YES`
  (Xcode: Product › Scheme › Edit Scheme › Arguments). Add `-startTab 0…4` to open a given tab. The demo
  implements the full device side (sessions, config, log, census, snapshot, DFU with A/B slots), and a door
  opens every 20 s so the boards move in auto mode.
- **Host simulator over TCP**: start the firmware simulator (`fw/sim`, port 7590) or the Python stand-in
  `cd tools/wtctl && python -m wtctl.fakedev --key <hex32>`, then in the app tap
  *Connect to host simulator (TCP)*, keep `127.0.0.1:7590`, and enter the same key. From the iOS Simulator,
  127.0.0.1 is the Mac.

## Pairing a controller

1. Wake the truck (the controller only advertises while awake). Its BLE name is its serial, e.g.
   `WTTB01234567890`.
2. Device list › *Pair a device*. Pick the controller from the nearby list (service FFE0 / names `WTTB…`).
3. Enter the 16-byte device key printed by `tools/provision.py`: type the 32 hex characters, or tap
   *Scan QR code* and scan the provisioning QR (`wt1:<serial>:<key>`).
4. *Save*. The key is stored in the iOS Keychain under the serial (this device only, after first unlock).

Alternatively *Import devices.json* reads the shared key store (`~/.config/wtctl/devices.json`, spec
section 10) via Files.

## Using it

- **Home**: left/right board tiles with state, last stop reason and current; deploy/retract/stop per side or
  both; the four doors; CAN alive, supply, temperature, speed; fault/unconfirmed-image/inhibit banners; mode
  (auto/manual/observe/disabled).
- **Settings**: motor timings, CAN bit rate and silence rules, sleep option, door rules (id/byte/mask/open/
  closed/side, checksum, counter, debounce, timeout) and the speed rule. Values are validated before commit;
  saving stages the 256-byte blob (2 × CFG_SET) and commits it (CFG_COMMIT 0) with the CRC computed here.
- **Log**: the event log, newest first, live events appended; share as CSV.
- **CAN**: census of all ids; tap ids to watch them live (changed bytes highlighted); snapshot arm/read/share.
- **More › Firmware**: FW_INFO for both slots, import a release `.zip` (or a slot `.bin`) from Files or the
  share sheet, install with progress. An interrupted update resumes (pages already on the device are
  skipped). After BOOT the app checks the new image and CONFIRMs it; a rollback is reported instead.
- **More › Diagnostics**: bus health (rate, errors, per-rule age and checksum/counter failures), motor
  counters, status flags, link statistics.

## Tests

```sh
cd ios/WTProtocol && swift test          # macOS, ~2 s
# or on the iOS Simulator through the app scheme:
cd ios && xcodebuild -project RunningBoards.xcodeproj -scheme RunningBoards \
  -destination 'platform=iOS Simulator,name=iPhone 16' test
```

Covered: CRC-16 check 0x29B1, CRC-32 check 0xCBF43926, RFC 4231 HMAC vectors, COBS edge cases (254/255-byte
runs, zeros), frame reassembly from arbitrary splits and garbage, session key derivation, the 16-frame counter
window, replay/reflection/tamper rejection, every request/response/notification round trip and byte layout,
`struct status` offsets, the config blob (defaults byte-for-byte, CRC, round trip, validation), DFU pages,
fragments, PAGE_CRCS splitting, resume and the image HMAC, release bundles (stored and deflated ZIP,
manifest checks), pairing codes and `devices.json`. The client tests run `DeviceClient` and `OTAUpdater`
against `DemoDevice`: wrong key, lockout, lost responses answered from the response cache, resync, session
loss, config staging, census paging, full OTA to slot B and back to A, resume after a power cut, lost
fragments, bad page CRC, CONFIRM busy, already-installed image, wrong image tag.

The Swift client has also been run against the Python reference fake device (`wtctl.fakedev` over TCP):
status, config write/read-back, mode, move, log, census, bus health and a full OTA with CONFIRM.

## BLE notes

The module is a transparent UART bridge: service FFE0, characteristic FFE1 (write without response +
notify), ATT MTU 23. The transport writes at most 20 bytes per write, at least 30 ms apart (faster pacing
was measured to lose data), so a 146-byte frame takes about 0.25 s and a full 50 KB update a few minutes.
One request is outstanding at a time; the client sends a keepalive every 15 s so the device's 60 s idle
timeout never drops an open session.
