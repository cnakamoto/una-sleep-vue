//
//  HealthKitExporter.swift
//  SleepVueSync
//
//  Writes nights to Apple Health as HKCategoryTypeIdentifierSleepAnalysis:
//  one .inBed sample over the sleep period plus one sample per stage run
//  inside it (AWAKE → .awake, LIGHT → .asleepCore, DEEP → .asleepDeep,
//  REM → .asleepREM) — the same shape watchOS itself writes. Only the
//  sleep period is exported (ADR-0007): the rest of the session and any
//  unworn epochs are never written. A night with no period writes nothing.
//
//  Every sample carries HKMetadataKeySyncIdentifier (sleepvue.<dateKey>.…)
//  + SyncVersion, so re-exporting the same night never duplicates. When the
//  user adjusts a night's period, `delete(_:)` removes that night's
//  samples — only ones this app wrote — and the night is exported again.
//  Write-only: the app never asks to read Health data; deleting its own
//  samples needs only share authorization.
//

import HealthKit

enum HealthExportError: Error, LocalizedError {
    case unavailable
    case notAuthorized

    var errorDescription: String? {
        switch self {
        case .unavailable: return "Apple Health is not available on this device."
        case .notAuthorized: return "No permission to write to Apple Health — enable it in Settings → Health → Data Access & Devices → SleepVue."
        }
    }
}

final class HealthKitExporter {

    static var isAvailable: Bool { HKHealthStore.isHealthDataAvailable() }

    private let store = HKHealthStore()
    private let sleepType = HKCategoryType(.sleepAnalysis)

    /// Ask for write-only access. Returns true if we may write sleep data.
    func requestWriteAuthorization() async throws -> Bool {
        guard Self.isAvailable else { throw HealthExportError.unavailable }
        // Request succeeds even if the user declines — check status after.
        try await store.requestAuthorization(toShare: [sleepType], read: [])
        return store.authorizationStatus(for: sleepType) == .sharingAuthorized
    }

    func canWrite() -> Bool {
        store.authorizationStatus(for: sleepType) == .sharingAuthorized
    }

    /// Write one night's sleep period. Safe to call repeatedly — sync
    /// identifiers make duplicates impossible, and the version (export
    /// time) lets a re-export replace a same-identifier sample.
    func export(_ night: Night) async throws {
        guard let period = night.period else { return }
        let runs = night.stageRuns.filter { !$0.unworn }
        guard !runs.isEmpty else { return }

        let device = HKDevice(name: "UNA Watch",
                              manufacturer: "UNA Watch Ltd",
                              model: "UNA Watch",
                              hardwareVersion: nil,
                              firmwareVersion: nil,
                              softwareVersion: nil,
                              localIdentifier: nil,
                              udiDeviceIdentifier: nil)
        let timeZone = TimeZone.current.identifier
        let keyPrefix = Self.keyPrefix(night)
        let version = Int(Date().timeIntervalSince1970)

        func sample(_ value: HKCategoryValueSleepAnalysis,
                    from start: Date, to end: Date, id: String) -> HKCategorySample {
            HKCategorySample(type: sleepType, value: value.rawValue, start: start, end: end,
                             device: device, metadata: [
                                 HKMetadataKeySyncIdentifier: id,
                                 HKMetadataKeySyncVersion: version,
                                 HKMetadataKeyTimeZone: timeZone,
                             ])
        }

        var samples: [HKCategorySample] = [
            sample(.inBed, from: period.lowerBound, to: period.upperBound, id: "\(keyPrefix).inbed")
        ]
        for (index, run) in runs.enumerated() {
            let value: HKCategoryValueSleepAnalysis
            switch run.stage {
            case .awake: value = .awake
            case .light: value = .asleepCore
            case .deep: value = .asleepDeep
            case .rem: value = .asleepREM
            }
            samples.append(sample(value, from: run.start, to: run.end,
                                  id: "\(keyPrefix).run.\(index)"))
        }

        try await store.save(samples)
    }

    /// Remove every sample this app wrote for one night: source = this app
    /// AND sync identifier one of sleepvue.<dateKey>.inbed / .run.N.
    /// HealthKit has no "begins with" for metadata, so the identifiers are
    /// enumerated — a night has at most one run per epoch, and older
    /// versions exported runs over the whole session, so the epoch count
    /// bounds every identifier ever written. Returns the number deleted.
    @discardableResult
    func delete(_ night: Night) async throws -> Int {
        let keyPrefix = Self.keyPrefix(night)
        var ids: [String] = ["\(keyPrefix).inbed"]
        ids.reserveCapacity(night.epochs.count + 1)
        for i in 0..<max(1, night.epochs.count) { ids.append("\(keyPrefix).run.\(i)") }

        let predicate = NSCompoundPredicate(andPredicateWithSubpredicates: [
            HKQuery.predicateForObjects(from: HKSource.default()),
            HKQuery.predicateForObjects(withMetadataKey: HKMetadataKeySyncIdentifier, allowedValues: ids),
        ])
        return try await withCheckedThrowingContinuation { cont in
            store.deleteObjects(of: sleepType, predicate: predicate) { _, count, error in
                if let error {
                    // "No data" is a successful no-op for our purposes.
                    if (error as? HKError)?.code == .errorNoData {
                        cont.resume(returning: 0)
                    } else {
                        cont.resume(throwing: error)
                    }
                } else {
                    cont.resume(returning: count)
                }
            }
        }
    }

    private static func keyPrefix(_ night: Night) -> String {
        "sleepvue.\(night.header.dateKey)"
    }
}
