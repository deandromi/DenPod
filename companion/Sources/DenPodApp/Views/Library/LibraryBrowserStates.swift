// DenPod companion — calm empty, loading, no-results and drop states.
//
// The states share the library's ground and typography; nothing here shouts,
// and no state hides the fact that the library is safe or that a search only
// narrowed what is already on the Mac.

import SwiftUI
import DenPodCompanion

struct LibraryPendingRemovalBanner: View {
    let count: Int
    let onCancel: () -> Void

    var body: some View {
        HStack(spacing: 10) {
            Image(systemName: "trash")
                .foregroundStyle(DenPodTheme.roomEmpty)
                .accessibilityHidden(true)
            Text("\(count) device \(count == 1 ? "item" : "items") scheduled for removal on the next sync.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.ink)

            Spacer(minLength: 12)

            Button("Cancel Pending Removals", action: onCancel)
                .buttonStyle(.glass)
                .controlSize(.small)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 8)
        .background(DenPodTheme.surface)
        .denPodBlockHairline()
    }
}

struct LibraryDropOverlay: View {
    @Environment(CompanionStore.self) private var store

    var body: some View {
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
}

struct LibraryLoadingState: View {
    var body: some View {
        VStack(spacing: 8) {
            Text("Reading library…")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }
}

struct LibraryNoResultsState: View {
    let section: SidebarSection
    let query: String

    var body: some View {
        VStack(spacing: 6) {
            Text("No matches for \u{201C}\(query)\u{201D}")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("No track, artist or album in \(section.title.lowercased()) matches. Search covers titles, artists, albums and file names in the library.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .multilineTextAlignment(.center)
                .frame(maxWidth: 380)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(40)
    }
}

struct LibraryEmptyState: View {
    @Environment(CompanionStore.self) private var store
    let section: SidebarSection
    let supportsAudioImport: Bool
    let onImportFiles: () -> Void
    let onImportFolder: () -> Void

    private var title: String {
        switch section {
        case .albums: return "No albums yet"
        case .artists: return "No artists yet"
        case .tracks: return "No tracks yet"
        case .podcasts: return "No podcasts yet"
        case .audiobooks: return "No audiobooks yet"
        case .playlists: return "No playlists yet"
        case .games: return "No games yet"
        case .settings, .updatesAndRepair, .history, .discover: return "Nothing here"
        }
    }

    private var message: String {
        switch section {
        case .albums:
            return "Add audio files and they will be sorted by artist. Files with no metadata go to Unknown//Unsorted, last."
        case .artists:
            return "Add audio files and they will be grouped by artist. Unknown//Unsorted stays at the end."
        case .tracks:
            return "Add audio files and they will be listed here. Files with no metadata go to Unknown//Unsorted, last."
        case .podcasts:
            return "Add a podcast RSS feed above, import an OPML file, or add audio files as podcasts and they will be kept together."
        case .audiobooks:
            return "Add audio files as audiobooks and they will be kept together."
        case .playlists:
            return "Playlists are kept on the device. The companion does not make a second library."
        case .games:
            return "Games arrive with a device sync."
        case .settings, .updatesAndRepair, .history, .discover:
            return ""
        }
    }

    var body: some View {
        VStack(spacing: 18) {
            VinylRoomView(state: .empty, accent: store.accent, size: 96)

            VStack(spacing: 6) {
                Text(title)
                    .font(DenPodTheme.headingFont)
                    .foregroundStyle(DenPodTheme.ink)

                Text(message)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .multilineTextAlignment(.center)
                    .frame(maxWidth: 380)

                if let guidance = store.attachedDeviceGuidance {
                    Text(guidance)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .multilineTextAlignment(.center)
                        .frame(maxWidth: 420)

                    Button("Open Updates & Repair") {
                        store.selectedSection = .updatesAndRepair
                    }
                    .buttonStyle(.glass)
                }
            }

            if supportsAudioImport {
                HStack(spacing: 10) {
                    Button(action: onImportFiles) {
                        Label("Add Audio Files…", systemImage: "plus")
                            .font(DenPodTheme.infoFont)
                    }
                    .buttonStyle(.glassProminent)
                    .tint(store.accent.color)

                    Button(action: onImportFolder) {
                        Label("Add Folder…", systemImage: "folder.badge.plus")
                            .font(DenPodTheme.infoFont)
                    }
                    .buttonStyle(.glass)
                }
                .padding(.top, 2)
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(40)
    }
}
