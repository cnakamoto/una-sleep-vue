//
//  AdjustmentStore.swift
//  SleepVueSync
//
//  The user's corrections to each night's sleep period (ADR-0007). Stored
//  beside the nights as adjustments.json in the night-store directory —
//  never in the watch's file — so they ride along with the iCloud
//  container and manual backups exactly like tombstones.json, and survive a
//  resync, a reinstall and a restore. A night's adjustment is removed with
//  the night (delete / tombstone reconcile).
//
//  File format (shared contract): {"20260915":{"start":<unix>,"end":<unix>}}
//  Either value is clamped to the session when applied; an absent key means
//  "use the detected period".
//

import Foundation

struct SleepAdjustment: Codable, Equatable {
    var start: Int64    // unix seconds
    var end: Int64

    init(start: Int64, end: Int64) {
        self.start = start
        self.end = end
    }

    init(_ period: ClosedRange<Date>) {
        start = Int64(period.lowerBound.timeIntervalSince1970.rounded())
        end = Int64(period.upperBound.timeIntervalSince1970.rounded())
    }

    /// Nil when the stored values are unusable (end not after start).
    var period: ClosedRange<Date>? {
        guard end > start else { return nil }
        return Date(timeIntervalSince1970: TimeInterval(start))...Date(timeIntervalSince1970: TimeInterval(end))
    }
}

final class AdjustmentStore {

    static let fileName = "adjustments.json"

    /// Resolves the current store directory (NightStore may switch it
    /// between Documents and the iCloud container).
    private let directoryProvider: () -> URL

    init(directory: @escaping () -> URL) {
        directoryProvider = directory
    }

    private var fileURL: URL {
        directoryProvider().appendingPathComponent(Self.fileName)
    }

    /// All adjustments, keyed by dateKey ("20260915").
    func all() -> [String: SleepAdjustment] {
        Self.read(fileURL)
    }

    func set(_ dateKey: String, _ adjustment: SleepAdjustment?) {
        var map = all()
        map[dateKey] = adjustment
        write(map)
    }

    func remove(_ dateKey: String) {
        var map = all()
        guard map.removeValue(forKey: dateKey) != nil else { return }
        write(map)
    }

    /// Merge adjustments from a backup: a backup's value only fills a
    /// dateKey that has no local adjustment — the local edit is newer.
    func mergeMissing(_ incoming: [String: SleepAdjustment]) {
        var map = all()
        var changed = false
        for (key, value) in incoming where map[key] == nil {
            map[key] = value
            changed = true
        }
        if changed { write(map) }
    }

    /// Decode an adjustments.json anywhere (backup folders, migration).
    /// Unreadable or absent → empty.
    static func read(_ url: URL) -> [String: SleepAdjustment] {
        guard let data = try? Data(contentsOf: url),
              let map = try? JSONDecoder().decode([String: SleepAdjustment].self, from: data)
        else { return [:] }
        return map
    }

    private func write(_ map: [String: SleepAdjustment]) {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        guard let data = try? encoder.encode(map) else { return }
        try? FileManager.default.createDirectory(at: directoryProvider(), withIntermediateDirectories: true)
        try? data.write(to: fileURL, options: .atomic)
    }
}
