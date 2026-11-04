//
//  AppState.swift
//  SleepVueSync
//
//  Owns the FTS client and the local store; drives the sync flow:
//  LISTDIR /Apps/SleepVue/ → download each night we don't have yet →
//  parse → DIGEST-verify (protocol v5) → persist → refresh the list.
//  Before listing, a changed Recording window is pushed to the watch as
//  /Apps/SleepVue/settings.json (WRITE + DIGEST).
//
//  Sleep-period adjustments (ADR-0007) live in adjustments.json beside the
//  nights and are merged into each Night on load; adjusting a night
//  rewrites its Apple Health samples.
//

import Combine
import Foundation

@MainActor
final class AppState: ObservableObject {

    let client = FTSClient()

    @Published private(set) var nights: [Night] = []
    @Published private(set) var syncing = false
    @Published private(set) var progress: Double = 0
    @Published private(set) var progressLabel = ""
    @Published var errorMessage: String?

    // Apple Health export (write-only). Enabling prompts for permission and
    // back-exports all synced nights; syncs export new nights automatically.
    @Published private(set) var healthExportEnabled: Bool
    @Published private(set) var healthNote = ""

    // Prune: DELETE archived nights from the watch once they're verified on
    // the phone. Off by default — destructive. On-watch summaries/history
    // are unaffected (the GUI reads slp_last/slp_idx, never the archives).
    @Published private(set) var pruneAfterSync: Bool

    // Backup: automatic via the app's iCloud Drive container — writing a
    // night IS the backup (docs/adr/0006). backupAvailable is true once the
    // store root is that container; false means signed out of iCloud, where
    // nights stay in Documents/ and manual export is the only backup.
    @Published private(set) var backupAvailable = false
    @Published private(set) var backupNote = ""

    // Recording window (ADR-0007): what the watch records every night.
    // windowDirty = changed on the phone, not yet confirmed on the watch;
    // the next sync (foreground or background) pushes settings.json.
    @Published private(set) var recordingWindow: RecordingWindow
    @Published private(set) var windowDirty: Bool
    @Published private(set) var windowNote = ""

    /// SleepVue stores its nights in its app-private dir, visible over FTS here.
    static let watchDir = "/Apps/SleepVue"

    private let store = NightStore()
    private let tombstoneStore: TombstoneStore
    private let adjustmentStore: AdjustmentStore
    private let health = HealthKitExporter()
    private var cancellables: Set<AnyCancellable> = []
    private var healthRewrite: Task<Void, Never>?

    private static let healthEnabledKey = "sleepvue.healthExportEnabled"
    private static let healthExportedKey = "sleepvue.healthExportedDateKeys"
    private static let pruneEnabledKey = "sleepvue.pruneAfterSync"
    private static let windowStartKey = "sleepvue.windowStartMin"
    private static let windowEndKey = "sleepvue.windowEndMin"
    private static let windowDirtyKey = "sleepvue.windowDirty"
    /// Legacy UserDefaults tombstone list (≤ v0.7.1) — migration source only.
    private static let deletedKey = "sleepvue.deletedDateKeys"

    /// dateKeys the user deleted — never sync these again, even if the file
    /// is still on the watch (e.g. watch was offline at delete time). Stored
    /// in tombstones.json inside the store directory, so deletions ride
    /// along with the backup and survive an app reinstall.
    private var deletedDateKeys: Set<String> {
        tombstoneStore.all()
    }

    /// dateKeys (as strings) already pushed to HealthKit. Local marker only —
    /// the sync identifiers make Health-side duplicates impossible anyway.
    private var exportedDateKeys: Set<String> {
        get { Set(UserDefaults.standard.stringArray(forKey: Self.healthExportedKey) ?? []) }
        set { UserDefaults.standard.set(Array(newValue), forKey: Self.healthExportedKey) }
    }

    init() {
        healthExportEnabled = UserDefaults.standard.bool(forKey: Self.healthEnabledKey)
        pruneAfterSync = UserDefaults.standard.bool(forKey: Self.pruneEnabledKey)
        recordingWindow = Self.loadWindow()
        // Never pushed yet → dirty, so the first v0.12.0 sync writes the
        // file (harmless to watches before v0.10.0, which ignore it).
        windowDirty = UserDefaults.standard.object(forKey: Self.windowDirtyKey) as? Bool ?? true

        // After this assignment every stored property is initialized and
        // self is fully usable (closures below capture it).
        tombstoneStore = TombstoneStore(directory: { [store] in store.directory })
        adjustmentStore = AdjustmentStore(directory: { [store] in store.directory })
        tombstoneStore.migrate(fromUserDefaultsKey: Self.deletedKey)

        // Surface FTSClient's @Published changes through AppState so views
        // only need to observe one object.
        client.objectWillChange
            .sink { [weak self] in self?.objectWillChange.send() }
            .store(in: &cancellables)

        // iCloud arrivals: nights or tombstones restored onto a fresh
        // install, a delete made on another device, or a file removed from
        // Files ▸ iCloud Drive — reload, then let tombstones win. This is
        // the only path for tombstone arrivals now (v0.8.0 retired the
        // iCloud KVS store in favour of tombstones.json).
        store.onRemoteChange = { [weak self] in
            Task { @MainActor in
                self?.reloadLocal()
                self?.reconcileTombstones()
            }
        }
        reloadLocal()

        // Move the store into iCloud (migrating any existing nights) before
        // the first sync, so downloads land directly in the backup.
        Task {
            await store.activateICloudIfAvailable()
            backupAvailable = store.usingICloud
            reconcileTombstones()
            reloadLocal()
        }
    }

    /// Re-check iCloud on returning to the foreground — picks up an account
    /// sign-in that happened while the app was running.
    func refreshBackup() async {
        await store.activateICloudIfAvailable()
        backupAvailable = store.usingICloud
    }

    /// Tombstones always win, eventually: a night that was re-fetched over
    /// BLE before its tombstone arrived from iCloud (or deleted on another
    /// device) is removed locally as soon as the tombstone shows up.
    private func reconcileTombstones() {
        let tombstoned = deletedDateKeys
        let stale = nights.filter { tombstoned.contains(String($0.header.dateKey)) }
        guard !stale.isEmpty else { return }
        for night in stale { try? store.delete(night) }
        reloadLocal()
    }

    /// Export nights + tombstones into a "SleepVue Backup" folder inside a
    /// user-picked folder. Redundant with the iCloud container for most
    /// purposes, but it is the only backup when signed out of iCloud, and
    /// the only one that leaves Apple's infrastructure.
    func exportBackup(to folder: URL) {
        guard folder.startAccessingSecurityScopedResource() else {
            backupNote = "Couldn't access that folder"
            return
        }
        defer { folder.stopAccessingSecurityScopedResource() }
        do {
            let written = try BackupTransfer.writeBackup(of: store.directory, into: folder)
            backupNote = "Exported \(written) file(s) to \(BackupTransfer.backupFolderName)"
            DebugLog.write("backup exported: \(written) file(s)")
        } catch {
            backupNote = "Export failed: \(error.localizedDescription)"
        }
    }

    /// Restore from a user-picked backup folder: union its tombstones
    /// first (deletions in the backup are honored, never resurrected),
    /// then save the nights we don't have. Anything already tombstoned
    /// gets removed by the reconcile.
    func importBackup(from folder: URL) {
        guard folder.startAccessingSecurityScopedResource() else {
            backupNote = "Couldn't access that folder"
            return
        }
        defer { folder.stopAccessingSecurityScopedResource() }
        do {
            let result = try BackupTransfer.readBackup(
                at: folder,
                existing: store.storedDateKeys(),
                tombstoned: deletedDateKeys
            )
            tombstoneStore.union(result.tombstones)
            for (fileName, data) in result.nights {
                try store.save(data, fileName: fileName)
            }
            // A backup's correction only fills nights with no local one.
            adjustmentStore.mergeMissing(result.adjustments)
            backupNote = "Imported \(result.nights.count) night(s)"
                + (result.tombstones.isEmpty ? "" : " · \(result.tombstones.count) deletion(s)")
            DebugLog.write("backup imported: \(result.nights.count) night(s)")
            reloadLocal()
            reconcileTombstones()
        } catch {
            backupNote = error.localizedDescription
        }
    }

    func reloadLocal() {
        let adjustments = adjustmentStore.all()
        nights = store.loadAll().map { night in
            guard let period = adjustments[String(night.header.dateKey)]?.period else { return night }
            return night.with(adjustment: period)
        }
    }

    /// Set (or, with nil, reset to detected) a night's sleep period. The
    /// period is clamped to the session and stored in adjustments.json;
    /// when Health export is on, that night's samples are deleted and
    /// rewritten for the new period (bypassing the exported-once gate).
    func adjust(_ dateKey: UInt32, period: ClosedRange<Date>?) {
        let key = String(dateKey)
        guard let night = nights.first(where: { $0.header.dateKey == dateKey }) else { return }
        if let period, let clamped = Night.clamp(period, to: night.session) {
            adjustmentStore.set(key, SleepAdjustment(clamped))
            DebugLog.write("adjusted \(key): \(timeText(clamped.lowerBound))–\(timeText(clamped.upperBound))")
        } else {
            adjustmentStore.remove(key)
            DebugLog.write("adjustment reset \(key)")
        }
        reloadLocal()
        // Serialised: a quick second adjust must not interleave its
        // delete/export with the first one's.
        let previous = healthRewrite
        healthRewrite = Task { [weak self] in
            await previous?.value
            await self?.rewriteHealth(dateKey)
        }
    }

    /// Delete-and-rewrite one night in Apple Health after an adjustment.
    private func rewriteHealth(_ dateKey: UInt32) async {
        let key = String(dateKey)
        guard healthExportEnabled,
              let updated = nights.first(where: { $0.header.dateKey == dateKey }) else { return }
        guard health.canWrite() else {
            healthNote = HealthExportError.notAuthorized.localizedDescription
            return
        }
        do {
            let removed = try await health.delete(updated)
            try await health.export(updated)
            var done = exportedDateKeys
            done.insert(key)
            exportedDateKeys = done
            healthNote = "Apple Health updated for \(updated.displayDate)"
            DebugLog.write("health rewrite \(key): removed \(removed), exported period")
        } catch {
            healthNote = "Health update failed for \(updated.displayDate): \(error.localizedDescription)"
            DebugLog.write("health rewrite \(key) failed: \(error.localizedDescription)")
        }
    }

    // MARK: - Recording window

    private static func loadWindow() -> RecordingWindow {
        let d = UserDefaults.standard
        guard let start = d.object(forKey: windowStartKey) as? Int,
              let end = d.object(forKey: windowEndKey) as? Int else { return .default }
        let window = RecordingWindow(startMin: start, endMin: end)
        return window.isValid ? window : .default
    }

    /// Store a new window (rejected unless 4–16 h) and mark it for push on
    /// the next sync. Returns false if invalid.
    @discardableResult
    func setRecordingWindow(_ window: RecordingWindow) -> Bool {
        guard window.isValid else { return false }
        guard window != recordingWindow else { return true }
        recordingWindow = window
        UserDefaults.standard.set(window.startMin, forKey: Self.windowStartKey)
        UserDefaults.standard.set(window.endMin, forKey: Self.windowEndKey)
        setWindowDirty(true)
        windowNote = ""
        return true
    }

    private func setWindowDirty(_ dirty: Bool) {
        windowDirty = dirty
        UserDefaults.standard.set(dirty, forKey: Self.windowDirtyKey)
    }

    /// Write settings.json to the watch and confirm it by DIGEST (v5+).
    /// Failures are logged and leave the flag set for the next sync — they
    /// never fail the night sync.
    private func pushRecordingWindow() async {
        let window = recordingWindow
        let data = window.settingsJSON
        do {
            try await client.writeFile(RecordingWindow.watchPath, data: data)
            if client.protocolVersion >= 5 {
                let digest = try await client.digest(RecordingWindow.watchPath)
                guard digest.fileSize == data.count, digest.crc32 == CRC32.compute(data) else {
                    throw FTSError.digestMismatch
                }
            }
            // Only clear if the user didn't change it again meanwhile.
            if window == recordingWindow { setWindowDirty(false) }
            windowNote = "Sent to the watch"
            DebugLog.write("settings.json pushed: \(String(decoding: data, as: UTF8.self))")
        } catch {
            windowNote = "Not sent yet: \(describe(error))"
            DebugLog.write("settings.json push failed: \(error.localizedDescription)")
        }
    }

    func connect() async {
        errorMessage = nil
        do { try await client.connect() }
        catch is CancellationError { /* user cancelled — nothing to report */ }
        catch { errorMessage = describe(error) }
    }

    func cancel() {
        client.cancelConnect()
    }

    func sync() async {
        guard !syncing else { return }
        errorMessage = nil
        syncing = true
        progress = 0
        defer { syncing = false }
        DebugLog.write("sync started")

        do {
            if client.phase != .ready {
                progressLabel = "Connecting…"
                try await client.connect()
            }

            if windowDirty {
                progressLabel = "Sending recording window…"
                await pushRecordingWindow()
            }

            progressLabel = "Listing nights on watch…"
            let entries = try await client.listDir(Self.watchDir + "/")
            let nightFiles = entries.filter { NightStore.dateKey(fromFileName: $0.name) != nil }
            let known = store.storedDateKeys()
            let tombstoned = deletedDateKeys
            let newFiles = nightFiles.filter { entry in
                guard let key = NightStore.dateKey(fromFileName: entry.name) else { return false }
                return !known.contains(key) && !tombstoned.contains(key)
            }

            var downloaded: [Night] = []
            for (index, entry) in newFiles.enumerated() {
                let path = Self.watchDir + "/" + entry.name
                progressLabel = "Night \(index + 1) of \(newFiles.count): \(entry.name)"
                let data = try await client.readFile(path) { [weak self] fraction in
                    Task { @MainActor in self?.progress = fraction }
                }

                // Validate before trusting anything.
                let night = try NightFile.parse(data)

                // Cheap integrity proof without read-back (protocol v5+).
                if client.protocolVersion >= 5 {
                    let digest = try await client.digest(path)
                    guard digest.fileSize == data.count, digest.crc32 == CRC32.compute(data) else {
                        throw FTSError.digestMismatch
                    }
                }

                try store.save(data, fileName: entry.name)
                downloaded.append(night)
            }

            var summary = newFiles.isEmpty ? "Up to date" : "Synced \(newFiles.count) night(s)"
            progressLabel = summary
            progress = 1
            reloadLocal()

            if healthExportEnabled, !downloaded.isEmpty {
                progressLabel = "Writing to Apple Health…"
                // The reloaded copies carry any adjustment (e.g. restored
                // from iCloud before the watch copy re-synced).
                let keys = Set(downloaded.map(\.header.dateKey))
                await exportToHealth(nights.filter { keys.contains($0.header.dateKey) })
            }

            // Prune AFTER the data is verified locally and pushed to Health.
            var pruned = 0
            if pruneAfterSync {
                for night in downloaded {
                    let path = Self.watchDir + "/slp_\(night.header.dateKey).bin"
                    do {
                        try await client.deleteFile(path)
                        pruned += 1
                    } catch {
                        // Per-file failure is logged in the BLE debug log;
                        // the file simply stays on the watch.
                    }
                }
                if pruned > 0 { summary += " · deleted \(pruned) from watch" }
            }
            progressLabel = summary
            DebugLog.write("sync ok: \(summary)")
        } catch {
            errorMessage = describe(error)
            progressLabel = ""
            DebugLog.write("sync failed: \(error.localizedDescription)")
        }
    }

    func setPrune(_ enabled: Bool) {
        pruneAfterSync = enabled
        UserDefaults.standard.set(enabled, forKey: Self.pruneEnabledKey)
    }

    /// Toggle from the UI. Enabling asks for HealthKit write access and
    /// back-exports any synced nights not yet written.
    func setHealthExport(_ enabled: Bool) {
        guard enabled else {
            healthExportEnabled = false
            UserDefaults.standard.set(false, forKey: Self.healthEnabledKey)
            healthNote = ""
            return
        }
        guard HealthKitExporter.isAvailable else {
            healthNote = HealthExportError.unavailable.localizedDescription
            return
        }
        Task {
            do {
                if try await health.requestWriteAuthorization() {
                    healthExportEnabled = true
                    UserDefaults.standard.set(true, forKey: Self.healthEnabledKey)
                    healthNote = ""
                    await exportToHealth(nights)
                } else {
                    healthNote = HealthExportError.notAuthorized.localizedDescription
                }
            } catch {
                healthNote = error.localizedDescription
            }
        }
    }

    /// Export nights not yet marked exported; marks on success. Health
    /// failures are reported in healthNote, never thrown into the sync flow.
    private func exportToHealth(_ candidates: [Night]) async {
        guard health.canWrite() else {
            healthNote = HealthExportError.notAuthorized.localizedDescription
            return
        }
        var done = exportedDateKeys
        var exportedCount = 0
        for night in candidates {
            let key = String(night.header.dateKey)
            guard !done.contains(key) else { continue }
            do {
                try await health.export(night)
                done.insert(key)
                exportedCount += 1
            } catch {
                healthNote = "Health export failed for \(night.displayDate): \(error.localizedDescription)"
            }
        }
        exportedDateKeys = done
        if exportedCount > 0 {
            healthNote = "\(exportedCount) night(s) written to Apple Health"
        }
    }

    /// Delete a night everywhere we can: local copy (which also removes the
    /// iCloud backup copy — delete means delete), watch copy (if the watch
    /// is connected right now), and tombstone the date so it never re-syncs.
    /// Health data already exported stays (write-only access).
    func delete(_ night: Night) {
        let key = String(night.header.dateKey)
        try? store.delete(night)

        tombstoneStore.insert(key)

        var exported = exportedDateKeys
        exported.remove(key)
        exportedDateKeys = exported

        reloadLocal()

        if client.phase == .ready {
            let path = Self.watchDir + "/slp_\(night.header.dateKey).bin"
            Task { try? await client.deleteFile(path) }
        }
    }

    private func describe(_ error: Error) -> String {
        if let e = error as? NightParseError {
            return "Unreadable night file (\(e)) — watch app newer than this app?"
        }
        return error.localizedDescription
    }
}
