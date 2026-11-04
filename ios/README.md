# SleepVue for iOS

iPhone companion app for a UNA Watch running the
[SleepVue](../SleepVue/ARCHITECTURE.md) sleep-tracking app. It downloads
recorded nights over Bluetooth LE, renders hypnogram / heart-rate / movement
charts, writes sleep to Apple Health, keeps the watch clock in sync, can
prune transferred nights off the watch, backs nights up to your iCloud
Drive, and syncs periodically in the background.

No account and no server of ours: watch traffic is BLE-only, and the
backup goes to your own iCloud Drive (or a folder you pick).

## Features

| Feature | Since | Notes |
|---|---|---|
| BLE night sync (FTS) | v0.1.0 | LISTDIR → windowed READ → CRC32 DIGEST verify |
| Hypnogram + HR + movement charts | v0.1.0 | Same panels as `tools/plot_night.py` |
| ANCS-aware discovery | v0.3.0 | Works while iOS holds the watch's system link |
| Apple Health export | v0.4.0 | Write-only, duplicate-proof |
| Watch clock sync (CTS) | v0.5.0 | Automatic on every connect |
| Prune-after-sync (DELETE) | v0.5.0 | Opt-in toggle, off by default |
| Background sync | v0.6.0 | BGAppRefreshTask + persistent debug log |
| Delete a night | v0.7.0 | Swipe → confirm; tombstoned so it never re-syncs; watch copy removed when connected |
| Aligned chart time axes | v0.7.0 | Shared x domain, hourly gridlines across all panels |
| App icon | v0.7.0 | Zz glyph matching the watch app icon (`tools/make_ios_icon.py`) |
| Backup export/import | v0.8.0 | Nights + deletions survive app deletion/reinstall; manual folder picker |
| Automatic iCloud backup | v0.11.0 | Store lives in the app's iCloud Drive container — writing a night *is* the backup, restore needs no taps; visible as `SleepVue` in Files (`docs/adr/0006`) |
| Settings sheet | v0.10.0 | Gear (top right) → Apple Health, watch prune, backup, BLE debug log; home screen is connection + nights only |
| Latest night card | v0.10.0 | Hero total, mini hypnogram, deep/light/HR at the top of the home screen; tap to open |
| Swipe between nights | v0.10.0 | Detail pages chronologically (swipe left = newer); ‹ › toolbar buttons too |
| SLP2 nights + adjustable sleep period | v0.12.0 | Reads SLP1 and SLP2 (watch v0.10.0 records the whole window, `docs/adr/0007`); charts span the session with the time outside the sleep period washed out; "Adjust sleep" drags the period's bounds; totals, HR range and Health cover only the period |
| Recording window setting | v0.12.0 | Settings → Recording window (4–16 h, default 21:00–09:00), pushed to the watch as `settings.json` over FTS WRITE on the next sync |

## Requirements

- iPhone with iOS 17 or later.
- UNA Watch with the SleepVue app installed (tested against v0.7.x,
  FTS protocol v4/v5 auto-negotiated).
- Xcode 15+ to build. **A physical device is required** — the Simulator
  has no Bluetooth.
- A **paid Developer account** is required since v0.11.0: the iCloud
  capability is not available to free "personal teams"
  (`docs/adr/0006`). A free account signs everything else, HealthKit
  included — to build on one, drop the iCloud keys from
  `SleepVueSync.entitlements` and the app falls back to local storage
  plus manual backup, as in v0.8.0–v0.10.1.

## Build & run

1. `open ios/SleepVueSync.xcodeproj`
2. Select the **SleepVueSync** target → *Signing & Capabilities* → pick
   your team. HealthKit is enabled automatically from
   `SleepVueSync.entitlements`.
3. Run on your iPhone.
4. First launch: allow Bluetooth, tap **Connect**, accept the pairing
   sheet (the watch requires a bonded, encrypted link).

## How it works

### Transport — BLE File Transfer Service (FTS)

All file access uses the UNA File Transfer Service (`0xFEBB`), documented
in [`una-sdk/Docs/BLE-File-Transfer-Service.md`](../una-sdk/Docs/BLE-File-Transfer-Service.md):
Adafruit CircuitPython file-transfer base protocol plus UNA's v5
extensions (windowed transfers, CRC32 `DIGEST`, resume). Reads use a
4096-byte window, reassemble strictly by `chunkOffset`, and pace from the
contiguous end — a dropped notification is re-requested, never skipped.
The same code degrades to stop-and-wait against a v4 watch.

Other GATT services used (`una-sdk/Docs/BLE-Services-Overview.md`):
Current Time `0x1805` (clock sync), and Device Information / Battery /
Nordic UART UUIDs for discovery matching.

### Finding the watch — why scanning is the last resort

The watch firmware uses iOS **ANCS** for notifications, and ANCS links
are held by the iOS *system*, not by any app — so the watch shows
"Connected" in Settings even with no app running, and a connected BLE
peripheral **stops advertising**. A plain scan can never see it.

`connect()` therefore tries, in order:

1. the previously-connected watch, by saved identifier
   (`retrievePeripherals(withIdentifiers:)`);
2. peripherals the system is already connected to
   (`retrieveConnectedPeripherals(withServices:)` over the watch's known
   services) — this is the normal path;
3. a plain scan (FTS-filtered, then unfiltered + name match) for a
   factory-fresh watch.

Do **not** "Forget This Device" in Settings — the bond is what makes
all of this work.

### Sync pipeline

0. If the Recording window changed since it was last confirmed on the
   watch (`windowDirty`), `WRITE /Apps/SleepVue/settings.json`
   (`{"v":1,"windowStartMin":1260,"windowEndMin":540}`), then `DIGEST`
   it (v5+) and clear the flag. A failure is logged and retried next
   sync; it never fails the night sync. Watches before v0.10.0 ignore
   the file.
1. `LISTDIR /Apps/SleepVue/` → `slp_YYYYMMDD.bin` files not yet stored
   and not previously deleted by the user (deletions are tombstoned
   locally so a night never re-syncs — see *Delete a night* above).
2. Windowed `READ` of each new file (progress by contiguous bytes).
3. Parse + validate as SLP1 or SLP2 (see below) before trusting anything.
4. `DIGEST` (protocol v5+): compare file size + CRC32 against the local
   computation — integrity proof without read-back.
5. Save to `Documents/SleepNights/` (raw `.bin` kept as the source of truth).
6. If enabled, export to Apple Health.
7. If the prune toggle is on, `DELETE` the archive from the watch.
   `slp_cur.bin`, `slp_last.bin` and `slp_idx.bin` are never touched, so
   the watch's own summary/history screens keep working.

### Night format (SLP1 and SLP2)

Source of truth:
[`SleepVue/Software/Libs/Header/SleepTypes.hpp`](../SleepVue/Software/Libs/Header/SleepTypes.hpp)
and `docs/adr/0007-record-window-adjust-sleep-period.md`. Epoch records
are 4 bytes (`stage:2 | movement:6 | hr:8 | spo2:8 | quality:8`, 30 s
epochs; quality = `hrSamples:6 | hrDropped:1 | unworn:1`, zero in
pre-0.9.0 files). Stage 3 is REM (`.rem`; zero until the watch's REM
pass ships).

- **SLP1** (watch ≤ v0.9.x): 32-byte header (`SLP1` magic, dateKey,
  bed/wake unix epochs, totals, HR stats, flags, HR coverage). The
  session *is* the sleep period, nothing is unworn.
- **SLP2** (watch ≥ v0.10.0): 48-byte header — dateKey (the window's
  start date), sessionStart/End, the detected `sleepStart`/`sleepEnd`
  (0 = no sleep detected), epochCount, period totals incl. `remMin`,
  `wornMin` over the whole session, HR P5/avg/P95 and coverage over the
  period, flags (`0x10` manual, `0x20` 2 h overrun cap, `0x08` ran past
  the window and closed at wake), `headerSize` (records start there) and
  a reserved `trailerOffset`. Quality bit 31 marks **unworn** epochs:
  stage LIGHT, hr/movement 0, and they count toward nothing.

`Night` (in `Model/NightFile.swift`) carries the whole `session`, the
`detectedPeriod`, the user's `adjustment` and the effective `period`
(adjustment ?? detected). Every stat — total, stage minutes, HR range,
coverage — is computed from the **worn epochs of the period** only, each
minute figure `epochs × 30 / 60` rounded down on its own, exactly as
the watch writes its header. A `Night`'s identity (hash) is its dateKey,
so the pager and list survive an adjustment. The parser is verified
against the independent Python reference
[`tools/verify_night.py`](../tools/verify_night.py) — see *Parser
verification* below.

### Sleep period: shading and adjusting

Every chart's x-axis is the whole **session**; the time outside the
sleep period is washed out and unworn stretches show as a faint grey band
on the hypnogram. **Adjust sleep** (night page) enters edit mode: drag
anywhere on the stages chart and the nearer bound follows, snapped to
whole minutes and clamped to the session, with the totals updating live.
**Save** stores it, **Cancel** drops it, **Reset to detected** removes a
saved adjustment. A night with no detected sleep shows *No sleep detected*
and **Set sleep period**, which puts the bounds on the session's middle
8 h. While editing, the pager shows just that page (no swipe paging, no
‹ ›, no back button) so a drag can't turn into a page swipe.

Adjustments live in **`adjustments.json`** beside the nights
(`{"20260915":{"start":<unix>,"end":<unix>}}`), never in the watch's
file, so they travel with the iCloud container and manual backups,
survive a resync, reinstall or restore, and are removed with the night
(delete or tombstone reconcile). The watch never learns them: its own
screens and FIT export keep the detected period.

The HR range shown everywhere (`52–88`) is the **P5–P95** of the valid
period epoch HRs, not the extremes (ADR-0005, `docs/adr/0005-trimmed-hr-range.md`);
the app recomputes it and the coverage % from the epochs rather than
trusting the header, so nights from older watch builds read the same way.
The HR chart breaks its line at ≥ 2 consecutive gap epochs (1 min) instead
of bridging dropouts. Its y-axis is fixed at 45–95 bpm (v0.11.3) with a
gridline every 10 bpm, so nights compare at a glance. Epochs outside the
band are clipped, and each clipped stretch is marked by a thin horizontal
rule along the edge it hit — brief clips are widened to ~2 min so the
marker is visible, so the rule means "the curve left the band here", not
"for exactly this long". Nights whose P5–P95 itself exceeds the band
(seen once in 13 recorded nights) read as pinned to the top; the header's
numeric range is the fallback there. The movement chart is likewise fixed at 0–8 events per
epoch (v0.11.2; the format allows 63, but real nights peak at 7).

### Apple Health export

Write-only (`HKCategoryType.sleepAnalysis`): one `.inBed` sample over
the **sleep period** plus one sample per maximal stage run inside it —
AWAKE → `.awake`, LIGHT → `.asleepCore`, DEEP → `.asleepDeep`, REM →
`.asleepREM` — attributed to device "UNA Watch". The rest of the session
and unworn stretches are never written; a night with no period writes
nothing. Every sample carries `HKMetadataKeySyncIdentifier`
(`sleepvue.<dateKey>.inbed` / `.run.N`) and a sync version (the export
time), so re-exports never duplicate.

**Adjusting a night rewrites it in Health**: `HealthKitExporter.delete`
removes that night's samples — only this app's (source predicate) with
one of its sync identifiers — and the period is exported again. Deleting
your own samples needs only share (write) authorization; the app still
never asks to read Health. Results appear under Health → Browse → Sleep
with SleepVue as the source.

### Backup and restore

Automatic, via the app's own iCloud Drive container: the night store
*is* the backup folder, so a synced night is backed up the instant it
lands and a fresh install downloads its history with no user action
(`docs/adr/0006`). Settings › Backup shows whether it's active. Signed
out of iCloud, nights stay in `Documents/SleepNights/` and the store
migrates into the container as soon as you sign in.

The container is user-visible as **SleepVue** in Files ▸ iCloud Drive,
holding the raw `slp_YYYYMMDD.bin` files plus `tombstones.json` and
`adjustments.json`. It is a
**mirror, not an archive** — deleting a night there deletes the night,
same as deleting it in the app.

**Export backup…** / **Import backup…** (Settings › Backup) remain for
the cases iCloud doesn't cover: a copy outside Apple's infrastructure, a
backup while signed out of iCloud, or moving history between builds with
different bundle identifiers. Export writes a `SleepVue Backup/` folder
into any folder you pick — iCloud Drive, Dropbox, a Mac over AirDrop.

- **Deletions are part of the backup**: import unions the backup's
  tombstones first and never imports a tombstoned night, so restoring
  can't resurrect anything you deleted. A tombstoned night that re-syncs
  from the watch is removed again as soon as the tombstone lands.
- **Adjustments are part of the backup**: a backup's adjustment only
  fills a night with no local one, and is dropped if the night is
  tombstoned.
- **Nights are validated on import** (same SLP1/SLP2 parser as the BLE
  pipeline) and existing nights are never overwritten.
- The backup folder is plain files on purpose: verify it in Files, or
  pull a `.bin` onto your Mac for `tools/plot_night.py`.
- Settings and the debug log are never backed up; Health data lives in
  Apple Health (which survives reinstall on its own).
- Tombstones travel as `tombstones.json` inside the store folder, not in
  iCloud KVS — one mechanism, and the folder is a complete backup unit
  whether it moves through iCloud or through an export. `NightStore`'s
  metadata query watches that file (and `adjustments.json`) as well as
  the night files, so a deletion or adjustment arriving from iCloud
  reconciles immediately.

### Watch clock sync (CTS)

On every connect, the app writes local wall-clock time (SIG Current
Time `0x2A2B`, incl. day-of-week and adjust-reason) and timezone/DST
(`0x2A0F`). Automatic and best-effort: failures are logged, never block
syncing.

### Background sync

A `BGAppRefreshTask` (`com.claero.sleepvue.refresh`) is registered at
launch and re-chained after every run and on backgrounding; requested
every 3 h, actual timing at iOS's discretion. On fire it runs the normal
sync headless (discovery path 2 above means no advertisement is needed),
inside the ~30 s window; on expiration it disconnects and bails.

Caveats: iOS stops scheduling refresh if you **force-quit** the app
(until you open it again), and actual cadence depends on usage patterns.

## Project layout

```
ios/
├── SleepVueSync.xcodeproj/        project + shared scheme
├── SleepVueSync/
│   ├── SleepVueSyncApp.swift      @main; BG task registration, scenePhase scheduling
│   ├── AppState.swift             sync pipeline, toggles, Health export coordination
│   ├── BackgroundSync.swift       BGAppRefreshTask register/schedule
│   ├── Info.plist                 explicit plist (BG modes, task id, usage strings)
│   ├── SleepVueSync.entitlements  HealthKit capability
│   ├── Assets.xcassets/           AppIcon — generated by ../tools/make_ios_icon.py
│   ├── FTS/
│   │   ├── FTSProtocol.swift      wire protocol codecs, CRC32, LE helpers (Foundation-only)
│   │   └── FTSClient.swift        CoreBluetooth: discovery, handshake, windowed READ,
│   │                              LISTDIR/DIGEST/DELETE/WRITE ops, CTS clock write, debug log
│   ├── Model/
│   │   ├── NightFile.swift        SLP1/SLP2 parser, period stats, stage runs (Foundation-only)
│   │   └── RecordingWindow.swift  recording window + settings.json encoding (Foundation-only)
│   ├── Storage/
│   │   ├── NightStore.swift       night persistence — iCloud Drive container when
│   │   │                          signed in, Documents/SleepNights/ fallback
│   │   ├── TombstoneStore.swift   deleted-night tombstones (tombstones.json)
│   │   ├── AdjustmentStore.swift  sleep-period corrections (adjustments.json)
│   │   ├── BackupTransfer.swift   manual backup export/import (Foundation-only)
│   │   └── DebugLog.swift         persistent rolling log (Documents/ble-debug.log)
│   ├── Health/HealthKitExporter.swift
│   └── UI/                        ContentView (home), SettingsView (sheet), LatestNightCard,
│                                  NightPagerView (swipe ‹ ›) → NightDetailView, HypnogramView
└── ParserCheck/                   swiftc CLI harness (see below)
```

## Debugging

**In-app BLE log** — the *BLE debug log* section on the main screen shows
timestamped events and persists to `Documents/ble-debug.log` (rolling
128 KB, reloaded at launch), so background syncs leave a trail. Clear
button included.

**Force a background refresh** from the Xcode debugger console:

```
e -l objc -- (void)[[BGTaskScheduler shared] _simulateLaunchForTaskWithIdentifier:@"com.claero.sleepvue.refresh"]
```

**Parser verification (ParserCheck)** — the night parser, the
recording-window encoding and the FTS packet codecs are Foundation-only,
so they compile on macOS. Every run first executes self-tests (FTS
READ/DIGEST/WRITE codec round-trips, `settings.json` bytes and 4–16 h
validation, and a synthesized SLP2 night with a window, a period, unworn
epochs and REM, checked against a writer that follows the contract, plus
adjustment clamping and reset). They use `precondition`, so `-O` keeps
them. Then it reports each file, line-for-line comparable with
`tools/verify_night.py`:

```bash
swiftc -O -o ios/ParserCheck/parsercheck ios/ParserCheck/main.swift \
    ios/SleepVueSync/Model/NightFile.swift ios/SleepVueSync/Model/RecordingWindow.swift \
    ios/SleepVueSync/FTS/FTSProtocol.swift
./ios/ParserCheck/parsercheck --fixture /tmp/slp2.bin
./ios/ParserCheck/parsercheck nights/slp_*.bin /tmp/slp2.bin > /tmp/swift.txt
python3 tools/verify_night.py nights/slp_*.bin /tmp/slp2.bin > /tmp/py.txt
diff /tmp/swift.txt /tmp/py.txt   # must be empty; every SLP2 line says header==derived: OK
```

SLP1 output is unchanged from earlier versions of the harness, and
`crc32` must match `zlib.crc32`.

**Typecheck without Xcode GUI** (full `xcodebuild` is flaky from CLI on
this machine — CoreSimulator version mismatch):

```bash
SIM_SDK=/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneSimulator.platform/Developer/SDKs/iPhoneSimulator.sdk
swiftc -sdk "$SIM_SDK" -target arm64-apple-ios17.0-simulator -typecheck ios/SleepVueSync/**/*.swift
```

## Troubleshooting

| Symptom | Likely cause / fix |
|---|---|
| Connect spins, no watch found | Another phone/app holds the link; keep this build ≥ v0.3.0 (ANCS-aware discovery). Check the debug log for `system-connected peripheral`. |
| "Pairing" stalls | Bond broken — toggle Bluetooth, retry; last resort: Settings → Bluetooth → forget, re-pair (loses ANCS until re-paired). |
| CRC mismatch after transfer | Interference/range — move closer, sync again. Data was not saved. |
| Nights not in Apple Health | Toggle is on but permission denied → Settings → Health → Data Access & Devices → SleepVue. Status shows under the toggle. |
| Background sync never fires | Expected: iOS controls cadence. Force-quit disables it entirely. Verify with the `_simulateLaunchForTaskWithIdentifier` command and the persisted log. |
| Import says "doesn't look like a SleepVue backup" | You picked a folder with no `slp_*.bin`/`tombstones.json` — choose the `SleepVue Backup` folder itself, not its parent. |
| Signing error mentioning iCloud or a container | Needs the paid Developer account (free teams can't use the iCloud capability). In Signing & Capabilities, accept Xcode's fix-it so it registers `iCloud.com.claero.sleepvue`. HealthKit, despite older notes here, signs fine on a free team. |
| `SleepVue` folder missing from Files | `NSUbiquitousContainers` changes only apply when `CFBundleVersion` increases — bump `CURRENT_PROJECT_VERSION`, delete the app, reinstall. |
| Nights missing after a bundle-ID change | New bundle ID = new container. Export a backup from the old build first, then import. |

## Privacy

No accounts with us, no analytics, no third-party servers. Watch traffic is
Bluetooth LE only. Sleep data lives in your own iCloud Drive (in the app's
`SleepVue` container, or in `Documents/SleepNights/` when you're signed
out); manual exports go only to a folder you explicitly pick; and, if you
opt in, to Apple Health (write-only access — the app never reads Health
data). Nights and deletions do leave the phone through *your* iCloud
account — that is the one network path, and it is the whole point of the
backup.

## Versioning

`MARKETING_VERSION` in `project.pbxproj` (**both** target
configurations), semver, bumped on every behavioral change. Git commits
only on request, per the repo's `AGENTS.md`.
