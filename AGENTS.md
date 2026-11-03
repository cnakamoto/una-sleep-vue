# Agent notes — SleepVue (UNA Watch sleep app)

Project: UNA Watch sleep tracker. App folder `SleepVue/` (service in
`Software/Libs/`, GUI in `Software/Apps/TouchGFX-GUI/gui/`), SDK cloned
to `una-sdk/` (gitignored), build via `source env.sh` + cmake/make in
`SleepVue/build/` (see README.md). `SleepVue/ARCHITECTURE.md` is the
design doc — keep it current when behavior changes.

iPhone companion app: `ios/` (SwiftUI; BLE FTS sync per
`una-sdk/Docs/BLE-File-Transfer-Service.md`, CTS clock write on connect,
opt-in DELETE-after-sync prune, write-only HealthKit export, BGAppRefresh
background sync, automatic iCloud Drive backup since v0.11.0 — the night
store root is the container, visible as `SleepVue` in Files, see
`docs/adr/0006-icloud-backup-reactivated.md`; manual export/import of
nights + tombstones via folder picker kept for the signed-out and
off-Apple cases). Needs the paid Developer team (iCloud capability).
Full app docs: `ios/README.md`; agent notes: `ios/CLAUDE.md`. Debug:
persisted BLE log at Documents/ble-debug.log on the phone (also shown
in-app); trigger a test refresh from the debugger with
`_simulateLaunchForTaskWithIdentifier:@"com.claero.sleepvue.refresh"`.
Key facts: watch discovery must go through
`retrieveConnectedPeripherals` (iOS holds an ANCS link, so the watch
never advertises); SLP1 parser changes must keep passing
`ios/ParserCheck` (swiftc harness, verified byte-exact against
`tools/plot_night.py` on `nights/*.bin`). No full Xcode in CLI —
typecheck with swiftc against the iPhoneSimulator SDK; user builds/runs
from Xcode.app.

## On every watch access (whenever `/Volumes/UNA WATCH` is mounted)

Do this routine without being asked:

1. **Pull new night files**: compare
   `/Volumes/UNA WATCH/Apps/SleepVue/slp_*.bin` against local `nights/`
   (gitignored). Copy any new/changed ones into `nights/`.
2. **Always generate the PNG chart for new data**:
   `.tools-venv/bin/python tools/plot_night.py nights/slp_YYYYMMDD.bin nights/YYYY-MM-DD.png`
   then view the PNG and report the night (totals, deep %, anomalies,
   flags) to the user. If the user says they stopped late, re-render
   with `--end=HH:MM` at the wake transition.
3. **Pull new FIT exports** (`Apps/SleepVue/Activity/YYYYMM/*.fit`) to
   `nights/` as well; validate structure with `fitparse` if asked or if
   phone-sync behavior is being investigated.
4. **Installing builds**: copy the new `.uapp` into
   `Apps/SleepVue/` (remove the old version first), remove any `._*`
   AppleDouble files, verify with `md5`, `sync`, then eject
   (`diskutil eject`, force-unmount only after a sync if loginwindow
   dissents). Remind the user to power cycle.

## Conventions

- Thresholds/params: `SleepVue/Software/Libs/Header/SleepTypes.hpp`
  (comment each change with the data that motivated it).
- Validate algorithm changes by replaying real epochs offline
  (`nights/*.bin`) before shipping — established pattern for the DEEP
  fix and both auto-detect rules.
- Service changes must keep the host tests passing
  (`SleepVue/Tests/Host`, GoogleTest against the SDK's kernel doubles;
  see its README). They run the firmware code itself, including the
  replay gate against recorded nights; add a test with each rule change.
- Bump `BUILD_VERSION` in `SleepVue/Software/Apps/HelloWorld-CMake/CMakeLists.txt`
  on every behavioral change; keep it semver-clean.
- Git: commit only when the user asks. Message style: short imperative
  summary + a body with the data/evidence behind the change.
