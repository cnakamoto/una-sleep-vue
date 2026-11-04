//
//  LatestNightCard.swift
//  SleepVueSync
//
//  Compact summary of the Latest night (CONTEXT.md: the synced session
//  with the most recent date — not necessarily last night's, which is why
//  the date is always printed). Hero total, mini hypnogram, key stats.
//

import Charts
import SwiftUI

struct LatestNightCard: View {
    let night: Night

    var body: some View {
        let deep = night.minutes(of: .deep)
        let light = night.minutes(of: .light)
        let deepPct = night.totalMinutes > 0 ? deep * 100 / night.totalMinutes : 0

        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .firstTextBaseline) {
                Text(night.hasPeriod ? minutesText(night.totalMinutes) : "No sleep")
                    .font(.system(.largeTitle, design: .rounded).weight(.semibold))
                Spacer()
                VStack(alignment: .trailing, spacing: 2) {
                    Text(night.displayDate)
                        .font(.subheadline.weight(.medium))
                    Text(periodText(night))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
            }

            // Mini hypnogram: same colours/bands as the detail page, but no
            // axes — the card is a glance, the detail page has the labels.
            // Spans the whole session, outside-the-period time washed out.
            HypnogramView(night: night, height: 56)
                .chartXScale(domain: night.session)
                .chartXAxis(.hidden)
                .chartYAxis(.hidden)
                .clipShape(RoundedRectangle(cornerRadius: 6))

            if night.hasPeriod {
                HStack(spacing: 16) {
                    stat("Deep", "\(minutesText(deep)) · \(deepPct)%", color: SleepStage.deep.color)
                    stat("Light", minutesText(light), color: SleepStage.light.color)
                    stat("HR", "\(night.hrMin)–\(night.hrMax)", color: .secondary)
                    Spacer()
                }
                .font(.caption)
            }

            NightFlagBadges(flags: night.header.flags, adjusted: night.isAdjusted)
        }
        .padding(.vertical, 6)
        .accessibilityElement(children: .combine)
    }

    private func stat(_ label: String, _ value: String, color: Color) -> some View {
        HStack(spacing: 4) {
            Circle().fill(color).frame(width: 8, height: 8)
            Text(label).foregroundStyle(.secondary)
            Text(value).fontWeight(.medium)
        }
    }
}

/// Capsule badges for a session's flags; renders nothing when there are none.
/// Shared by the Latest night card and the detail header.
struct NightFlagBadges: View {
    let flags: NightFlags
    /// The user moved the sleep period (ADR-0007).
    var adjusted = false
    /// Keep the row's height even with no flags, so content below sits at
    /// the same y on every night (the detail pager swipes between pages).
    var reservesRow = false

    var body: some View {
        if !flags.isEmpty || adjusted {
            HStack(spacing: 8) {
                if adjusted { badge("Adjusted") }
                if flags.contains(.manual) { badge("Manual") }
                if flags.contains(.autoWake) { badge("Auto-wake") }
                if flags.contains(.overrunCap) { badge("Ran 2 h over") }
                if flags.contains(.interrupted) { badge("Interrupted") }
                if flags.contains(.unwornAbort) { badge("Watch removed") }
                if flags.contains(.batteryAbort) { badge("Low battery") }
            }
        } else if reservesRow {
            badge(" ").hidden()
        }
    }

    private func badge(_ text: String) -> some View {
        Text(text)
            .font(.caption2.weight(.medium))
            .padding(.horizontal, 8)
            .padding(.vertical, 3)
            .background(Color.secondary.opacity(0.2))
            .clipShape(Capsule())
    }
}

/// "23:14 → 06:52" for the period, or the recorded span when there is none.
func periodText(_ night: Night) -> String {
    if let p = night.period {
        return "\(timeText(p.lowerBound)) → \(timeText(p.upperBound))"
    }
    return "Recorded \(timeText(night.session.lowerBound)) → \(timeText(night.session.upperBound))"
}
