//
//  NightPagerView.swift
//  SleepVueSync
//
//  Horizontal pager over every synced night, pushed from the home screen.
//  Pages run chronologically (oldest on the left), so a leftward swipe
//  reveals the next, newer night — the Calendar/Health convention. ‹ › in
//  the toolbar step the same way for one-handed use and VoiceOver.
//

import SwiftUI

struct NightPagerView: View {
    @EnvironmentObject private var state: AppState
    @State private var selection: UInt32
    // Adjust-sleep edit state for the current page. While editing the
    // pager shows that one page without the TabView, so a drag on the
    // charts can never turn into a page swipe.
    @State private var editing = false
    @State private var draft: ClosedRange<Date>?

    init(initial: Night) {
        _selection = State(initialValue: initial.header.dateKey)
    }

    /// Oldest first — state.nights is newest-first for the list.
    private var nights: [Night] {
        state.nights.sorted { $0.header.dateKey < $1.header.dateKey }
    }

    private var index: Int? {
        nights.firstIndex { $0.header.dateKey == selection }
    }

    private var current: Night? { index.map { nights[$0] } }
    private var hasOlder: Bool { (index ?? 0) > 0 }
    private var hasNewer: Bool { index.map { $0 < nights.count - 1 } ?? false }

    var body: some View {
        Group {
            if editing, let current {
                NightDetailView(night: current, editing: $editing, draft: $draft)
            } else {
                TabView(selection: $selection) {
                    ForEach(nights, id: \.header.dateKey) { night in
                        NightDetailView(night: night, editing: $editing, draft: $draft)
                            .tag(night.header.dateKey)
                    }
                }
                .tabViewStyle(.page(indexDisplayMode: .never))
            }
        }
        .navigationTitle(current?.displayDate ?? "")
        .navigationBarTitleDisplayMode(.inline)
        .navigationBarBackButtonHidden(editing)
        .toolbar {
            if !editing {
                ToolbarItemGroup(placement: .topBarTrailing) {
                    Button { step(-1) } label: {
                        Image(systemName: "chevron.left")
                    }
                    .disabled(!hasOlder)
                    .accessibilityLabel("Previous night")

                    Button { step(1) } label: {
                        Image(systemName: "chevron.right")
                    }
                    .disabled(!hasNewer)
                    .accessibilityLabel("Next night")
                }
            }
        }
        .onChange(of: selection) {
            editing = false
            draft = nil
        }
    }

    private func step(_ delta: Int) {
        guard let i = index else { return }
        let j = i + delta
        guard nights.indices.contains(j) else { return }
        withAnimation { selection = nights[j].header.dateKey }
    }
}
