//
//  NightDetailView.swift
//  SleepVueSync
//
//  One night: summary header, stage split, hypnogram, HR curve, movement.
//  Same panels as tools/plot_night.py. Hosted as a page inside
//  NightPagerView, which owns the navigation title and ‹ › controls.
//
//  Every chart spans the whole session (ADR-0007) with the time outside
//  the sleep period washed out; every number covers the period only.
//  "Adjust sleep" turns on edit mode: drag on the hypnogram to move the
//  nearer of the two period bounds (snapped to whole minutes, clamped to
//  the session), with live totals, then Save / Cancel / Reset to detected.
//  The pager drops its swipe paging while editing (see NightPagerView), so
//  the drag never fights the page swipe.
//

import Charts
import SwiftUI

struct NightDetailView: View {
    let night: Night
    /// Edit state lives in the pager so it survives the pager swapping its
    /// TabView for a single page while editing.
    @Binding var editing: Bool
    @Binding var draft: ClosedRange<Date>?

    @EnvironmentObject private var state: AppState
    @State private var activeHandle: Handle?

    private enum Handle { case start, end }

    /// The period on screen: the draft while editing, else the effective one.
    private var shownPeriod: ClosedRange<Date>? { editing ? draft : night.period }
    private var stats: PeriodStats { editing ? night.stats(for: draft) : night.stats }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 20) {
                header
                if shownPeriod != nil { stageSplit }
                hypnogramSection
                hrSection
                movementSection
            }
            .padding()
        }
    }

    // MARK: - Header

    private var header: some View {
        VStack(alignment: .leading, spacing: 4) {
            if let period = shownPeriod {
                HStack(alignment: .firstTextBaseline) {
                    Text(minutesText(stats.totalMinutes))
                        .font(.system(size: 44, weight: .semibold, design: .rounded))
                        .contentTransition(.numericText())
                    Spacer()
                    VStack(alignment: .trailing) {
                        Text("\(timeText(period.lowerBound)) → \(timeText(period.upperBound))")
                            .monospacedDigit()
                        Text("HR \(stats.hrMin)–\(stats.hrMax) avg \(stats.hrAvg)")
                    }
                    .font(.subheadline)
                    .foregroundStyle(.secondary)
                }
            } else {
                HStack(alignment: .firstTextBaseline) {
                    Text("No sleep detected")
                        .font(.system(size: 28, weight: .semibold, design: .rounded))
                    Spacer()
                }
            }

            Text(sessionLine)
                .font(.caption)
                .foregroundStyle(.secondary)

            // Always one badge row tall (blank on unflagged nights) so the
            // charts don't jump when swiping between flagged/unflagged nights.
            NightFlagBadges(flags: night.header.flags, adjusted: night.isAdjusted, reservesRow: true)

            controls
                .padding(.top, 4)
        }
    }

    private var sessionLine: String {
        var line = "Recorded \(timeText(night.session.lowerBound)) → \(timeText(night.session.upperBound))"
        if editing { line += " · drag on the stages chart to move the nearer bound" }
        return line
    }

    @ViewBuilder
    private var controls: some View {
        if editing {
            HStack(spacing: 12) {
                Button("Cancel") {
                    editing = false
                    draft = nil
                }
                if night.isAdjusted {
                    Button("Reset to detected") {
                        state.adjust(night.header.dateKey, period: nil)
                        editing = false
                        draft = nil
                    }
                }
                Spacer()
                Button("Save") {
                    state.adjust(night.header.dateKey, period: draft)
                    editing = false
                    draft = nil
                }
                .buttonStyle(.borderedProminent)
                .disabled(draft == nil || draft == night.period)
            }
            .font(.subheadline)
        } else if night.period == nil {
            Button("Set sleep period") {
                draft = Self.middle(of: night.session, hours: 8)
                editing = true
            }
            .buttonStyle(.bordered)
            .font(.subheadline)
        } else {
            Button("Adjust sleep") {
                draft = night.period
                editing = true
            }
            .buttonStyle(.bordered)
            .font(.subheadline)
        }
    }

    /// The session's middle `hours` (the whole session if shorter),
    /// minute-snapped — where "Set sleep period" puts the handles.
    static func middle(of session: ClosedRange<Date>, hours: Double) -> ClosedRange<Date> {
        let length = session.upperBound.timeIntervalSince(session.lowerBound)
        let span = min(length, hours * 3600)
        let start = snapToMinute(session.lowerBound.addingTimeInterval((length - span) / 2))
        let lo = max(start, session.lowerBound)
        let hi = min(snapToMinute(lo.addingTimeInterval(span)), session.upperBound)
        return lo...max(lo, hi)
    }

    static func snapToMinute(_ d: Date) -> Date {
        Date(timeIntervalSince1970: (d.timeIntervalSince1970 / 60).rounded() * 60)
    }

    // MARK: - Stage split

    private var stageSplit: some View {
        let s = stats
        let stages: [SleepStage] = s.remMinutes > 0 ? [.awake, .rem, .light, .deep] : [.awake, .light, .deep]
        let total = max(1, stages.reduce(0) { $0 + s.minutes(of: $1) })

        return VStack(alignment: .leading, spacing: 8) {
            GeometryReader { geo in
                HStack(spacing: 2) {
                    ForEach(stages, id: \.self) { stage in
                        splitPart(stage, minutes: s.minutes(of: stage), total: total, width: geo.size.width)
                    }
                }
            }
            .frame(height: 14)
            .clipShape(RoundedRectangle(cornerRadius: 7))

            HStack(spacing: 16) {
                ForEach(stages, id: \.self) { stage in
                    legend(stage, minutes: s.minutes(of: stage))
                }
            }
            .font(.caption)
        }
    }

    private func splitPart(_ stage: SleepStage, minutes: Int, total: Int, width: CGFloat) -> some View {
        stage.color
            .frame(width: minutes > 0 ? max(4, width * CGFloat(minutes) / CGFloat(total)) : 0)
    }

    private func legend(_ stage: SleepStage, minutes: Int) -> some View {
        HStack(spacing: 4) {
            Circle().fill(stage.color).frame(width: 8, height: 8)
            Text("\(stage.displayName) \(minutesText(minutes))")
                .foregroundStyle(.secondary)
        }
    }

    // MARK: - Charts

    /// One time domain for all panels — with hidden y-axes everywhere this
    /// makes the plot areas identical, so the charts align vertically.
    private var xDomain: ClosedRange<Date> { night.session }

    private var hypnogramSection: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Sleep stages").font(.headline)
            HypnogramView(night: night, height: editing ? 160 : 120,
                          periodOverride: editing ? .some(draft) : nil)
                .sleepChartXAxis(xDomain)
                .chartOverlay { proxy in
                    GeometryReader { geo in
                        if editing, let anchor = proxy.plotFrame {
                            editOverlay(proxy: proxy, frame: geo[anchor])
                        }
                    }
                }
        }
    }

    // MARK: - Edit handles

    /// A clear drag surface over the plot plus two knobs at the period
    /// bounds. A drag grabs whichever bound is nearer where it started.
    @ViewBuilder
    private func editOverlay(proxy: ChartProxy, frame: CGRect) -> some View {
        ZStack(alignment: .topLeading) {
            Rectangle()
                .fill(Color.clear)
                .contentShape(Rectangle())
                .gesture(
                    DragGesture(minimumDistance: 0)
                        .onChanged { value in drag(value, proxy: proxy, width: frame.width) }
                        .onEnded { _ in activeHandle = nil }
                )
            if let draft {
                knob(at: proxy.position(forX: draft.lowerBound), height: frame.height,
                     active: activeHandle == .start)
                knob(at: proxy.position(forX: draft.upperBound), height: frame.height,
                     active: activeHandle == .end)
            }
        }
        .frame(width: frame.width, height: frame.height)
        .offset(x: frame.minX, y: frame.minY)
    }

    private func knob(at x: CGFloat?, height: CGFloat, active: Bool) -> some View {
        Capsule()
            .fill(Color.accentColor)
            .frame(width: active ? 14 : 10, height: 28)
            .overlay(Capsule().stroke(Color(uiColor: .systemBackground), lineWidth: 2))
            .position(x: x ?? -100, y: height / 2)
            .allowsHitTesting(false)
            .accessibilityHidden(true)
    }

    private func drag(_ value: DragGesture.Value, proxy: ChartProxy, width: CGFloat) {
        guard let current = draft else { return }
        if activeHandle == nil {
            let x0 = value.startLocation.x
            let ds = abs((proxy.position(forX: current.lowerBound) ?? 0) - x0)
            let de = abs((proxy.position(forX: current.upperBound) ?? width) - x0)
            activeHandle = ds <= de ? .start : .end
        }
        let x = min(max(value.location.x, 0), width)
        guard let raw: Date = proxy.value(atX: x) else { return }
        let session = night.session
        let t = min(max(Self.snapToMinute(raw), session.lowerBound), session.upperBound)
        let minGap: TimeInterval = 60
        switch activeHandle {
        case .start:
            let lo = min(t, current.upperBound.addingTimeInterval(-minGap))
            draft = max(lo, session.lowerBound)...current.upperBound
        case .end:
            let hi = max(t, current.lowerBound.addingTimeInterval(minGap))
            draft = current.lowerBound...min(hi, session.upperBound)
        case nil:
            break
        }
    }

    private var hrSection: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Heart rate · \(stats.hrMin)–\(stats.hrMax) bpm · \(stats.hrCoverage) % coverage")
                .font(.headline)
            // One series per contiguous run so the line breaks at dropouts
            // (>= 2 gap epochs) instead of bridging them.
            // Fixed 45–95 bpm scale so nights are comparable at a glance.
            // The y-axis stays hidden (shared plot rect for alignment), so
            // the 10 bpm gridlines are RuleMarks labelled inside the plot.
            Chart {
                ForEach(Self.hrGridlines, id: \.self) { bpm in
                    RuleMark(y: .value("bpm", bpm))
                        .lineStyle(StrokeStyle(lineWidth: 0.5))
                        .foregroundStyle(Color.secondary.opacity(0.4))
                }
                // Where the curve leaves the band it flattens against the
                // edge, which would otherwise be indistinguishable from a
                // genuinely steady 95 bpm — so mark the stretch.
                ForEach(hrClipRuns, id: \.self) { run in
                    RuleMark(
                        xStart: .value("From", run.start),
                        xEnd: .value("To", run.end),
                        y: .value("bpm", run.high
                                  ? Self.hrDomain.upperBound - Self.hrClipInset
                                  : Self.hrDomain.lowerBound + Self.hrClipInset)
                    )
                    .lineStyle(StrokeStyle(lineWidth: 2))
                    .foregroundStyle(Self.hrColor)
                }
                ForEach(hrPoints, id: \.epoch.date) { point in
                    LineMark(
                        x: .value("Time", point.epoch.date),
                        y: .value("bpm", point.epoch.hr),
                        series: .value("Run", point.run)
                    )
                    .foregroundStyle(Self.hrColor)
                }
                OutsidePeriodMarks(session: night.session, period: shownPeriod)
                if editing { PeriodHandleMarks(period: draft) }
                // The bpm labels sit at the plot's left edge, which is
                // usually outside the sleep period — so they go on clear
                // rules drawn after the shading, never washed out by it.
                ForEach(Self.hrGridlines, id: \.self) { bpm in
                    RuleMark(y: .value("bpm", bpm))
                        .foregroundStyle(Color.clear)
                        .annotation(position: .top, alignment: .leading, spacing: 1) {
                            Text("\(bpm)")
                                .font(.system(size: 9))
                                .foregroundStyle(.secondary)
                        }
                }
            }
            .chartYScale(domain: Self.hrDomain)
            .chartPlotStyle { $0.clipped() }   // epochs outside 45–95 are cut off
            .frame(height: 160)
            .sleepChartXAxis(xDomain)
            .accessibilityLabel(hrClipRuns.isEmpty
                ? "Heart rate"
                : "Heart rate, \(hrClipRuns.count) stretch(es) beyond the 45 to 95 band")
        }
    }

    private static let hrColor = Color(red: 0.88, green: 0.33, blue: 0.44)
    private static let movementColor = Color(red: 0.78, green: 0.71, blue: 0.35)
    private static let hrDomain = 45...95
    private static let hrGridlines = Array(stride(from: 50, through: 90, by: 10))
    /// Clip markers sit 1 bpm inside the bound: drawn exactly on it, the
    /// plot clip would take half the stroke.
    private static let hrClipInset = 1
    private static let epochSeconds: TimeInterval = 30
    /// Most clips are a single epoch, and 30 s on a 10-hour axis is a third
    /// of a point wide — invisible. Short runs are widened (centred) to
    /// this so the marker is actually legible; it exaggerates duration, but
    /// the marker's job is "the curve left the band here", not "for exactly
    /// this long".
    private static let hrClipMinSpan: TimeInterval = 120

    private struct ClipRun: Hashable {
        let start: Date
        let end: Date
        /// Pinned to the top of the band; otherwise the bottom.
        let high: Bool
    }

    /// Contiguous stretches whose HR falls outside the fixed band, split by
    /// which edge they hit. Built from hrSegments, so gap epochs can't leak
    /// in — hr == 0 means "no sample", not a 0 bpm reading, and treating one
    /// as a low-side clip would mark every dropout.
    private var hrClipRuns: [ClipRun] {
        var runs: [ClipRun] = []
        for segment in night.hrSegments {
            var open: ClipRun?
            for epoch in segment {
                let hr = Int(epoch.hr)
                let high = hr > Self.hrDomain.upperBound
                let outside = high || hr < Self.hrDomain.lowerBound
                let epochEnd = epoch.date.addingTimeInterval(Self.epochSeconds)
                if outside {
                    if let run = open, run.high == high {
                        open = ClipRun(start: run.start, end: epochEnd, high: high)
                    } else {
                        if let run = open { runs.append(run) }   // switched edges
                        open = ClipRun(start: epoch.date, end: epochEnd, high: high)
                    }
                } else if let run = open {
                    runs.append(run)
                    open = nil
                }
            }
            if let run = open { runs.append(run) }
        }
        return runs.map(Self.widened)
    }

    /// Grow a run to hrClipMinSpan, keeping it centred on the real clip.
    private static func widened(_ run: ClipRun) -> ClipRun {
        let span = run.end.timeIntervalSince(run.start)
        guard span < hrClipMinSpan else { return run }
        let grow = (hrClipMinSpan - span) / 2
        return ClipRun(
            start: run.start.addingTimeInterval(-grow),
            end: run.end.addingTimeInterval(grow),
            high: run.high
        )
    }

    private struct HRPoint {
        let epoch: SleepEpoch
        let run: Int
    }

    private var hrPoints: [HRPoint] {
        night.hrSegments.enumerated().flatMap { run, segment in
            segment.map { HRPoint(epoch: $0, run: run) }
        }
    }

    private var movementSection: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Movement").font(.headline)
            Chart {
                ForEach(night.epochs, id: \.date) { epoch in
                    BarMark(
                        x: .value("Time", epoch.date),
                        y: .value("Motion", epoch.movement)
                    )
                    .foregroundStyle(Self.movementColor)
                }
                OutsidePeriodMarks(session: night.session, period: shownPeriod)
                if editing { PeriodHandleMarks(period: draft) }
            }
            // Fixed 0–8 so bar heights compare across nights. The field can
            // reach 63, but nights 2026-09-02…15 never exceed 7 (99th pct
            // ≤ 5), so a 0–63 axis would flatten every bar.
            .chartYScale(domain: 0...8)
            .chartPlotStyle { $0.clipped() }   // rare spikes > 8 are cut off
            .frame(height: 100)
            .sleepChartXAxis(xDomain)
        }
    }
}
