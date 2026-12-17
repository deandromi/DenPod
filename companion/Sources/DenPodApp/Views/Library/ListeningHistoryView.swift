// DenPod companion — your listening history, on your Mac (§2.7, §3.10).
//
// The device already records plays and resume positions (§2.7); the
// companion already imports them (state-log import, `.denpod/scrobbles.json`).
// Until now the only ways to see that history were counts in status messages
// or sending it to a third party. This view is the local third option:
// `CompanionStore.listeningHistory`, aggregated by `ListeningHistory.build`,
// browsed three ways — recently played, play counts, last positions.
//
// Boundaries, restated where a reader of this file needs them:
//   * Nothing here records anything new on the device, and no stats screen
//     exists on the device (§4.1's root is fixed).
//   * Nothing here leaves the Mac. The only exit remains the opt-in
//     scrobble flush in Settings (§3.10 exception 3, §2.4); this view has
//     no upload, export-to-service or auto-sync action of any kind (§7.4).
//   * Times are labelled by their source: a play with a device sequence
//     shows that sequence (the device records order, not clock time); only
//     plays imported as `ScrobbleEntry` values carry the timestamps that
//     were synthesised at import (`StateLogReader.scrobbleEntries`).
//
// The wall follows the same museum rules as the library (§5): white ground,
// hairlines, selection as a mark. Rows are read-only — there is nothing to
// stage, remove or sync from a play.

import SwiftUI
import DenPodCompanion

public struct ListeningHistoryView: View {

    private enum Mode: String, CaseIterable, Identifiable {
        case recent
        case counts
        case resumes

        var id: String { rawValue }

        var title: String {
            switch self {
            case .recent: return "Recently Played"
            case .counts: return "Play Counts"
            case .resumes: return "Last Positions"
            }
        }
    }

    @Environment(CompanionStore.self) private var store

    @State private var mode: Mode = .recent
    @State private var searchText = ""

    public init() {}

    public var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            header

            if store.listeningHistory.isEmpty {
                emptyState
            } else {
                modePicker
                content
                    .denPodArrival(on: mode)
                provenanceNote
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .background(DenPodTheme.canvas)
    }

    // MARK: - Header

    private var header: some View {
        VStack(alignment: .leading, spacing: 0) {
            VStack(alignment: .leading, spacing: 4) {
                Text(SidebarSection.history.title)
                    .font(DenPodTheme.displayFont)
                    .foregroundStyle(DenPodTheme.ink)

                Text(headerSubtitle)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
            .padding(.horizontal, 28)
            .padding(.top, 28)
            .padding(.bottom, 14)

            if !store.listeningHistory.isEmpty {
                searchField
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var headerSubtitle: String {
        let history = store.listeningHistory
        return "\(denPodCountText(history.totalPlayCount, singular: "play")) · "
            + "\(denPodCountText(history.distinctTrackCount, singular: "track")) · "
            + denPodCountText(history.resumes.count, singular: "last position")
    }

    private var searchField: some View {
        HStack(spacing: 8) {
            Image(systemName: "magnifyingglass")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .accessibilityHidden(true)

            TextField("Search history", text: $searchText)
                .textFieldStyle(.plain)
                .font(DenPodTheme.infoFont)
                .accessibilityLabel("Search history")

            if !searchText.isEmpty {
                Button {
                    searchText = ""
                } label: {
                    Image(systemName: "xmark.circle.fill")
                        .foregroundStyle(DenPodTheme.muted)
                }
                .buttonStyle(.plain)
                .accessibilityLabel("Clear search")
                .help("Clear search")
            }
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 7)
        .frame(maxWidth: 420, alignment: .leading)
        .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 8))
        .overlay {
            RoundedRectangle(cornerRadius: 8)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
        .padding(.horizontal, 28)
        .padding(.bottom, 12)
    }

    // MARK: - Mode

    private var modePicker: some View {
        Picker("History", selection: $mode) {
            ForEach(Mode.allCases) { mode in
                Text(mode.title).tag(mode)
            }
        }
        .pickerStyle(.segmented)
        .labelsHidden()
        .accessibilityLabel("History view")
        .frame(maxWidth: 520, alignment: .leading)
        .padding(.horizontal, 28)
        .padding(.top, 14)
        .padding(.bottom, 6)
    }

    @ViewBuilder
    private var content: some View {
        switch mode {
        case .recent:
            if filteredPlays.isEmpty {
                modeEmptyState("No plays match")
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 0) {
                        ForEach(filteredPlays) { play in
                            playRow(play)
                        }
                    }
                    .padding(.top, 8)
                    .padding(.bottom, 24)
                }
            }
        case .counts:
            if filteredCounts.isEmpty {
                modeEmptyState("No tracks match")
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 0) {
                        ForEach(filteredCounts) { entry in
                            countRow(entry)
                        }
                    }
                    .padding(.top, 8)
                    .padding(.bottom, 24)
                }
            }
        case .resumes:
            if filteredResumes.isEmpty {
                modeEmptyState("No last positions match")
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 0) {
                        ForEach(filteredResumes) { resume in
                            resumeRow(resume)
                        }
                    }
                    .padding(.top, 8)
                    .padding(.bottom, 24)
                }
            }
        }
    }

    // MARK: - Rows

    private func playRow(_ play: ListeningHistoryPlay) -> some View {
        row(title: play.title, subtitle: subtitle(artist: play.artist, album: play.album)) {
            Text(playProvenance(play))
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .lineLimit(1)
        }
    }

    private func countRow(_ entry: ListeningHistoryPlayCount) -> some View {
        row(title: entry.title, subtitle: subtitle(artist: entry.artist, album: entry.album)) {
            Text(denPodCountText(entry.count, singular: "play"))
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .lineLimit(1)
        }
    }

    private func resumeRow(_ resume: ListeningHistoryResume) -> some View {
        row(title: resume.title, subtitle: subtitle(artist: resume.artist, album: resume.album)) {
            Text(resumePosition(resume))
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .lineLimit(1)
        }
    }

    private func row<Trailing: View>(
        title: String,
        subtitle: String?,
        @ViewBuilder trailing: () -> Trailing
    ) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                Text(title)
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)

                if let subtitle, !subtitle.isEmpty {
                    Text(subtitle)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }
            }

            Spacer(minLength: 16)

            trailing()
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 7)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    // MARK: - Filtering (Mac-side only; search stages nothing, §7.4)

    private var filteredPlays: [ListeningHistoryPlay] {
        store.listeningHistory.plays.filter { matches(title: $0.title, artist: $0.artist, album: $0.album) }
    }

    private var filteredCounts: [ListeningHistoryPlayCount] {
        store.listeningHistory.playCounts.filter { matches(title: $0.title, artist: $0.artist, album: $0.album) }
    }

    private var filteredResumes: [ListeningHistoryResume] {
        store.listeningHistory.resumes.filter { matches(title: $0.title, artist: $0.artist, album: $0.album) }
    }

    private func matches(title: String, artist: String, album: String?) -> Bool {
        guard !LibrarySearch.tokens(searchText).isEmpty else { return true }
        return LibrarySearch.matches(
            query: searchText,
            haystack: LibrarySearch.haystack(
                title: title, artist: artist, album: album, filename: nil))
    }

    // MARK: - Provenance and positions, labelled by source

    /// Where a play's "when" comes from. A device sequence is the device's
    /// own counter; a timestamp exists only on plays imported as scrobble
    /// entries, and was synthesised at that import — so it is shown as a
    /// date, never dressed as a device-recorded time.
    private func playProvenance(_ play: ListeningHistoryPlay) -> String {
        if let sequence = play.sequence {
            return "Play #\(sequence)"
        }
        if let seconds = play.playedAtUnixSeconds {
            let date = Date(timeIntervalSince1970: TimeInterval(seconds))
            return date.formatted(date: .abbreviated, time: .shortened)
        }
        return ""
    }

    private func resumePosition(_ resume: ListeningHistoryResume) -> String {
        let elapsed = Self.clockText(milliseconds: UInt64(resume.elapsedMS))
        guard let durationMS = resume.durationMS, durationMS > 0 else {
            return "at \(elapsed)"
        }
        return "\(elapsed) of \(Self.clockText(milliseconds: durationMS))"
    }

    /// Milliseconds as `m:ss`, or `h:mm:ss` past the hour. Never rounded to
    /// a vaguer unit than the record carries.
    static func clockText(milliseconds: UInt64) -> String {
        let totalSeconds = milliseconds / 1000
        let hours = totalSeconds / 3600
        let minutes = (totalSeconds % 3600) / 60
        let seconds = totalSeconds % 60
        if hours > 0 {
            return String(format: "%d:%02d:%02d", hours, minutes, seconds)
        }
        return String(format: "%d:%02d", minutes, seconds)
    }

    private func subtitle(artist: String, album: String?) -> String? {
        if !artist.isEmpty, let album, !album.isEmpty {
            return "\(artist) — \(album)"
        }
        if !artist.isEmpty { return artist }
        return album
    }

    // MARK: - Empty and provenance

    private var emptyState: some View {
        VStack(spacing: 18) {
            VinylRoomView(state: .empty, accent: store.accent, size: 96)

            VStack(spacing: 6) {
                Text("No listening history yet")
                    .font(DenPodTheme.headingFont)
                    .foregroundStyle(DenPodTheme.ink)

                Text("History appears here after the companion imports the DenPod's state log, or when a connected device carries imported plays. It stays on this Mac: the only way out is the opt-in scrobble flush in Settings.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .multilineTextAlignment(.center)
                    .frame(maxWidth: 380)
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(40)
    }

    private func modeEmptyState(_ title: String) -> some View {
        VStack(spacing: 6) {
            Text(title)
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Nothing in this part of your history matches the search. Clearing it brings every entry back.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .multilineTextAlignment(.center)
                .frame(maxWidth: 380)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(40)
    }

    /// The counts' limits, stated where the counts are: the device retains
    /// only the last 32 plays in its scrobble ring, stored plays accumulate
    /// until an opt-in flush, and neither source records clock time on the
    /// device. A number without its source is not shown (§14.2's habit,
    /// applied to the Mac window).
    private var provenanceNote: some View {
        Text("Recently played starts from the device's retained history (its last 32 plays) plus plays already imported on this Mac. Play counts cover exactly those plays. Nothing here is uploaded; scrobbling stays opt-in in Settings.")
            .font(DenPodTheme.metaFont)
            .foregroundStyle(DenPodTheme.muted)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(.horizontal, 28)
            .padding(.bottom, 14)
    }
}
