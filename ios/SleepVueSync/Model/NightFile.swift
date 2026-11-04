//
//  NightFile.swift
//  SleepVueSync
//
//  Parser for SleepVue night files (slp_YYYYMMDD.bin) as written by the
//  watch app. Layout source of truth: SleepVue/Software/Libs/Header/SleepTypes.hpp.
//
//  Two formats (ADR-0007):
//  - SLP1 (watch ≤ v0.9.x): 32-byte header, the session IS the sleep
//    period (onset → wake), no unworn epochs.
//  - SLP2 (watch ≥ v0.10.0): 48-byte header. The session is the whole
//    recording window; the header carries the detected sleep period
//    (sleepStart/sleepEnd, 0 = none) and records start at `headerSize`.
//    Quality bit 31 marks unworn epochs, which count toward nothing.
//
//  Every stat (totals, stage minutes, HR range, coverage) covers only the
//  effective sleep period — the user's adjustment if any, else the detected
//  one — and skips unworn epochs. Stats conventions mirror the watch header
//  and tools/verify_night.py: derived from the epoch records, never trusted
//  from the header.
//
//  Pure Foundation so ParserCheck can verify it against real night files.
//

import Foundation

enum SleepStage: UInt8, CaseIterable {
    case awake = 0
    case light = 1
    case deep = 2
    case rem = 3    // SLP2 reserves it; zero until the watch's REM pass ships

    var displayName: String {
        switch self {
        case .awake: return "Awake"
        case .light: return "Light"
        case .deep: return "Deep"
        case .rem: return "REM"
        }
    }
}

/// One 30-second epoch. `hr == 0` and `spo2 == 0` mean "no sample".
struct SleepEpoch: Equatable, Hashable {
    let date: Date          // start of the 30 s window
    let stage: SleepStage
    let movement: UInt8     // motion event count (0–63)
    let hr: UInt8           // bpm (median of accepted 1 Hz samples), 0 = gap epoch
    let spo2: UInt8         // %, 0 = none
    // Quality byte (watch v0.9.0; both 0/false in older files = unknown):
    let hrSamples: UInt8    // 1 Hz samples that passed the cleaning gates (cap 63)
    let hrDropped: Bool     // the watch rejected >= 1 sample this epoch
    /// SLP2 quality bit 31: the watch was off the wrist. Stage reads LIGHT,
    /// hr and movement 0 — a placeholder that counts toward nothing.
    let unworn: Bool
}

struct NightFlags: OptionSet, Equatable, Hashable {
    let rawValue: UInt8
    static let unwornAbort   = NightFlags(rawValue: 0x01) // SLP1 only
    static let batteryAbort  = NightFlags(rawValue: 0x02)
    static let interrupted   = NightFlags(rawValue: 0x04) // power-off / USB mid-session
    static let autoWake      = NightFlags(rawValue: 0x08) // SLP1: closed by auto-wake; SLP2: ran past the window, closed at wake
    static let manual        = NightFlags(rawValue: 0x10) // SLP2: manual start or stop
    static let overrunCap    = NightFlags(rawValue: 0x20) // SLP2: hit window end + 2 h
}

/// The night file header, normalised over SLP1 and SLP2. For SLP1 the
/// session and the detected period are both bed → wake.
struct NightHeader: Equatable, Hashable {
    let format: Int         // 1 = SLP1, 2 = SLP2
    let dateKey: UInt32     // YYYYMMDD — SLP2: the window's start date; SLP1: sleep onset date
    let sessionStart: Date
    let sessionEnd: Date?   // nil = still recording on the watch
    let sleepStart: Date?   // detected period; nil = no sleep detected
    let sleepEnd: Date?
    let epochCount: UInt16
    let totalMin: UInt16    // period, worn epochs
    let awakeMin: UInt16
    let lightMin: UInt16
    let deepMin: UInt16
    let remMin: UInt16      // SLP2 only (0 until REM ships)
    let wornMin: UInt16     // SLP2: whole session; SLP1: 0 (not recorded)
    let hrMin: UInt8        // P5 of valid period HRs (raw min before v0.9.0); 0 = no valid HR
    let hrAvg: UInt8
    let hrMax: UInt8        // P95 (raw max before v0.9.0)
    let flags: NightFlags
    let hrCoverage: UInt8   // % of worn period epochs with HR; 0 = unknown (pre-v0.9.0 SLP1)
    let headerSize: Int     // records start here (32 or 48)
    let trailerOffset: UInt32 // SLP2: 0 = none (reserved for REM features)
}

/// A maximal stretch of one stage — same computation as plot_night.py `runs()`.
/// Unworn epochs form their own runs (`unworn == true`), never merged with
/// a worn LIGHT run.
struct StageRun: Equatable, Hashable {
    let start: Date
    let end: Date
    let stage: SleepStage
    let unworn: Bool
}

/// Everything the app shows or exports about a sleep period. All zero for
/// a night with no period.
struct PeriodStats: Equatable, Hashable {
    var totalMinutes = 0
    var awakeMinutes = 0
    var lightMinutes = 0
    var deepMinutes = 0
    var remMinutes = 0
    var hrMin = 0
    var hrAvg = 0
    var hrMax = 0
    var hrCoverage = 0
    var validHRCount = 0
    var wornEpochs = 0

    func minutes(of stage: SleepStage) -> Int {
        switch stage {
        case .awake: return awakeMinutes
        case .light: return lightMinutes
        case .deep: return deepMinutes
        case .rem: return remMinutes
        }
    }
}

struct Night: Hashable {
    let header: NightHeader
    let epochs: [SleepEpoch]
    /// The whole recording: every epoch, asleep or not.
    let session: ClosedRange<Date>
    /// What the watch detected (SLP1: the whole session).
    let detectedPeriod: ClosedRange<Date>?
    /// The user's correction from adjustments.json, already clamped to the
    /// session. Nil = use the detected period.
    let adjustment: ClosedRange<Date>?
    /// Epoch slice of the effective period (empty when there is none).
    let periodRange: Range<Int>
    /// Stats over `periodRange`, computed once per (night, adjustment).
    let stats: PeriodStats

    private let detectedRange: Range<Int>?

    init(header: NightHeader, epochs: [SleepEpoch], session: ClosedRange<Date>,
         detectedPeriod: ClosedRange<Date>?, detectedRange: Range<Int>?,
         adjustment: ClosedRange<Date>? = nil) {
        self.header = header
        self.epochs = epochs
        self.session = session
        self.detectedPeriod = detectedPeriod
        self.detectedRange = detectedRange
        let clamped = adjustment.flatMap { Night.clamp($0, to: session) }
        self.adjustment = clamped
        let range: Range<Int>
        if let clamped {
            range = Night.epochRange(of: clamped, sessionStart: session.lowerBound, count: epochs.count)
        } else {
            range = detectedRange ?? 0..<0
        }
        self.periodRange = range
        self.stats = Night.computeStats(epochs[range])
    }

    /// The same night with a different adjustment (nil = back to detected).
    /// Out-of-session bounds are clamped; an empty result is ignored.
    func with(adjustment: ClosedRange<Date>?) -> Night {
        Night(header: header, epochs: epochs, session: session,
              detectedPeriod: detectedPeriod, detectedRange: detectedRange,
              adjustment: adjustment)
    }

    // Identity is the dateKey, so navigation and list selection survive an
    // adjustment; equality also looks at the period so views refresh.
    static func == (a: Night, b: Night) -> Bool {
        a.header == b.header && a.adjustment == b.adjustment
    }

    func hash(into hasher: inout Hasher) {
        hasher.combine(header.dateKey)
    }

    // MARK: Period

    /// The effective sleep period: adjustment ?? detected. Nil = no sleep.
    var period: ClosedRange<Date>? { adjustment ?? detectedPeriod }
    var isAdjusted: Bool { adjustment != nil }
    var hasPeriod: Bool { period != nil }

    var periodEpochs: ArraySlice<SleepEpoch> { epochs[periodRange] }

    /// Clamp a period to the session; nil if nothing (≥ one epoch) is left.
    static func clamp(_ period: ClosedRange<Date>, to session: ClosedRange<Date>) -> ClosedRange<Date>? {
        let lo = max(period.lowerBound, session.lowerBound)
        let hi = min(period.upperBound, session.upperBound)
        guard hi.timeIntervalSince(lo) >= Double(NightFile.epochSeconds) else { return nil }
        return lo...hi
    }

    /// Epoch indices covered by a period. Bounds round to the nearest epoch
    /// boundary — minute-snapped adjustments may sit mid-epoch when the
    /// session didn't start on a whole minute.
    static func epochRange(of period: ClosedRange<Date>, sessionStart: Date, count: Int) -> Range<Int> {
        func index(_ d: Date) -> Int {
            let i = Int((d.timeIntervalSince(sessionStart) / Double(NightFile.epochSeconds)).rounded())
            return min(max(i, 0), count)
        }
        let lo = index(period.lowerBound), hi = index(period.upperBound)
        return lo < hi ? lo..<hi : lo..<lo
    }

    // MARK: Stage runs and HR segments

    /// Stage runs inside the period (HealthKit export, stats).
    var stageRuns: [StageRun] { Night.runs(epochs[periodRange]) }
    /// Stage runs over the whole session (drawing).
    var sessionStageRuns: [StageRun] { Night.runs(epochs[...]) }

    static func runs(_ slice: ArraySlice<SleepEpoch>) -> [StageRun] {
        guard let first = slice.first else { return [] }
        var runs: [StageRun] = []
        var start = first
        var last = first
        for e in slice.dropFirst() {
            if e.stage != start.stage || e.unworn != start.unworn {
                runs.append(StageRun(start: start.date, end: last.date.addingTimeInterval(30),
                                     stage: start.stage, unworn: start.unworn))
                start = e
            }
            last = e
        }
        runs.append(StageRun(start: start.date, end: last.date.addingTimeInterval(30),
                             stage: start.stage, unworn: start.unworn))
        return runs
    }

    // MARK: Epoch-derived stats (single source of truth — mirrors the watch header)

    var totalMinutes: Int { stats.totalMinutes }
    func minutes(of stage: SleepStage) -> Int { stats.minutes(of: stage) }
    /// Night HR range = P5–P95 of the valid period epoch HRs (ADR-0005),
    /// never the raw extremes. Shared integer rank rule
    /// sorted[(p*(n-1))/100] — same as the watch header and verify_night.py;
    /// recomputed here so old files display the trimmed range too.
    var hrMin: Int { stats.hrMin }
    var hrMax: Int { stats.hrMax }
    var hrAvg: Int { stats.hrAvg }
    /// % of worn period epochs with a valid HR — what the range rests on.
    var hrCoverage: Int { stats.hrCoverage }
    /// Worn epochs over the whole session, in minutes.
    var wornMinutes: Int { epochs.reduce(0) { $0 + ($1.unworn ? 0 : 1) } / 2 }
    /// Gap epochs (worn, no HR) inside the period.
    var periodGapEpochs: Int { stats.wornEpochs - stats.validHRCount }

    /// Stats a period would have — the live totals while dragging handles.
    func stats(for candidate: ClosedRange<Date>?) -> PeriodStats {
        guard let candidate, let clamped = Night.clamp(candidate, to: session) else { return PeriodStats() }
        let r = Night.epochRange(of: clamped, sessionStart: session.lowerBound, count: epochs.count)
        return Night.computeStats(epochs[r])
    }

    static func computeStats(_ slice: ArraySlice<SleepEpoch>) -> PeriodStats {
        var s = PeriodStats()
        var counts = [0, 0, 0, 0]
        var hrs: [Int] = []
        hrs.reserveCapacity(slice.count)
        for e in slice where !e.unworn {
            s.wornEpochs += 1
            counts[Int(e.stage.rawValue)] += 1
            if e.hr > 0 { hrs.append(Int(e.hr)) }
        }
        s.totalMinutes = s.wornEpochs / 2      // 30 s epochs, each rounded down
        s.awakeMinutes = counts[0] / 2
        s.lightMinutes = counts[1] / 2
        s.deepMinutes = counts[2] / 2
        s.remMinutes = counts[3] / 2
        s.validHRCount = hrs.count
        if !hrs.isEmpty {
            hrs.sort()
            s.hrMin = hrs[(5 * (hrs.count - 1)) / 100]
            s.hrMax = hrs[(95 * (hrs.count - 1)) / 100]
            s.hrAvg = hrs.reduce(0, +) / hrs.count
        }
        s.hrCoverage = s.wornEpochs == 0 ? 0 : hrs.count * 100 / s.wornEpochs
        return s
    }

    static func percentile(_ values: [Int], _ p: Int) -> Int {
        guard !values.isEmpty else { return 0 }
        let sorted = values.sorted()
        return sorted[(p * (sorted.count - 1)) / 100]
    }

    /// A run of this many consecutive gap epochs breaks the HR trace; a
    /// single missing epoch is bridged. Same rule as plot_night.py.
    static let hrGapBreakEpochs = 2

    /// Valid-HR epochs over the whole session, split into runs separated by
    /// >= `hrGapBreakEpochs` gaps (unworn epochs count as gaps), so a chart
    /// never draws a line across a real dropout.
    var hrSegments: [[SleepEpoch]] { Night.segments(epochs[...]) }
    /// The same, inside the period only.
    var periodHRSegments: [[SleepEpoch]] { Night.segments(epochs[periodRange]) }

    static func segments(_ slice: ArraySlice<SleepEpoch>) -> [[SleepEpoch]] {
        var segments: [[SleepEpoch]] = []
        var current: [SleepEpoch] = []
        var gap = 0
        for e in slice {
            if e.hr > 0 && !e.unworn {
                if gap >= Night.hrGapBreakEpochs, !current.isEmpty {
                    segments.append(current)
                    current = []
                }
                current.append(e)
                gap = 0
            } else {
                gap += 1
            }
        }
        if !current.isEmpty { segments.append(current) }
        return segments
    }

    /// dateKey like 20260903 → a display string like "Wed 3 Sep 2026".
    var displayDate: String {
        let s = String(header.dateKey)
        let parser = DateFormatter()
        parser.locale = Locale(identifier: "en_US_POSIX")
        parser.dateFormat = "yyyyMMdd"
        guard let d = parser.date(from: s) else { return s }
        let out = DateFormatter()
        out.dateFormat = "EEE d MMM yyyy"
        return out.string(from: d)
    }
}

enum NightParseError: Error, Equatable {
    case tooShort
    case badMagic
    case truncated
}

enum NightFile {

    static let slp1HeaderSize = 32
    static let slp2HeaderSize = 48
    static let epochSize = 4
    static let epochSeconds: UInt32 = 30

    static func parse(_ data: Data) throws -> Night {
        guard data.count >= slp1HeaderSize else { throw NightParseError.tooShort }
        let magic = data.prefix(4)
        if magic == Data("SLP1".utf8) { return try parseSLP1(data) }
        if magic == Data("SLP2".utf8) { return try parseSLP2(data) }
        throw NightParseError.badMagic
    }

    /// SLP1 (32 bytes): magic, dateKey, bedEpoch, wakeEpoch, epochCount u16,
    /// total/awake/light/deep u16, hrMin/Avg/Max u8, flags u8, hrCoverage u8,
    /// reserved u8. Session = period = bed → wake.
    private static func parseSLP1(_ data: Data) throws -> Night {
        let n = Int(data.leU16(at: 16))
        guard data.count >= slp1HeaderSize + n * epochSize else { throw NightParseError.truncated }

        let bedEpoch = data.leU32(at: 8)
        let wakeEpoch = data.leU32(at: 12)
        let bed = date(bedEpoch)
        let wake = wakeEpoch == 0 ? nil : date(wakeEpoch)

        let header = NightHeader(
            format: 1,
            dateKey: data.leU32(at: 4),
            sessionStart: bed,
            sessionEnd: wake,
            sleepStart: bed,
            sleepEnd: wake,
            epochCount: UInt16(n),
            totalMin: data.leU16(at: 18),
            awakeMin: data.leU16(at: 20),
            lightMin: data.leU16(at: 22),
            deepMin: data.leU16(at: 24),
            remMin: 0,
            wornMin: 0,
            hrMin: data.byte(26),
            hrAvg: data.byte(27),
            hrMax: data.byte(28),
            flags: NightFlags(rawValue: data.byte(29)),
            hrCoverage: data.byte(30),
            headerSize: slp1HeaderSize,
            trailerOffset: 0
        )
        let epochs = parseEpochs(data, at: slp1HeaderSize, count: n, start: bedEpoch)
        let end = wake ?? bed.addingTimeInterval(Double(n) * Double(epochSeconds))
        let session = bed...max(bed, end)
        return Night(header: header, epochs: epochs, session: session,
                     detectedPeriod: session, detectedRange: 0..<n)
    }

    /// SLP2 (48 bytes) — the shared contract in ADR-0007 / SleepTypes.hpp.
    private static func parseSLP2(_ data: Data) throws -> Night {
        guard data.count >= slp2HeaderSize else { throw NightParseError.tooShort }
        let n = Int(data.leU16(at: 24))
        let recordsAt = max(Int(data.byte(43)), slp2HeaderSize)
        guard data.count >= recordsAt + n * epochSize else { throw NightParseError.truncated }

        let startEpoch = data.leU32(at: 8)
        let endEpoch = data.leU32(at: 12)
        let sleepStart = data.leU32(at: 16)
        let sleepEnd = data.leU32(at: 20)
        let hasPeriod = sleepStart != 0 && sleepEnd > sleepStart

        let header = NightHeader(
            format: 2,
            dateKey: data.leU32(at: 4),
            sessionStart: date(startEpoch),
            sessionEnd: endEpoch == 0 ? nil : date(endEpoch),
            sleepStart: hasPeriod ? date(sleepStart) : nil,
            sleepEnd: hasPeriod ? date(sleepEnd) : nil,
            epochCount: UInt16(n),
            totalMin: data.leU16(at: 26),
            awakeMin: data.leU16(at: 28),
            lightMin: data.leU16(at: 30),
            deepMin: data.leU16(at: 32),
            remMin: data.leU16(at: 34),
            wornMin: data.leU16(at: 36),
            hrMin: data.byte(38),
            hrAvg: data.byte(39),
            hrMax: data.byte(40),
            flags: NightFlags(rawValue: data.byte(42)),
            hrCoverage: data.byte(41),
            headerSize: recordsAt,
            trailerOffset: data.leU32(at: 44)
        )
        let epochs = parseEpochs(data, at: recordsAt, count: n, start: startEpoch)

        // Session: the header's end, else (still recording) the last epoch's.
        let recordedEnd = startEpoch + UInt32(n) * epochSeconds
        let sessionEnd = max(startEpoch, endEpoch == 0 ? recordedEnd : endEpoch)
        let session = date(startEpoch)...date(sessionEnd)

        // Period epochs are [(sleepStart−sessionStart)/30, (sleepEnd−sessionStart)/30).
        var detected: ClosedRange<Date>?
        var detectedRange: Range<Int>?
        if hasPeriod, sleepStart >= startEpoch {
            let lo = min(Int((sleepStart - startEpoch) / epochSeconds), n)
            let hi = min(Int((sleepEnd - startEpoch) / epochSeconds), n)
            if lo < hi {
                detectedRange = lo..<hi
                detected = Night.clamp(date(sleepStart)...date(sleepEnd), to: session)
            }
        }
        return Night(header: header, epochs: epochs, session: session,
                     detectedPeriod: detected, detectedRange: detected == nil ? nil : detectedRange)
    }

    // EpochRecord: stage:2 | movement:6 | hr:8 | spo2:8 | quality:8 (LE u32)
    // quality: hrSamples:6 | hrDropped:1 | unworn:1 (SLP2)
    private static func parseEpochs(_ data: Data, at offset: Int, count n: Int, start: UInt32) -> [SleepEpoch] {
        var epochs: [SleepEpoch] = []
        epochs.reserveCapacity(n)
        for i in 0..<n {
            let bits = data.leU32(at: offset + i * epochSize)
            epochs.append(SleepEpoch(
                date: date(start + UInt32(i) * epochSeconds),
                stage: SleepStage(rawValue: UInt8(bits & 0x3)) ?? .light,
                movement: UInt8((bits >> 2) & 0x3F),
                hr: UInt8((bits >> 8) & 0xFF),
                spo2: UInt8((bits >> 16) & 0xFF),
                hrSamples: UInt8((bits >> 24) & 0x3F),
                hrDropped: (bits >> 30) & 0x1 == 1,
                unworn: (bits >> 31) & 0x1 == 1
            ))
        }
        return epochs
    }

    private static func date(_ unix: UInt32) -> Date {
        Date(timeIntervalSince1970: TimeInterval(unix))
    }
}

private extension Data {
    func byte(_ offset: Int) -> UInt8 {
        self[index(startIndex, offsetBy: offset)]
    }
}
