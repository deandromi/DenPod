// DenPod companion — §7.2's seam, drawn once.
//
// The window is a native `NavigationSplitView`: macOS 26 draws the sidebar, the
// toolbar and their Liquid Glass, and this file adds exactly one piece of glass
// of its own — the connected-device pill. Nothing here imitates the platform
// with a blur, a material or a gradient.
//
// The detail column is the other half of the seam. It is a plain `#FFFFFF`
// ground with ink `#14120E` and muted `#6E6559`, and it has no cards, shadows,
// rounded boxes or glass: §5's museum rules own the content, and the content
// views the switch below selects are the ones that draw it.

import SwiftUI
import AppKit
import UniformTypeIdentifiers
import DenPodCompanion

public struct ContentView: View {
    @Environment(CompanionStore.self) private var store
    @Environment(\.openWindow) private var openWindow

    @State private var isImporting = false
    @State private var isShowingStorage = false
    @State private var isShowingWatchFolder = false
    @State private var isEjecting = false
    @State private var statusBanner: String?
    @State private var isDropTargeted = false

    public init() {}

    public var body: some View {
        Group {
            if store.isShowingFirstInstall {
                FirstInstallWizardView(monitor: store.monitor, store: store)
            } else {
                libraryWindow
            }
        }
        .task(id: store.isShowingFirstInstall) {
            if !store.isShowingFirstInstall {
                await store.refreshFromDevice()
                // H8: resume a persisted .automatic Watch Folder at launch,
                // without requiring the person to open the sheet first.
                await store.loadWatchFolderState()
            }
        }
    }

    private var libraryWindow: some View {
        @Bindable var store = store

        return NavigationSplitView {
            sidebar(selection: $store.selectedSection)
                .navigationSplitViewColumnWidth(min: 196, ideal: 216, max: 260)
                .safeAreaInset(edge: .bottom, spacing: 0) {
                    SyncControlFooter()
                        .padding(.horizontal, 10)
                        .padding(.bottom, 10)
                }
        } detail: {
            detail
                .denPodArrival(on: store.selectedSection)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .background(DenPodTheme.canvas)
                .safeAreaInset(edge: .top, spacing: 0) {
                    if hasNotices {
                        noticesStrip
                    }
                }
        }
        .denPodChange(on: hasNotices)
        .navigationSplitViewStyle(.balanced)
        .toolbar { toolbar }
        .sheet(isPresented: $isShowingStorage) {
            StorageBreakdownView()
                .environment(store)
        }
        .sheet(isPresented: $isShowingWatchFolder) {
            WatchFolderPanelView()
                .environment(store)
        }
        .fileImporter(
            isPresented: $isImporting,
            allowedContentTypes: [.audio],
            allowsMultipleSelection: true
        ) { result in
            guard case let .success(urls) = result else { return }
            guard !urls.isEmpty else { return }
            statusBanner = nil
            Task { @MainActor in
                await store.addURLs(urls, kind: .music)
            }
        }
        .onDrop(of: [.fileURL], isTargeted: $isDropTargeted) { providers in
            handleDrop(providers)
        }
        .overlay {
            if isDropTargeted {
                dropOverlay
                    .transition(.opacity.combined(with: .scale(scale: 0.985)))
            }
        }
        .denPodChange(on: isDropTargeted)
    }

    private func handleDrop(_ providers: [NSItemProvider]) -> Bool {
        let kind = DenPodLibraryPresentation.importKind(for: store.selectedSection)
        return DenPodDropHandler.importDropped(
            providers: providers,
            kind: kind,
            into: store
        ) { message in
            statusBanner = message
        }
    }

    private var dropOverlay: some View {
        RoundedRectangle(cornerRadius: 12)
            .stroke(store.accent.color,
                    style: StrokeStyle(lineWidth: 2, dash: [7, 5]))
            .padding(10)
            .overlay {
                Text("Drop audio files or folders to add")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .padding(.horizontal, 16)
                    .padding(.vertical, 9)
                    .background(DenPodTheme.surface, in: Capsule())
            }
            .allowsHitTesting(false)
    }

    // MARK: - Visible activity / result / warnings strip

    private var trimmedStatusMessage: String? {
        guard let message = store.statusMessage?
            .trimmingCharacters(in: .whitespacesAndNewlines),
              !message.isEmpty else { return nil }
        return message
    }

    private var trimmedIndexError: String? {
        guard let message = store.indexWriteError?
            .trimmingCharacters(in: .whitespacesAndNewlines),
              !message.isEmpty else { return nil }
        return message
    }

    private var hasNotices: Bool {
        statusBanner != nil || trimmedStatusMessage != nil
            || trimmedIndexError != nil || !store.lyricsWarnings.isEmpty
    }

    @ViewBuilder
    private var noticesStrip: some View {
        VStack(alignment: .leading, spacing: 0) {
            if let statusBanner {
                noticeRow(icon: "info.circle",
                          text: statusBanner,
                          color: DenPodTheme.muted) {
                    self.statusBanner = nil
                }
            }
            if let status = trimmedStatusMessage, status != statusBanner {
                noticeRow(icon: "info.circle",
                          text: status,
                          color: DenPodTheme.muted) {
                    store.statusMessage = nil
                }
            }
            if let error = trimmedIndexError,
               trimmedStatusMessage?.contains(error) != true {
                noticeRow(icon: "exclamationmark.triangle",
                          text: "Device index: \(error)",
                          color: DenPodTheme.roomEmpty) {
                    store.indexWriteError = nil
                }
            }
            if !store.lyricsWarnings.isEmpty {
                noticeRow(icon: "exclamationmark.triangle",
                          text: "Lyrics: \(store.lyricsWarnings.denPodSummary)",
                          color: DenPodTheme.roomEmpty) {
                    store.lyricsWarnings = []
                }
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(DenPodTheme.surface)
        .denPodBlockHairline()
    }

    private func noticeRow(icon: String,
                           text: String,
                           color: Color,
                           onDismiss: (() -> Void)? = nil) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 10) {
            Image(systemName: icon)
                .foregroundStyle(color)
                .accessibilityHidden(true)
            Text(text)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .lineLimit(4)
                .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 12)
            if let onDismiss {
                Button("Dismiss", action: onDismiss)
                    .buttonStyle(.glass)
                    .controlSize(.small)
            }
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 8)
    }

    // MARK: - Sidebar

    /// The eleven sections in five bands, in the order §4.1 and §7.6 read
    /// them: the library, Discover, the spoken word, games, and the device
    /// itself.
    ///
    /// The banding is a property of this view, not of `SidebarSection`: the enum
    /// owns the names and the symbols, and the sidebar owns the order a person
    /// sees. Every case appears exactly once.
    private func sidebar(selection: Binding<SidebarSection>) -> some View {
        List(selection: selection) {
            Section("Library") {
                ForEach(Self.librarySections) { section in
                    Label(section.title, systemImage: section.systemImage)
                        .tag(section)
                }
            }

            Section("Discover") {
                Label(SidebarSection.discover.title,
                      systemImage: SidebarSection.discover.systemImage)
                    .tag(SidebarSection.discover)
            }

            Section("Spoken") {
                ForEach(Self.spokenSections) { section in
                    Label(section.title, systemImage: section.systemImage)
                        .tag(section)
                }
            }

            Section("Games") {
                Label(SidebarSection.games.title,
                      systemImage: SidebarSection.games.systemImage)
                    .tag(SidebarSection.games)
            }

            Section("Device") {
                ForEach(Self.deviceSections) { section in
                    Label(section.title, systemImage: section.systemImage)
                        .tag(section)
                }
            }
        }
        .listStyle(.sidebar)
    }

    private static let librarySections: [SidebarSection] = [
        .albums, .artists, .tracks, .playlists, .history
    ]

    private static let spokenSections: [SidebarSection] = [
        .podcasts, .audiobooks
    ]

    private static let deviceSections: [SidebarSection] = [
        .settings, .updatesAndRepair
    ]

    // MARK: - Detail

    @ViewBuilder
    private var detail: some View {
        switch store.selectedSection {
        case .albums, .artists, .tracks, .playlists, .podcasts, .audiobooks, .games:
            LibraryBrowserView(section: store.selectedSection)
        case .history:
            ListeningHistoryView()
        case .discover:
            DiscoverHubView()
        case .settings:
            DeviceSettingsView()
        case .updatesAndRepair:
            UpdatesAndRepairView()
        }
    }

    // MARK: - Toolbar

    @ToolbarContentBuilder
    private var toolbar: some ToolbarContent {
        ToolbarItem(placement: .principal) {
            let status = store.deviceStatus
            if let pill = status.pillText {
                GlassEffectContainer(spacing: 8) {
                    Button {
                        if status.opensUpdatesAndRepair {
                            store.selectedSection = .updatesAndRepair
                        }
                    } label: {
                        HStack(spacing: 6) {
                            Circle()
                                .fill(status.color)
                                .frame(width: 7, height: 7)

                            Text(pill)
                                .font(DenPodTheme.metaFont)
                                .foregroundStyle(DenPodTheme.ink)
                                .lineLimit(1)
                        }
                        .padding(.horizontal, 12)
                        .padding(.vertical, 6)
                        .glassEffect(.regular.interactive(), in: Capsule())
                    }
                    .buttonStyle(.plain)
                }
                .help(status.help)
                .accessibilityElement(children: .combine)
                .accessibilityLabel(status.help)
            }
        }

        ToolbarItemGroup(placement: .primaryAction) {
            Button {
                openWindow(id: "denpod-simulator")
            } label: {
                Label("Simulator", systemImage: "ipod")
            }
            .help("Open the live iPod simulator (⇧⌘S)")

            Button {
                isImporting = true
            } label: {
                Label("Add Files", systemImage: "plus")
            }
            .help("Add audio files")

            Button {
                isShowingWatchFolder = true
            } label: {
                Label("Watch Folder", systemImage: "folder.badge.plus")
            }
            .help("Watch a Mac folder for new music")

            Button {
                Task { @MainActor in
                    await store.refreshFromDevice()
                }
            } label: {
                Label("Refresh Device", systemImage: "arrow.clockwise")
            }
            .disabled(store.monitor.isScanning)
            .help("Refresh the connected device")

            if store.monitor.connectedDevice?.bsdDisk != nil {
                Button {
                    Task { @MainActor in
                        guard !isEjecting else { return }
                        isEjecting = true
                        defer { isEjecting = false }
                        let message = await store.ejectConnectedDevice()
                        statusBanner = message.isEmpty
                            ? "Ejected the connected DenPod."
                            : message
                    }
                } label: {
                    Label(isEjecting ? "Ejecting…" : "Eject", systemImage: "eject")
                }
                .disabled(isEjecting || store.isSyncing || store.isSyncStarting || store.deviceWizardActive)
                .help("Eject the connected DenPod")
            }

            Button {
                isShowingStorage = true
            } label: {
                Label("Storage", systemImage: "internaldrive")
            }
            .help("Show the connected device's storage breakdown")
        }
    }
}
