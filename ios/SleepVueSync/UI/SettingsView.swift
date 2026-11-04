//
//  SettingsView.swift
//  SleepVueSync
//
//  Modal Settings sheet (gear on the home screen): recording window,
//  Apple Health export, watch prune, manual backup, and the BLE debug log. Everything here is
//  configuration or diagnostics — the sync action itself stays on the home
//  screen.
//

import SwiftUI

struct SettingsView: View {
    @EnvironmentObject private var state: AppState
    @Environment(\.dismiss) private var dismiss
    @State private var pickingBackupFolder: ((URL?) -> Void)?
    // Local picker values: an intermediate combination may be out of the
    // 4–16 h range, so only valid windows are handed to AppState.
    @State private var windowStart = Date()
    @State private var windowEnd = Date()
    @State private var windowLoaded = false

    var body: some View {
        NavigationStack {
            Form {
                recordingWindowSection

                Section("Apple Health") {
                    Toggle("Write nights to Apple Health", isOn: Binding(
                        get: { state.healthExportEnabled },
                        set: { state.setHealthExport($0) }
                    ))
                    if !state.healthNote.isEmpty {
                        Text(state.healthNote)
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }

                Section {
                    Toggle("Delete from watch after sync", isOn: Binding(
                        get: { state.pruneAfterSync },
                        set: { state.setPrune($0) }
                    ))
                } header: {
                    Text("Watch")
                } footer: {
                    Text("Archived nights are removed from the watch only after a verified transfer. The watch keeps its own on-device summaries and history.")
                }

                Section {
                    HStack {
                        Image(systemName: state.backupAvailable ? "checkmark.icloud" : "icloud.slash")
                            .foregroundStyle(state.backupAvailable ? Color.accentColor : .secondary)
                            .accessibilityHidden(true)
                        Text(state.backupAvailable ? "Backed up to iCloud Drive" : "Not backed up to iCloud")
                        Spacer()
                    }
                    Button("Export backup…") {
                        pickingBackupFolder = { url in
                            pickingBackupFolder = nil
                            if let url { state.exportBackup(to: url) }
                        }
                    }
                    Button("Import backup…") {
                        pickingBackupFolder = { url in
                            pickingBackupFolder = nil
                            if let url { state.importBackup(from: url) }
                        }
                    }
                    if !state.backupNote.isEmpty {
                        Text(state.backupNote)
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                } header: {
                    Text("Backup")
                } footer: {
                    Text(state.backupAvailable
                         ? "Nights are saved straight into iCloud Drive, so they restore by themselves after a reinstall — there is nothing to press. Deleting a night deletes the backup copy too. Export writes a separate copy to a folder you choose, for keeping nights outside iCloud."
                         : "Sign in to iCloud in Settings to back nights up automatically. Until then they live only on this phone — export writes a copy to a folder you choose, and import restores it.")
                }

                Section {
                    DisclosureGroup("BLE debug log") {
                        if state.client.debugLog.isEmpty {
                            Text("No events yet.")
                                .font(.caption2.monospaced())
                                .foregroundStyle(.secondary)
                        } else {
                            ForEach(Array(state.client.debugLog.enumerated()), id: \.offset) { _, line in
                                Text(line)
                                    .font(.caption2.monospaced())
                                    .frame(maxWidth: .infinity, alignment: .leading)
                                    .textSelection(.enabled)
                            }
                            Button("Clear log", role: .destructive) {
                                state.client.clearDebugLog()
                            }
                            .font(.caption)
                        }
                    }
                } header: {
                    Text("Diagnostics")
                } footer: {
                    Text("Persists across launches, so background syncs leave a trail. Background refresh runs a few times a day at iOS's discretion.")
                }
            }
            .onAppear(perform: loadWindow)
            .navigationTitle("Settings")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done") { dismiss() }
                }
            }
            .sheet(isPresented: Binding(
                get: { pickingBackupFolder != nil },
                set: { if !$0 { pickingBackupFolder = nil } }
            )) {
                if let onPick = pickingBackupFolder {
                    FolderPicker(onPick: onPick)
                        .ignoresSafeArea()
                }
            }
        }
    }

    // MARK: - Recording window

    private var pickedWindow: RecordingWindow {
        RecordingWindow(startMin: Self.minutes(of: windowStart), endMin: Self.minutes(of: windowEnd))
    }

    private var recordingWindowSection: some View {
        let picked = pickedWindow
        return Section {
            DatePicker("Starts", selection: $windowStart, displayedComponents: .hourAndMinute)
            DatePicker("Ends", selection: $windowEnd, displayedComponents: .hourAndMinute)
            if !picked.isValid {
                Text("The window must be 4 to 16 hours long — currently \(minutesText(picked.lengthMin)).")
                    .font(.caption)
                    .foregroundStyle(.red)
            } else if state.windowDirty {
                Text("Sent to the watch on the next sync.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            } else if !state.windowNote.isEmpty {
                Text(state.windowNote)
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
        } header: {
            Text("Recording window")
        } footer: {
            Text("The watch records this span every night, \(RecordingWindow.clockText(state.recordingWindow.startMin))–\(RecordingWindow.clockText(state.recordingWindow.endMin)) (\(minutesText(state.recordingWindow.lengthMin))), and runs on up to 2 h past the end if you're still asleep. It marks the sleep period inside; you can adjust it on each night. Changes apply from the next night.")
        }
        .onChange(of: windowStart) { saveWindowIfValid() }
        .onChange(of: windowEnd) { saveWindowIfValid() }
    }

    private func loadWindow() {
        guard !windowLoaded else { return }
        windowLoaded = true
        windowStart = Self.date(minutes: state.recordingWindow.startMin)
        windowEnd = Self.date(minutes: state.recordingWindow.endMin)
    }

    private func saveWindowIfValid() {
        guard windowLoaded else { return }
        state.setRecordingWindow(pickedWindow)
    }

    private static func minutes(of date: Date) -> Int {
        let c = Calendar.current.dateComponents([.hour, .minute], from: date)
        return (c.hour ?? 0) * 60 + (c.minute ?? 0)
    }

    private static func date(minutes: Int) -> Date {
        Calendar.current.date(bySettingHour: minutes / 60, minute: minutes % 60, second: 0, of: Date()) ?? Date()
    }
}
