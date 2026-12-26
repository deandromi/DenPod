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
            if !store.isShowingFirstInstall { await store.refreshFromDevice() }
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
                    if let statusBanner {
                        HStack(spacing: 10) {
                            Image(systemName: "info.circle")
                                .foregroundStyle(DenPodTheme.muted)
                                .accessibilityHidden(true)
                            Text(statusBanner)
                                .font(DenPodTheme.infoFont)
                                .foregroundStyle(DenPodTheme.ink)
                                .lineLimit(2)
                            Spacer(minLength: 12)
                            Button("Dismiss") {
                                self.statusBanner = nil
                            }
                            .buttonStyle(.glass)
                            .controlSize(.small)
                        }
                        .padding(.horizontal, 20)
                        .padding(.vertical, 8)
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .background(DenPodTheme.surface)
                        .denPodBlockHairline()
                    }
                }
        }
        .denPodChange(on: statusBanner != nil)
        .navigationSplitViewStyle(.balanced)
        .toolbar { toolbar }
        .sheet(isPresented: $isShowingStorage) {
            StorageBreakdownView()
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

    /// What the connected-device pill says, or nil when nothing is attached.
    ///
    /// A mounted device is §7.6's connected state. A device the USB bus can see
    /// but macOS has not mounted is not the same thing, and the pill says so
    /// instead of disappearing.
    private var deviceStatus: (name: String, color: Color, help: String, isService: Bool)? {
        if let device = store.monitor.connectedDevice {
            if store.isServiceMode {
                let lockText = store.serviceModeReadOnly ? "Read-Only" : "Write Unlocked"
                return ("\(device.name) · Service (\(lockText))",
                        store.serviceModeReadOnly ? DenPodTheme.roomError : DenPodTheme.roomSync,
                        "DenPod Service Mode (\(lockText))",
                        true)
            }
            return (device.name,
                    DenPodTheme.roomSync,
                    "Connected to \(device.name)",
                    false)
        }
        if let attached = store.attachedButUnmounted {
            if attached.isDFU {
                return ("\(attached.name) · DFU/Recovery",
                        DenPodTheme.roomError,
                        "DFU/Recovery mode: no volume mounts in DFU. "
                            + "Open Updates & Repair to flash the bootloader.",
                        true)
            }
            if store.isServiceMode {
                return ("\(attached.name) · Service Mode",
                        DenPodTheme.roomError,
                        "DenPod Service Mode attached over USB",
                        true)
            }
            return (attached.name,
                    DenPodTheme.muted,
                    "\(attached.name) is connected over USB, but its music "
                        + "volume is not mounted",
                    false)
        }
        return nil
    }

    @ToolbarContentBuilder
    private var toolbar: some ToolbarContent {
        ToolbarItem(placement: .principal) {
            if let status = deviceStatus {
                GlassEffectContainer(spacing: 8) {
                    Button {
                        if status.isService {
                            store.selectedSection = .updatesAndRepair
                        }
                    } label: {
                        HStack(spacing: 6) {
                            Circle()
                                .fill(status.color)
                                .frame(width: 7, height: 7)

                            Text(status.name)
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
                Label("Simulator", systemImage: "display")
            }
            .help("Open the interactive DenPod host simulator")

            Button {
                isImporting = true
            } label: {
                Label("Add Files", systemImage: "plus")
            }
            .help("Add audio files")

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
