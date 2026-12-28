// DenPod companion — Studio & Archive.
//
// The quiet workshop behind Discover: personal liner notes, the mixtape
// studio, permanent library time capsules, offline DenPod Radio programmes,
// and a browser for digital box sets and Musical X-Ray credits. Every room
// writes only to the companion's own local stores; nothing touches the device
// except the explicit playlist actions.

import Foundation
import SwiftUI
import DenPodCompanion

public enum CollectionsStudioSection: String, CaseIterable, Identifiable, Sendable {
    case linerNotes
    case mixtapeStudio
    case timeCapsule
    case radio
    case boxSetsXRay

    public var id: String { rawValue }

    public var title: String {
        switch self {
        case .linerNotes: return "Liner Notes"
        case .mixtapeStudio: return "Mixtape"
        case .timeCapsule: return "Time Capsule"
        case .radio: return "Radio"
        case .boxSetsXRay: return "Box Sets & X-Ray"
        }
    }
}

public struct CollectionsStudioView: View {
    @Environment(CompanionStore.self) private var store

    @State private var section: CollectionsStudioSection = .linerNotes
    @State private var infos: [ContentHash: DiscoverTrackInfo] = [:]
    @State private var isLoadingInfos = true

    public init() {}

    public var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            DiscoverModeBar(
                accessibilityLabel: "Studio and archive section",
                selection: $section,
                options: CollectionsStudioSection.allCases,
                title: { $0.title },
                maxWidth: 760
            )

            ZStack(alignment: .topLeading) {
                LinerNotesStudioView(infos: infos,
                                     isLoadingLibrary: isLoadingInfos)
                    .discoverTabLayer(active: section == .linerNotes)

                MixtapeStudioView(infos: infos,
                                  isLoadingLibrary: isLoadingInfos)
                    .discoverTabLayer(active: section == .mixtapeStudio)

                TimeCapsuleStudioView(infos: infos,
                                      isLoadingLibrary: isLoadingInfos)
                    .discoverTabLayer(active: section == .timeCapsule)

                DenPodRadioView(infos: infos,
                                isLoadingLibrary: isLoadingInfos,
                                isActive: section == .radio)
                    .discoverTabLayer(active: section == .radio)

                BoxSetsXRayView(infos: infos,
                                isLoadingLibrary: isLoadingInfos)
                    .discoverTabLayer(active: section == .boxSetsXRay)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .background(DenPodTheme.canvas)
        .task(id: store.libraryTracks) {
            // DJ2: children must not consume `infos` until metadata is ready.
            isLoadingInfos = true
            let tracks = store.libraryTracks
            let root = store.monitor.connectedDevice?.mountURL
            let loaded = await DiscoverLibrary.loadInfos(for: tracks, deviceRoot: root)
            guard !Task.isCancelled else { return }
            infos = loaded
            isLoadingInfos = false
        }
    }
}
