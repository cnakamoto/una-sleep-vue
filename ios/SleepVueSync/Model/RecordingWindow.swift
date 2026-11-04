//
//  RecordingWindow.swift
//  SleepVueSync
//
//  The daily span of clock time the watch records every night (CONTEXT.md
//  "Recording window", ADR-0007). Set on the phone and pushed to the watch
//  as /Apps/SleepVue/settings.json — the shared contract:
//
//    {"v":1,"windowStartMin":1260,"windowEndMin":540}
//
//  Local minutes since midnight; wraps midnight when end < start; length
//  4–16 h. A missing or invalid file means the 21:00–09:00 default. The
//  phone writes it, the watch only reads it.
//
//  Pure Foundation so ParserCheck can verify the encoding.
//

import Foundation

struct RecordingWindow: Equatable {
    var startMin: Int   // 0..<1440
    var endMin: Int     // 0..<1440

    static let `default` = RecordingWindow(startMin: 21 * 60, endMin: 9 * 60)
    static let minLengthMin = 4 * 60
    static let maxLengthMin = 16 * 60

    /// Path on the watch (FTS).
    static let watchPath = "/Apps/SleepVue/settings.json"

    /// Minutes from start to end, wrapping midnight. 0 when start == end.
    var lengthMin: Int {
        (endMin - startMin + 1440) % 1440
    }

    var isValid: Bool {
        (0..<1440).contains(startMin) && (0..<1440).contains(endMin)
            && lengthMin >= Self.minLengthMin && lengthMin <= Self.maxLengthMin
    }

    /// The exact bytes of settings.json. Hand-built so the key order and
    /// spacing are fixed (the watch's stream reader doesn't care, but a
    /// stable encoding keeps the DIGEST check and tests deterministic).
    var settingsJSON: Data {
        Data("{\"v\":1,\"windowStartMin\":\(startMin),\"windowEndMin\":\(endMin)}".utf8)
    }

    /// "21:00"
    static func clockText(_ minutes: Int) -> String {
        String(format: "%02d:%02d", minutes / 60, minutes % 60)
    }
}
