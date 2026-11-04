//
//  SleepChartStyle.swift
//  SleepVueSync
//
//  Shared x-axis for every chart on the night detail page. Identical time
//  domain + hidden y-axis on all panels ⇒ identical plot rectangles, so
//  events line up vertically across the hypnogram, HR, and movement charts.
//  Hourly gridlines with HH:mm labels.
//

import Charts
import SwiftUI

struct SleepChartXAxis: ViewModifier {
    let domain: ClosedRange<Date>

    func body(content: Content) -> some View {
        content
            .chartXScale(domain: domain)
            .chartYAxis(.hidden)
            .chartXAxis {
                AxisMarks(values: .stride(by: .hour)) { _ in
                    AxisGridLine(stroke: StrokeStyle(lineWidth: 0.5, dash: [3, 3]))
                    // Two-digit 24-hour hours only ("23", "00", "06") — no minutes.
                    AxisValueLabel(
                        format: .dateTime.hour(.twoDigits(amPM: .omitted))
                    )
                }
            }
    }
}

extension View {
    func sleepChartXAxis(_ domain: ClosedRange<Date>) -> some View {
        modifier(SleepChartXAxis(domain: domain))
    }
}

// MARK: - Outside-the-period shading (ADR-0007)

/// The parts of a session outside its sleep period — the whole session
/// when there is none. Charts draw `OutsidePeriodMarks` over their data so
/// the recorded-but-awake time reads as washed out, not as sleep.
func outsidePeriodSpans(session: ClosedRange<Date>, period: ClosedRange<Date>?) -> [ClosedRange<Date>] {
    guard let period else { return [session] }
    var spans: [ClosedRange<Date>] = []
    if period.lowerBound > session.lowerBound { spans.append(session.lowerBound...period.lowerBound) }
    if period.upperBound < session.upperBound { spans.append(period.upperBound...session.upperBound) }
    return spans
}

struct OutsidePeriodMarks: ChartContent {
    let session: ClosedRange<Date>
    let period: ClosedRange<Date>?

    var body: some ChartContent {
        ForEach(outsidePeriodSpans(session: session, period: period), id: \.lowerBound) { span in
            // No y values: the rectangle spans the full plot height.
            RectangleMark(
                xStart: .value("From", span.lowerBound),
                xEnd: .value("To", span.upperBound)
            )
            .foregroundStyle(Color(uiColor: .systemBackground).opacity(0.7))
        }
    }
}

/// Vertical rules at the period bounds, drawn while adjusting.
struct PeriodHandleMarks: ChartContent {
    let period: ClosedRange<Date>?

    var body: some ChartContent {
        if let period {
            RuleMark(x: .value("Sleep start", period.lowerBound))
                .lineStyle(StrokeStyle(lineWidth: 2))
                .foregroundStyle(Color.accentColor)
            RuleMark(x: .value("Sleep end", period.upperBound))
                .lineStyle(StrokeStyle(lineWidth: 2))
                .foregroundStyle(Color.accentColor)
        }
    }
}
