//
//  ParserCheck — host-side verification harness (not part of the iOS app).
//
//  Compiles the Foundation-only app sources with swiftc and checks them
//  against real night files pulled from the watch:
//
//    swiftc -O -o parsercheck main.swift \
//        ../SleepVueSync/Model/NightFile.swift \
//        ../SleepVueSync/Model/RecordingWindow.swift \
//        ../SleepVueSync/FTS/FTSProtocol.swift
//    ./parsercheck [--fixture out.bin] ../../nights/slp_*.bin
//
//  Every run first executes the self-tests below (FTS codecs, settings.json,
//  a synthesized SLP2 night with a window, a period, unworn epochs and REM,
//  adjustments). They use `precondition`, not `assert`, so they still fire
//  under -O. `--fixture PATH` also writes that SLP2 night to PATH so it can
//  be fed back in here and to tools/verify_night.py.
//
//  Per-file output is line-for-line comparable with the Python reference
//  parser (tools/verify_night.py); crc32 with python3 zlib.crc32. SLP1
//  output is unchanged from earlier versions of this harness.

import Foundation

func fmtTime(_ d: Date) -> String {
    let f = DateFormatter()
    f.dateFormat = "HH:mm"
    return f.string(from: d)
}

func check(_ ok: Bool, _ what: @autoclosure () -> String, line: UInt = #line) {
    precondition(ok, "self-test failed: \(what())", line: line)
}

// MARK: - FTS codec round-trips

func testCodecs() {
    check(FTSPacket.parseReadData(
        Data([0x11, 0x01, 0, 0, 5, 0, 0, 0, 9, 0, 0, 0, 3, 0, 0, 0, 0xAA, 0xBB, 0xCC])
    ).map { $0.chunkOffset == 5 && $0.totalLength == 9 && $0.data == Data([0xAA, 0xBB, 0xCC]) } == true,
          "READ_DATA")
    check(FTSPacket.parseDigestStatus(
        Data([0x71, 0x01, 0, 0, 0x2C, 0x01, 0, 0, 0xDE, 0xAD, 0xBE, 0xEF])
    ).map { $0.fileSize == 300 && $0.crc32 == 0xEFBEADDE } == true, "DIGEST_STATUS")

    // WRITE 0x20: {cmd, 0, pathLen(2), offset(4), currentTime(8), totalSize(4), path}
    let path = RecordingWindow.watchPath
    let w = FTSPacket.makeWrite(path: path, offset: 0, currentTimeNs: 0x0102_0304_0506_0708, totalSize: 47)
    check(w.count == 20 + path.utf8.count, "WRITE length")
    check(w[0] == 0x20 && w[1] == 0, "WRITE cmd")
    check(w.leU16(at: 2) == UInt16(path.utf8.count), "WRITE pathLength")
    check(w.leU32(at: 4) == 0, "WRITE offset")
    check(w.leU64(at: 8) == 0x0102_0304_0506_0708, "WRITE currentTime")
    check(w.leU32(at: 16) == 47, "WRITE totalSize")
    check(String(decoding: w.subdata(in: 20..<w.count), as: UTF8.self) == path, "WRITE path")

    // WRITE_DATA 0x22: {cmd, status=1, 0, 0, offset(4), dataSize(4), data}
    let payload = Data("{\"v\":1}".utf8)
    let wd = FTSPacket.makeWriteData(offset: 9, data: payload)
    check(wd.count == 12 + payload.count, "WRITE_DATA length")
    check(wd[0] == 0x22 && wd[1] == 0x01 && wd[2] == 0 && wd[3] == 0, "WRITE_DATA head")
    check(wd.leU32(at: 4) == 9 && wd.leU32(at: 8) == UInt32(payload.count), "WRITE_DATA offset/size")
    check(wd.subdata(in: 12..<wd.count) == payload, "WRITE_DATA payload")

    // WRITE_PACING 0x21: {cmd, status, 0, 0, offset(4), truncatedTime(8), freeSpace(4)}
    var p = Data([0x21, 0x01, 0, 0])
    p.appendLE32(0)
    p.appendLE64(1_790_000_000_000_000_000)
    p.appendLE32(47)
    let ack = FTSPacket.parseWritePacing(p)
    check(ack?.status == .ok && ack?.offset == 0 && ack?.freeSpace == 47
          && ack?.truncatedTime == 1_790_000_000_000_000_000, "WRITE_PACING")
    // Parsing must also work on a slice with a non-zero startIndex.
    let sliced = (Data([0xFF]) + p).dropFirst()
    check(FTSPacket.parseWritePacing(sliced)?.freeSpace == 47, "WRITE_PACING slice")
    var terminal = p
    terminal.replaceSubrange(16..<20, with: Data([0, 0, 0, 0]))
    check(FTSPacket.parseWritePacing(terminal)?.freeSpace == 0, "WRITE_PACING terminal")
    check(FTSPacket.parseWritePacing(Data([0x21, 0x01])) == nil, "WRITE_PACING short")
    check(FTSPacket.parseWritePacing(Data([0x11]) + p.dropFirst()) == nil, "WRITE_PACING wrong cmd")
    var rejected = p
    rejected[1] = 0x05
    check(FTSPacket.parseWritePacing(rejected)?.status == .readOnly, "WRITE_PACING status")
}

// MARK: - settings.json

func testRecordingWindow() {
    check(String(decoding: RecordingWindow.default.settingsJSON, as: UTF8.self)
          == "{\"v\":1,\"windowStartMin\":1260,\"windowEndMin\":540}", "settings.json default bytes")
    check(RecordingWindow.default.lengthMin == 12 * 60 && RecordingWindow.default.isValid, "default 12 h")
    check(RecordingWindow(startMin: 22 * 60, endMin: 2 * 60).isValid, "4 h wrapping")
    check(!RecordingWindow(startMin: 22 * 60, endMin: 1 * 60 + 59).isValid, "3h59 invalid")
    check(RecordingWindow(startMin: 18 * 60, endMin: 10 * 60).isValid, "16 h valid")
    check(!RecordingWindow(startMin: 18 * 60, endMin: 10 * 60 + 1).isValid, "16h01 invalid")
    check(RecordingWindow(startMin: 1 * 60, endMin: 9 * 60).isValid, "non-wrapping 8 h")
    check(!RecordingWindow(startMin: 600, endMin: 600).isValid, "zero-length invalid")
    check(!RecordingWindow(startMin: 1440, endMin: 300).isValid, "out of range invalid")
    // The JSON must decode as the contract says.
    let obj = try? JSONSerialization.jsonObject(with: RecordingWindow(startMin: 1350, endMin: 420).settingsJSON)
        as? [String: Int]
    check(obj == ["v": 1, "windowStartMin": 1350, "windowEndMin": 420], "settings.json decodes")
}

// MARK: - Synthesized SLP2 night

struct Fixture {
    var data: Data
    var expected: [String: Int]
}

/// A 12 h session (21:00-ish → 09:00-ish) with a detected period of epochs
/// [120, 1080), unworn stretches before, inside and after the period, REM,
/// HR gaps and drops. The header is filled by an independent writer that
/// follows the ADR-0007 contract literally.
func makeSLP2Fixture(sleep: Bool = true) -> Fixture {
    let start: UInt32 = 1_790_103_600       // epoch-aligned
    let n = 1440
    let pLo = 120, pHi = 1080
    let unworn: [Range<Int>] = [0..<40, 500..<530, 1400..<1440]

    var seed: UInt32 = 0x5EED
    func rnd(_ m: UInt32) -> UInt32 {
        seed = seed &* 1_664_525 &+ 1_013_904_223
        return (seed >> 8) % m
    }

    var records: [UInt32] = []
    var stageOf: [Int] = [], hrOf: [Int] = [], isUnworn: [Bool] = []
    for i in 0..<n {
        if unworn.contains(where: { $0.contains(i) }) {
            records.append(1 | (1 << 31))     // LIGHT, unworn bit, nothing else
            stageOf.append(1); hrOf.append(0); isUnworn.append(true)
            continue
        }
        let stage: UInt32
        switch (i / 37) % 7 {
        case 0: stage = 0
        case 1, 2, 4: stage = 1
        case 3, 5: stage = 2
        default: stage = 3                    // REM
        }
        let movement = rnd(6)
        let hr: UInt32 = rnd(25) == 0 ? 0 : 48 + rnd(50)   // ~4 % gaps, some > 95
        let samples: UInt32 = hr == 0 ? 0 : 20 + rnd(10)
        let dropped: UInt32 = rnd(9) == 0 ? 1 : 0
        let spo2: UInt32 = rnd(3) == 0 ? 95 + rnd(4) : 0
        records.append(stage | (movement << 2) | (hr << 8) | (spo2 << 16) | (samples << 24) | (dropped << 30))
        stageOf.append(Int(stage)); hrOf.append(Int(hr)); isUnworn.append(false)
    }

    // Writer side of the contract.
    var counts = [0, 0, 0, 0], worn = 0, sessionWorn = 0
    var hrs: [Int] = []
    for i in 0..<n where !isUnworn[i] { sessionWorn += 1 }
    if sleep {
        for i in pLo..<pHi where !isUnworn[i] {
            worn += 1
            counts[stageOf[i]] += 1
            if hrOf[i] > 0 { hrs.append(hrOf[i]) }
        }
    }
    hrs.sort()
    let hrMin = hrs.isEmpty ? 0 : hrs[5 * (hrs.count - 1) / 100]
    let hrMax = hrs.isEmpty ? 0 : hrs[95 * (hrs.count - 1) / 100]
    let hrAvg = hrs.isEmpty ? 0 : hrs.reduce(0, +) / hrs.count
    let coverage = worn == 0 ? 0 : 100 * hrs.count / worn
    let expected: [String: Int] = [
        "total": worn / 2, "awake": counts[0] / 2, "light": counts[1] / 2,
        "deep": counts[2] / 2, "rem": counts[3] / 2, "worn": sessionWorn / 2,
        "hrMin": hrMin, "hrAvg": hrAvg, "hrMax": hrMax, "coverage": coverage,
    ]

    var d = Data("SLP2".utf8)
    d.appendLE32(20_261_002)                              // dateKey
    d.appendLE32(start)                                   // sessionStart
    d.appendLE32(start + UInt32(n) * 30)                  // sessionEnd
    d.appendLE32(sleep ? start + UInt32(pLo) * 30 : 0)    // sleepStart
    d.appendLE32(sleep ? start + UInt32(pHi) * 30 : 0)    // sleepEnd
    d.appendLE16(UInt16(n))
    for key in ["total", "awake", "light", "deep", "rem", "worn"] {
        d.appendLE16(UInt16(expected[key]!))
    }
    d.append(contentsOf: [UInt8(hrMin), UInt8(hrAvg), UInt8(hrMax), UInt8(coverage)])
    d.append(0x08 | 0x10)                                 // flags: auto-wake + manual
    d.append(48)                                          // headerSize
    d.appendLE32(0)                                       // trailerOffset
    precondition(d.count == 48)
    for r in records { d.appendLE32(r) }
    return Fixture(data: d, expected: expected)
}

func derivedMatches(_ night: Night, _ e: [String: Int]) -> Bool {
    night.totalMinutes == e["total"] && night.minutes(of: .awake) == e["awake"]
        && night.minutes(of: .light) == e["light"] && night.minutes(of: .deep) == e["deep"]
        && night.minutes(of: .rem) == e["rem"] && night.wornMinutes == e["worn"]
        && night.hrMin == e["hrMin"] && night.hrAvg == e["hrAvg"] && night.hrMax == e["hrMax"]
        && night.hrCoverage == e["coverage"]
}

func testSLP2Fixture() {
    let fixture = makeSLP2Fixture()
    let night = try! NightFile.parse(fixture.data)
    let h = night.header
    check(h.format == 2 && h.headerSize == 48 && h.epochCount == 1440, "SLP2 header basics")
    check(night.epochs.count == 1440, "SLP2 epoch count")
    check(night.epochs.filter(\.unworn).count == 110, "unworn bit read")
    check(night.epochs[0].unworn && night.epochs[0].stage == .light && night.epochs[0].hr == 0, "unworn epoch shape")
    check(night.epochs.contains { $0.stage == .rem }, "REM read as .rem")
    check(night.periodRange == 120..<1080, "period epoch slice")
    check(night.session.upperBound.timeIntervalSince(night.session.lowerBound) == 1440 * 30, "session span")
    check(night.detectedPeriod.map { $0.upperBound.timeIntervalSince($0.lowerBound) } == 960 * 30, "detected span")
    check(derivedMatches(night, fixture.expected), "SLP2 derived == contract writer")
    check(Int(h.totalMin) == fixture.expected["total"] && Int(h.remMin) == fixture.expected["rem"]
          && Int(h.wornMin) == fixture.expected["worn"], "SLP2 header fields")
    check(h.flags.contains(.autoWake) && h.flags.contains(.manual) && !h.flags.contains(.overrunCap), "flags")
    // Rounded down separately: the stage sum can sit up to 3 below total.
    let sum = SleepStage.allCases.reduce(0) { $0 + night.minutes(of: $1) }
    check(night.totalMinutes - sum >= 0 && night.totalMinutes - sum <= 3, "stage sum within 3 of total")
    // Stage runs exclude nothing inside the period but split on unworn.
    check(night.stageRuns.contains { $0.unworn }, "unworn run inside the period")
    check(night.sessionStageRuns.first?.unworn == true, "session starts unworn")
    check(night.periodHRSegments.allSatisfy { $0.allSatisfy { !$0.unworn && $0.hr > 0 } }, "HR segments")

    // No sleep detected: everything zero except worn minutes.
    let none = makeSLP2Fixture(sleep: false)
    let empty = try! NightFile.parse(none.data)
    check(empty.detectedPeriod == nil && empty.period == nil && empty.periodRange.isEmpty, "no period")
    check(derivedMatches(empty, none.expected) && empty.totalMinutes == 0 && empty.wornMinutes > 0,
          "no-period stats")

    // Adjustments: clamp to the session, recompute, reset.
    let s = night.session.lowerBound
    let adjusted = night.with(adjustment: s.addingTimeInterval(-3600)...s.addingTimeInterval(300 * 30))
    check(adjusted.adjustment?.lowerBound == s, "adjustment clamped to session start")
    check(adjusted.periodRange == 0..<300, "adjusted slice")
    check(adjusted.stats == night.stats(for: s...s.addingTimeInterval(300 * 30)), "live stats == saved stats")
    check(adjusted.totalMinutes == (300 - 40) / 2, "adjusted total skips unworn")
    check(adjusted == adjusted && adjusted != night && adjusted.hashValue == night.hashValue,
          "identity by dateKey, equality by period")
    check(adjusted.with(adjustment: nil).stats == night.stats, "reset to detected")
    let outside = night.with(adjustment: s.addingTimeInterval(-7200)...s.addingTimeInterval(-3600))
    check(outside.adjustment == nil && outside.period == night.detectedPeriod, "out-of-session adjustment ignored")
    let set = empty.with(adjustment: s.addingTimeInterval(120 * 30)...s.addingTimeInterval(1080 * 30))
    check(set.stats == night.stats, "setting a period on a no-sleep night")
    // A minute-snapped bound mid-epoch rounds to the nearest epoch.
    let mid = night.with(adjustment: s.addingTimeInterval(120 * 30 + 14)...s.addingTimeInterval(1080 * 30 + 16))
    check(mid.periodRange == 120..<1081, "mid-epoch rounding")

    // Truncated and unknown files fail cleanly.
    check((try? NightFile.parse(fixture.data.prefix(100))) == nil, "truncated SLP2 rejected")
    check((try? NightFile.parse(Data("SLP9".utf8) + fixture.data.dropFirst(4))) == nil, "bad magic rejected")
}

// MARK: - Per-file report

func report(_ url: URL, _ data: Data) throws {
    let night = try NightFile.parse(data)
    let h = night.header
    print("file=\(url.lastPathComponent)")
    let dropped = night.epochs.filter { $0.hrDropped }.count

    if h.format == 1 {
        // Unchanged from the SLP1-only harness, so old outputs still diff clean.
        print("dateKey=\(h.dateKey) bed=\(fmtTime(night.session.lowerBound)) wake=\(fmtTime(night.session.upperBound))")
        print("header: epochs=\(h.epochCount) total=\(h.totalMin) awake=\(h.awakeMin) "
            + "light=\(h.lightMin) deep=\(h.deepMin) hr=\(h.hrMin)/\(h.hrAvg)/\(h.hrMax) "
            + String(format: "flags=0x%02X", h.flags.rawValue) + " coverage=\(h.hrCoverage)")
        print("derived: total=\(night.totalMinutes) awake=\(night.minutes(of: .awake)) "
            + "light=\(night.minutes(of: .light)) deep=\(night.minutes(of: .deep)) "
            + "hr=\(night.hrMin)/\(night.hrAvg)/\(night.hrMax) coverage=\(night.hrCoverage) "
            + "gaps=\(night.epochs.count - night.epochs.filter { $0.hr > 0 }.count) dropped=\(dropped)")
        // v0.9.0 files (coverage != 0) must agree with the recomputation
        // exactly — the header is written by the same rank rule.
        if h.hrCoverage != 0 {
            let ok = Int(h.hrMin) == night.hrMin && Int(h.hrAvg) == night.hrAvg
                && Int(h.hrMax) == night.hrMax && Int(h.hrCoverage) == night.hrCoverage
            print("header==derived: \(ok ? "OK" : "MISMATCH")")
        }
    } else {
        let period = night.detectedPeriod.map { "\(fmtTime($0.lowerBound))-\(fmtTime($0.upperBound))" } ?? "none"
        print("dateKey=\(h.dateKey) format=SLP2 session=\(fmtTime(night.session.lowerBound))-"
            + "\(fmtTime(night.session.upperBound)) period=\(period) "
            + "slice=\(night.periodRange.lowerBound)..<\(night.periodRange.upperBound)")
        print("header: epochs=\(h.epochCount) total=\(h.totalMin) awake=\(h.awakeMin) "
            + "light=\(h.lightMin) deep=\(h.deepMin) rem=\(h.remMin) worn=\(h.wornMin) "
            + "hr=\(h.hrMin)/\(h.hrAvg)/\(h.hrMax) "
            + String(format: "flags=0x%02X", h.flags.rawValue) + " coverage=\(h.hrCoverage)")
        print("derived: total=\(night.totalMinutes) awake=\(night.minutes(of: .awake)) "
            + "light=\(night.minutes(of: .light)) deep=\(night.minutes(of: .deep)) "
            + "rem=\(night.minutes(of: .rem)) worn=\(night.wornMinutes) "
            + "hr=\(night.hrMin)/\(night.hrAvg)/\(night.hrMax) coverage=\(night.hrCoverage) "
            + "gaps=\(night.periodGapEpochs) dropped=\(dropped) "
            + "unworn=\(night.epochs.filter(\.unworn).count)")
        let ok = Int(h.totalMin) == night.totalMinutes && Int(h.awakeMin) == night.minutes(of: .awake)
            && Int(h.lightMin) == night.minutes(of: .light) && Int(h.deepMin) == night.minutes(of: .deep)
            && Int(h.remMin) == night.minutes(of: .rem) && Int(h.wornMin) == night.wornMinutes
            && Int(h.hrMin) == night.hrMin && Int(h.hrAvg) == night.hrAvg && Int(h.hrMax) == night.hrMax
            && Int(h.hrCoverage) == night.hrCoverage
        print("header==derived: \(ok ? "OK" : "MISMATCH")")
    }
    print(String(format: "crc32=0x%08X", CRC32.compute(data)))
}

// MARK: - Main

testCodecs()
testRecordingWindow()
testSLP2Fixture()

var args = Array(CommandLine.arguments.dropFirst())
if let i = args.firstIndex(of: "--fixture"), i + 1 < args.count {
    let out = URL(fileURLWithPath: args[i + 1])
    try! makeSLP2Fixture().data.write(to: out)
    FileHandle.standardError.write(Data("wrote SLP2 fixture to \(out.path)\n".utf8))
    args.removeSubrange(i...(i + 1))
}

guard !args.isEmpty else {
    FileHandle.standardError.write(Data("self-tests OK\nusage: parsercheck [--fixture out.bin] <night.bin> [...]\n".utf8))
    exit(0)
}

for path in args {
    let url = URL(fileURLWithPath: path)
    do {
        let data = try Data(contentsOf: url)
        try report(url, data)
    } catch {
        print("file=\(url.lastPathComponent) ERROR \(error)")
    }
}
FileHandle.standardError.write(Data("self-tests OK\n".utf8))
