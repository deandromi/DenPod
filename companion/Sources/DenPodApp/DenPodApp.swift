// DenPod companion — the window, and the two commands §7.6 and §7.7 start with.
//
// §7.2 draws the seam this file has to respect: **Liquid Glass owns the chrome**
// — window background, sidebar, toolbar, and the sync control — and **the museum
// rules of §5 own the content**. The scene therefore asks macOS for its own
// window style and toolbar style and adds nothing to them. A custom window
// background or a hand-built title bar here would be a second chrome, and the
// platform's glass is the one the owner asked for.
//
// The commands are the actions the window offers with a mouse: Add Music
// (§7.4 — there is no way onto the device except through the app), Refresh
// Device and Sync Now (§7.6 — the connected state is read, never guessed). The
// menu bar scene mirrors the same store and actions in a compact window.

import AppKit
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

@main
public struct DenPodApp: App {
    @State private var store: CompanionStore

    public init() {
        // §5.2's two families travel in the bundle rather than in the OS, so
        // they have to be handed to CoreText before the first `Font.custom` in
        // `DenPodTheme` is resolved. Registration is idempotent and quiet when
        // there is no app bundle, which is the `swift test` case.
        FontRegistrar.registerBundledFonts()
        let store = CompanionStore()
        store.presentFirstInstallIfNeeded()
        _store = State(initialValue: store)
    }

    public var body: some Scene {
        Window("DenPod", id: "main") {
            ContentView()
                .environment(store)
        }
        .windowStyle(.automatic)
        .windowToolbarStyle(.unified)
        .defaultSize(width: 1080, height: 700)
        .commands {
            CommandGroup(after: .newItem) {
                Button("Add Music…") {
                    presentAddMusicPanel()
                }
                .keyboardShortcut("o", modifiers: .command)

                Button("Find") {
                    switchToSearchableSectionIfNeeded()
                    store.searchState.requestFocus()
                }
                .keyboardShortcut("f", modifiers: .command)
            }

            CommandGroup(after: .sidebar) {
                Button("Refresh Device") {
                    Task { @MainActor in
                        await store.refreshFromDevice()
                    }
                }
                .keyboardShortcut("r", modifiers: .command)
                .disabled(store.deviceWizardActive)

                Divider()

                Button("Sync Now") {
                    Task { @MainActor in
                        await store.startSync()
                    }
                }
                .keyboardShortcut("y", modifiers: [.command, .shift])
                .disabled(!store.canStartLibrarySync)

                Button("Cancel Sync") {
                    store.cancelSync()
                }
                .disabled(!store.isSyncing || store.isCancellingSync)
            }

            SimulatorCommands()
        }

        MenuBarExtra("DenPod", systemImage: "internaldrive") {
            MenuBarView()
                .environment(store)
        }
        .menuBarExtraStyle(.window)

        Window("DenPod Simulator", id: "denpod-simulator") {
            DeviceSimulatorView(
                onImportStateImage: { url in
                    await store.importStateLogScrobbles(from: url)
                },
                stagedLibraryLoader: { controller in
                    await controller.loadStagedLibrary(
                        tracks: store.stagedTracks,
                        stagedFiles: store.simulatorStagedFiles,
                        playlists: store.playlists,
                        settings: store.deviceSettings,
                        cachedArtwork: store.cachedArtwork(for:)
                    )
                }
            )
            .environment(store)
        }
        .defaultSize(width: 432, height: 702)
        .windowResizability(.contentSize)
        .windowBackgroundDragBehavior(.enabled)
    }



    private struct SimulatorCommands: Commands {
        @Environment(\.openWindow) private var openWindow

        var body: some Commands {
            CommandGroup(after: .sidebar) {
                Button("Open Device Simulator") {
                    openWindow(id: "denpod-simulator")
                }
                .keyboardShortcut("s", modifiers: [.command, .shift])
            }
        }
    }

    /// Find Everywhere: every searchable section keeps its search field; a
    /// section without one (Playlists, Discover, Settings, Updates) switches
    /// to Tracks before focusing. History keeps its own search field, so ⌘F
    /// focuses it in place rather than yanking the person to Tracks (H8).
    @MainActor
    private func switchToSearchableSectionIfNeeded() {
        switch store.selectedSection {
        case .albums, .artists, .tracks, .podcasts, .audiobooks, .games, .history:
            break
        case .playlists, .discover, .settings, .updatesAndRepair:
            store.selectedSection = .tracks
        }
    }

    /// §7.4's one gate: files are staged through the app, from an audio-only
    /// panel, so "can this be played" is answered before the device sees it.
    ///
    /// The panel is the same shape the library's own Add Audio Files button
    /// opens; keeping the command here rather than in `ContentView` means the
    /// menu works before any detail view has been laid out.
    @MainActor
    private func presentAddMusicPanel() {
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = true
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowedContentTypes = [.audio]
        panel.prompt = "Add Music"
        panel.message = "Choose audio files to stage for the device."

        guard panel.runModal() == .OK else { return }

        let urls = panel.urls
        Task { @MainActor in
            await store.addFiles(urls: urls)
        }
    }
}
