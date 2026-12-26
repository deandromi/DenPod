// DenPod companion — the cover, or the quiet placeholder that stands in for one.
//
// The square has no corner radius, no shadow and no gradient: it is a print on
// a white wall. The image is the file's own art (§7.5); a miss is a miss, not
// an invitation to fetch a different cover. Staged files resolve through the
// store's exact source URL so an import from outside `~/Music` shows its art
// before the first sync.

import SwiftUI
import AppKit
import DenPodCompanion

struct LibraryCoverView: View {
    let track: Track?
    let size: CGFloat

    @Environment(CompanionStore.self) private var store
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var imageKey: ContentHash?
    @State private var image: NSImage?
    @State private var didFinish = false

    private var fetchedCoverByteCount: Int {
        track.flatMap { store.fetchedCovers[$0.contentHash]?.count } ?? 0
    }

    private var sourcePath: String {
        guard let track else { return "" }
        return store.sourceURL(for: track.contentHash)?.path ?? ""
    }

    var body: some View {
        ZStack {
            Rectangle()
                .fill(DenPodTheme.hairline.opacity(0.12))

            if let image, imageKey == track?.contentHash {
                Image(nsImage: image)
                    .resizable()
                    .interpolation(.high)
                    .aspectRatio(contentMode: .fill)
            } else {
                Image(systemName: "music.note")
                    .font(.system(size: max(14, size * 0.22), weight: .regular))
                    .foregroundStyle(DenPodTheme.muted.opacity(didFinish ? 0.55 : 0.3))
            }
        }
        .frame(width: size, height: size)
        .clipped()
        .accessibilityLabel(Text(image == nil ? "No cover art" : "Cover art"))
        .task(id: "\(track?.contentHash.hex ?? ""):\(fetchedCoverByteCount):\(store.isFetchingArtwork):\(sourcePath)") {
            if imageKey != track?.contentHash {
                image = nil
                imageKey = track?.contentHash
            }
            didFinish = false

            guard let track else {
                didFinish = true
                return
            }

            let root = store.monitor.connectedDevice?.mountURL
            let source = store.sourceURL(for: track.contentHash)
            let embedded = await LibraryMedia.artwork(for: track, deviceRoot: root,
                                                     sourceURL: source)
            guard !Task.isCancelled, imageKey == track.contentHash else { return }
            let artwork = embedded ?? (store.fetchedCovers[track.contentHash]
                ?? store.cachedArtwork(for: track.contentHash)).flatMap { NSImage(data: $0) }
            withAnimation(reduceMotion ? nil : .easeOut(duration: 0.18)) {
                image = artwork
            }
            didFinish = true
        }
    }
}
