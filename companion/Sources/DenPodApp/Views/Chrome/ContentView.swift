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
import UniformTypeIdentifiers

public struct ContentView: View {
    @Environment(CompanionStore.self) private var store
    @Environment(\.openWindow) private var openWindow

    @State private var isImporting = false

    public init() {}

    public var body: some View {
        @Bindable var store = store

        NavigationSplitView {
            sidebar(selection: $store.selectedSection)
                .navigationSplitViewColumnWidth(min: 196, ideal: 216, max: 260)
                .safeAreaInset(edge: .bottom, spacing: 0) {
                    SyncControlFooter()
                        .padding(.horizontal, 10)
                        .padding(.bottom, 10)
                }
        } detail: {
            detail
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .background(DenPodTheme.canvas)
        }
        .navigationSplitViewStyle(.balanced)
        .toolbar { toolbar }
        .task {
            store.presentFirstInstallIfNeeded()
            await store.refreshFromDevice()
        }
        .sheet(isPresented: $store.isShowingFirstInstall, onDismiss: {
            store.completeFirstInstallOnboarding()
        }) {
            FirstInstallWizardView(monitor: store.monitor, store: store)
        }
        .fileImporter(
            isPresented: $isImporting,
            allowedContentTypes: [.audio],
            allowsMultipleSelection: true
        ) { result in
            guard case let .success(urls) = result else { return }
            Task { @MainActor in
                await store.addFiles(urls: urls)
            }
        }
    }

    // MARK: - Sidebar

    /// The ten sections in four bands, in the order §4.1 and §7.6 read them:
    /// the library, the spoken word, games, and the device itself.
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
        }
    }
}
