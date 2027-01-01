// DenPod companion — the Watch Folder panel.
//
// A calm, flat sheet in the museum's own language: serif heading, hairline
// dividers, generous whitespace, no cards or shadows. The panel chooses a Mac
// folder, switches explicitly between "Manual scan only" and "Watch
// automatically", scans on demand, and imports the inbox into the Mac
// library. The note at the bottom states the §7.4 line in plain words: the
// iPod is never written automatically — syncing stays the person's explicit
// action.

import AppKit
import SwiftUI
import DenPodCompanion

public struct WatchFolderPanelView: View {
    @Environment(CompanionStore.self) private var store

    public init() {}

    public var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            header

            VStack(alignment: .leading, spacing: 20) {
                folderRow
                modeRow
                scanRow
                inboxRow
                if !store.watchRemovedPaths.isEmpty {
                    removedFilesRow
                }
            }
            .padding(.vertical, 20)
            .denPodBlockHairline()

            note
                .padding(.top, 16)
        }
        .padding(28)
        .frame(minWidth: 560, alignment: .leading)
        .background(DenPodTheme.canvas)
        .task {
            await store.loadWatchFolderState()
        }
    }

    // MARK: - header

    private var header: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Library")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            Text("Watch Folder")
                .font(DenPodTheme.displayFont)
                .foregroundStyle(DenPodTheme.ink)
            Text("Discover new music in a folder on this Mac. Nothing here touches the iPod.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(.bottom, 16)
        .denPodBlockHairline()
    }

    // MARK: - rows

    private var folderRow: some View {
        HStack(alignment: .center, spacing: 24) {
            VStack(alignment: .leading, spacing: 3) {
                Text("Folder")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                if let path = store.watchFolderConfig?.folderPath, !path.isEmpty {
                    Text(path)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .textSelection(.enabled)
                        .lineLimit(2)
                } else {
                    Text("No folder chosen yet.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }
            Spacer(minLength: 24)
            Button("Choose Folder…") {
                chooseFolder()
            }
            .buttonStyle(.glass)
        }
    }

    private var modeRow: some View {
        HStack(alignment: .center, spacing: 24) {
            VStack(alignment: .leading, spacing: 3) {
                Text("Discovery")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                Text(modeDetail)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
            Spacer(minLength: 24)
            Picker("Discovery mode", selection: Binding(
                get: { store.watchFolderConfig?.mode ?? .manual },
                set: { mode in
                    Task { @MainActor in await store.setWatchFolderMode(mode) }
                }
            )) {
                ForEach(WatchFolderMode.allCases, id: \.self) { mode in
                    Text(mode.displayName).tag(mode)
                }
            }
            .labelsHidden()
            .pickerStyle(.segmented)
            .frame(width: 300)
            .disabled(store.watchFolderConfig == nil)
        }
    }

    private var modeDetail: String {
        switch store.watchFolderConfig?.mode ?? .manual {
        case .manual:
            return "Scan only when you press Scan Now."
        case .automatic:
            return store.isWatchingFolderAutomatically
                ? "Watching this folder for new music."
                : "Watch automatically — starts when the folder is set."
        }
    }

    private var scanRow: some View {
        HStack(alignment: .center, spacing: 24) {
            VStack(alignment: .leading, spacing: 3) {
                Text("Scan")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                Text(scanDetail)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
            Spacer(minLength: 24)
            Button(store.isScanningWatchFolder ? "Scanning…" : "Scan Now") {
                Task { @MainActor in await store.scanWatchFolderNow() }
            }
            .buttonStyle(.glassProminent)
            .tint(store.accent.color)
            .disabled(store.watchFolderConfig == nil
                      || store.isScanningWatchFolder
                      || store.isImportingWatchInbox)
        }
    }

    private var scanDetail: String {
        if store.isImportingWatchInbox {
            return "Importing tracks into the library…"
        }
        if let status = store.watchFolderStatus, !status.isEmpty {
            var detail = status
            if store.watchIgnoredCount > 0 {
                detail += " \(store.watchIgnoredCount) non-audio file"
                    + (store.watchIgnoredCount == 1 ? " was" : "s were") + " skipped."
            }
            return detail
        }
        if let lastScan = store.watchFolderConfig?.lastScanDate {
            return "Last scanned \(lastScan.formatted(date: .abbreviated, time: .shortened))."
        }
        return "Compares the folder against the last imported scan."
    }

    private var inboxRow: some View {
        HStack(alignment: .center, spacing: 24) {
            VStack(alignment: .leading, spacing: 3) {
                Text("Inbox")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                Text(inboxDetail)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
            Spacer(minLength: 24)
            Button(store.isImportingWatchInbox ? "Importing…" : "Import New Tracks") {
                Task { @MainActor in await store.importWatchFolderInbox() }
            }
            .buttonStyle(.glassProminent)
            .tint(store.accent.color)
            .disabled(store.watchInboxURLs.isEmpty || store.isImportingWatchInbox)
        }
    }

    private var inboxDetail: String {
        if store.isImportingWatchInbox {
            return "Staging tracks in the Mac library…"
        }
        let count = store.watchInboxURLs.count
        guard count > 0 else {
            return "No new tracks waiting."
        }
        return "\(count) new or changed track\(count == 1 ? "" : "s") waiting to be staged in the Mac library."
    }

    /// Shown when a scan found files that were previously imported but have
    /// since been removed from the watched folder. Offers a one-click prune
    /// of staged tracks whose source files no longer exist.
    private var removedFilesRow: some View {
        HStack(alignment: .center, spacing: 24) {
            VStack(alignment: .leading, spacing: 3) {
                Text("Removed Files")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                Text(removedFilesDetail)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
            Spacer(minLength: 24)
            Button("Remove Missing from Library") {
                store.removeMissingFromLibrary()
            }
            .buttonStyle(.glass)
        }
    }

    private var removedFilesDetail: String {
        let count = store.watchRemovedPaths.count
        return "\(count) previously imported file\(count == 1 ? " was" : "s were") removed from this folder."
    }

    // MARK: - the §7.4 note

    private var note: some View {
        HStack(alignment: .top, spacing: 10) {
            Image(systemName: "info.circle")
                .foregroundStyle(DenPodTheme.muted)
                .accessibilityHidden(true)
            Text("The iPod is never written automatically. Importing stages tracks in this Mac's library; getting them onto the iPod is always your explicit sync.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    // MARK: - folder choice

    private func chooseFolder() {
        let panel = NSOpenPanel()
        panel.title = "Choose Watch Folder"
        panel.prompt = "Choose"
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = false
        panel.canCreateDirectories = false
        panel.message = "New audio files in this folder appear in the inbox. The iPod is never written."
        guard panel.runModal() == .OK, let url = panel.url else { return }
        Task { @MainActor in
            await store.setWatchFolder(url)
        }
    }
}
