//
//  HypnogramView.swift
//  SleepVueSync
//
//  Classic hypnogram as a Swift Charts plot (one RectangleMark per stage
//  run): AWAKE on top, then REM, LIGHT, DEEP at the bottom. Being a Chart
//  lets it share the exact same plot geometry as the HR and movement panels
//  (see SleepChartStyle.swift) — the x domain (the whole session) is
//  applied by the parent. Time outside the sleep period is washed out;
//  unworn stretches draw as a faint grey band instead of a stage.
//

import Charts
import SwiftUI

extension SleepStage {
    var color: Color {
        switch self {
        case .awake: return Color(red: 0.91, green: 0.64, blue: 0.24) // #e8a33d
        case .rem: return Color(red: 0.55, green: 0.42, blue: 0.82)
        case .light: return Color(red: 0.31, green: 0.56, blue: 0.82) // #4f8fd0
        case .deep: return Color(red: 0.21, green: 0.28, blue: 0.78)
        }
    }

    /// Band index 0–3 from the top; with the y mapping below it places
    /// AWAKE at the top of the hypnogram and DEEP at the bottom.
    var band: Int {
        switch self {
        case .awake: return 0
        case .rem: return 1
        case .light: return 2
        case .deep: return 3
        }
    }
}

struct HypnogramView: View {
    let night: Night
    /// 120 on the detail page; the Latest night card uses a shorter one.
    var height: CGFloat = 120
    /// While adjusting: the draft period (shading + handle rules follow it).
    var periodOverride: ClosedRange<Date>?? = nil

    private var shownPeriod: ClosedRange<Date>? {
        periodOverride ?? night.period
    }

    var body: some View {
        Chart {
            ForEach(night.sessionStageRuns, id: \.start) { run in
                if run.unworn {
                    RectangleMark(
                        xStart: .value("Start", run.start),
                        xEnd: .value("End", run.end),
                        yStart: .value("Base", 0),
                        yEnd: .value("Top", 4)
                    )
                    .foregroundStyle(Color.secondary.opacity(0.15))
                } else {
                    RectangleMark(
                        xStart: .value("Start", run.start),
                        xEnd: .value("End", run.end),
                        // y domain 0...4; awake (band 0) → 3...4 at the top.
                        yStart: .value("Base", 3 - run.stage.band),
                        yEnd: .value("Top", 4 - run.stage.band)
                    )
                    .foregroundStyle(run.stage.color)
                }
            }
            OutsidePeriodMarks(session: night.session, period: shownPeriod)
            if periodOverride != nil {
                PeriodHandleMarks(period: shownPeriod)
            }
        }
        .chartYScale(domain: 0...4)
        .frame(height: height)
        .accessibilityLabel("Hypnogram")
    }
}
