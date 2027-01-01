// DenPod companion — Audio Craft: Mastering Vault (#9) and Intelligent
// Transitions (#8).
//
// Two quiet workshop rooms behind one segmented picker. Nothing here analyses
// audio on view open: reading tags and cached Sonic DNA is safe, while edge
// analysis, envelope reading and transition planning stay behind explicit
// buttons (§7.4).

import Foundation
import SwiftUI
import DenPodCompanion

enum AudioCraftMode: String, CaseIterable, Identifiable, Sendable {
    case masteringVault
    case transitions

    var id: String { rawValue }

    var title: String {
        switch self {
        case .masteringVault: return "Mastering Vault"
        case .transitions: return "Transitions"
        }
    }
}

public struct AudioCraftView: View {
    @Environment(CompanionStore.self) private var store

    private let vaultStore: MasteringVaultStore
    @State private var mode: AudioCraftMode = .masteringVault
    @State private var infos: [ContentHash: DiscoverTrackInfo] = [:]
    @State private var profiles: [ContentHash: SonicDNA] = [:]
    @State private var isLoadingLibrary = true

    public init(vaultStore: MasteringVaultStore = MasteringVaultStore()) {
        self.vaultStore = vaultStore
    }

    public var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            DiscoverModeBar(
                accessibilityLabel: "Audio Craft mode",
                selection: $mode,
                options: AudioCraftMode.allCases,
                title: { $0.title }
            )

            ZStack(alignment: .topLeading) {
                MasteringVaultView(vaultStore: vaultStore,
                                   infos: infos,
                                   profiles: profiles,
                                   isLoadingLibrary: isLoadingLibrary,
                                   isActive: mode == .masteringVault)
                    .discoverTabLayer(active: mode == .masteringVault)

                IntelligentTransitionsView(infos: infos, profiles: profiles,
                                           isLoadingLibrary: isLoadingLibrary,
                                           isActive: mode == .transitions)
                    .discoverTabLayer(active: mode == .transitions)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .background(DenPodTheme.canvas)
        .task(id: "\(store.libraryTracks.count)-\(store.sonicDNAGeneration)") {
            // DJ2: readiness covers both metadata and cached DNA profiles.
            isLoadingLibrary = true
            let tracks = store.libraryTracks
            let root = store.monitor.connectedDevice?.mountURL
            let loaded = await DiscoverLibrary.loadInfos(for: tracks, deviceRoot: root)
            guard !Task.isCancelled else { return }
            infos = loaded

            let cached = await DiscoverLibrary.cachedProfiles(for: tracks, store: store)
            guard !Task.isCancelled else { return }
            profiles = cached
            isLoadingLibrary = false
        }
    }
}
