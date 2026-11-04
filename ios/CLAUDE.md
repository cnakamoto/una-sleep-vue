# Agent notes — ios/ (SleepVue iOS companion)

Read `../AGENTS.md` first (repo-wide rules). Full human documentation:
`./README.md`.

## Verify changes without the Xcode GUI

- **Typecheck (fast gate):**
  ```bash
  SIM_SDK=/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneSimulator.platform/Developer/SDKs/iPhoneSimulator.sdk
  swiftc -sdk "$SIM_SDK" -target arm64-apple-ios17.0-simulator -typecheck ios/SleepVueSync/**/*.swift
  ```
- **Full compile (run before handing to Xcode — `-typecheck` misses
  definite-initialization errors, e.g. self captured in init before all
  stored properties are set):**
  ```bash
  swiftc -sdk "$SIM_SDK" -target arm64-apple-ios17.0-simulator \
    -emit-module -emit-library -module-name SleepVueSync \
    -o /tmp/libSleepVueSync.dylib ios/SleepVueSync/**/*.swift
  ```
  (Ignore the `sysroot`/`search path` linker warnings — CLI environment
  noise, not code issues.)
- **Parser gate:** rebuild and run ParserCheck (see README §Debugging) —
  its self-tests (SLP2 fixture, WRITE codecs, settings.json) must pass,
  and its per-file output must `diff` clean against
  `tools/verify_night.py` on `nights/*.bin` plus the `--fixture` SLP2
  night. `nights/` is gitignored — in a worktree, read it from the main
  checkout.
- **After editing `project.pbxproj`:** `plutil -lint` it.
- Full `xcodebuild` from CLI is flaky here (CoreSimulator 1051.54 vs
  Xcode 26.6's 1051.55 — destination resolution fails). Use
  `DEVELOPER_DIR=/Applications/Xcode.app/Contents/Developer` and treat
  the typecheck as the gate; the user builds/runs from Xcode.app.

## Invariants — do not break these

- `FTS/FTSProtocol.swift`, `Model/NightFile.swift` and
  `Model/RecordingWindow.swift` must stay **Foundation-only** (no
  CoreBluetooth/SwiftUI imports) — ParserCheck compiles them on macOS.
- Night files (ADR-0007): read both SLP1 and SLP2; records start at the
  header's `headerSize`. Every stat covers only the effective sleep
  period's **worn** epochs (unworn = quality bit 31) — never the whole
  session. Charts span `night.session` and shade outside `period`.
  `Night` hashes by dateKey (navigation identity) but compares the
  adjustment too (views refresh). The shared contracts — SLP2 header,
  `settings.json`, `adjustments.json` — are fixed by the plan the watch
  firmware codes against; don't change them unilaterally.
- Sleep-period adjustments live in `adjustments.json` in the store
  directory (`AdjustmentStore`), never in the watch's file. Keep them in
  the metadata-query predicate, migration, backup export/import (local
  wins, tombstoned dropped) and `NightStore.delete`.
- The Recording window is pushed as `/Apps/SleepVue/settings.json` (FTS
  WRITE + DIGEST) at the start of `AppState.sync` while `windowDirty`;
  the push must never fail the night sync.
- Never DELETE `slp_cur.bin`, `slp_last.bin`, or `slp_idx.bin` on the
  watch; only archived `slp_YYYYMMDD.bin` files, and only after verified
  transfer (+ Health export when enabled).
- User-deleted nights are tombstoned and must never re-sync;
  `AppState.delete` only ever removes the archive file on the watch
  (best-effort, when connected). Since v0.8.0 tombstones live in
  `tombstones.json` inside the store directory (`TombstoneStore`) so they
  travel with backups — never reintroduce a UserDefaults-only store, and
  keep the tombstones-win reconcile (`AppState.reconcileTombstones`)
  wired to backup import and NightStore container arrivals.
- Backup is the iCloud Drive container: the night store root *is* the
  backup (docs/adr/0006, live since v0.11.0 on the paid team). The
  `Documents/SleepNights/` fallback must keep working —
  `url(forUbiquityContainerIdentifier:)` returning nil (signed out of
  iCloud) is a supported state, not an error, and `activateIfAvailable`
  migrates local nights in when iCloud appears. Manual export/import
  (`BackupTransfer` + document picker) stays as the off-Apple and
  signed-out path; do not delete it. Changing the container identifier
  orphans every backed-up night, and `NSUbiquitousContainers` edits need
  a `CURRENT_PROJECT_VERSION` bump to take effect.
- Tombstones live in `tombstones.json` in the store directory, never in
  iCloud KVS (that observer is deleted). `NightStore`'s metadata query
  predicate must keep matching `tombstones.json` alongside `slp_*.bin` —
  it is the only path by which a deletion arriving from iCloud triggers
  `reconcileTombstones`.
- iCloud must never gate the BLE pipeline: `storedDateKeys()` only sees
  downloaded files (a BLE re-fetch racing a restore is harmless —
  byte-identical content). Import unions tombstones before copying
  nights and never imports a tombstoned night.
- All night-detail charts must use `sleepChartXAxis(_:)` with the same
  domain — that shared plot geometry is what keeps the panels aligned.
- Watch discovery order: saved identifier →
  `retrieveConnectedPeripherals` → scan. The watch never advertises while
  iOS holds its ANCS link; a scan-only implementation is a regression.
- HealthKit export must stay idempotent: every sample needs
  `HKMetadataKeySyncIdentifier` (`sleepvue.<dateKey>.<run>`) + sync
  version. Export covers the sleep period only. `HealthKitExporter.delete`
  must only ever match this app's own samples (source predicate + our
  sync identifiers); an adjust is delete-then-export. Write-only — do not
  add read permissions without asking.
- Bump `MARKETING_VERSION` in **both** target build configurations on
  every behavioral change.

## Wire-format references

- FTS protocol: `../una-sdk/Docs/BLE-File-Transfer-Service.md`
- GATT service map: `../una-sdk/Docs/BLE-Services-Overview.md`
- SLP1/SLP2 night layout: `../SleepVue/Software/Libs/Header/SleepTypes.hpp`
  and `../docs/adr/0007-record-window-adjust-sleep-period.md`

## pbxproj conventions

Hand-written project; object IDs are `AA…` hex. Add new source files as
file ref (`…01xx`) + build file (`…02xx`) + group child + Sources phase
entry. Info.plist is explicit (not generated) — background modes and
`BGTaskSchedulerPermittedIdentifiers` live there.
