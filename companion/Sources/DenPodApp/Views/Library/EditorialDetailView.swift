// DenPod companion — one object, read.
//
// §5.1: the detail page is the museum wall at reading distance. The cover is
// the only saturated colour, the ground stays #FFFFFF, and nothing is drawn as
// a card. §5.7 reserved a body style for credits, release notes and biography;
// that space is here, empty until a person asks for it.
//
// §7.4 is the other half of the editorial button: it fetches text about the
// music and never becomes a recommendation, a "more like this" or a store. The
// view takes a provider rather than reaching for one, so a build with no
// metadata database is a build where the button says so honestly.

import Foundation
import SwiftUI
import DenPodCompanion

// MARK: - What was chosen

/// One item the library can open.
///
/// A track is one row; an album and an artist are groups of rows that share a
/// page. The selection carries the tracks themselves, so the detail view can
/// show the object without asking the store for a second copy of the library.
public enum LibrarySelection: Hashable, Sendable {
    case track(Track)
    case album(title: String, artist: String, tracks: [Track])
    case artist(name: String, tracks: [Track])

    public var tracks: [Track] {
        switch self {
        case .track(let track):
            return [track]
        case .album(_, _, let tracks):
            return tracks
        case .artist(_, let tracks):
            return tracks
        }
    }

    public var primaryTrack: Track? { tracks.first }

    public var kindLabel: String {
        switch self {
        case .track: return "Track"
        case .album: return "Album"
        case .artist: return "Artist"
        }
    }

    public var isArtist: Bool {
        if case .artist = self { return true }
        return false
    }

    /// §7.5's place, spelled exactly as the document spells it.
    public var isUnsortedPlace: Bool {
        switch self {
        case .track:
            return false
        case .album(let title, _, _):
            return title == unsortedFolder
        case .artist(let name, _):
            return name == unsortedFolder
        }
    }
}

// MARK: - The detail page

/// A track, album or artist at reading distance.
///
/// The cover comes from the file's own metadata first (§7.5); the placeholder
/// is only for a file that has no art. The title is serif, the information is
/// sans, and the editorial block is §5.7's reserved body style — clamped so a
/// long note can never push the music off the page.
public struct EditorialDetailView: View {
    public let selection: LibrarySelection

    @Environment(CompanionStore.self) private var store

    @State private var loadedFacts: [ContentHash: TrackFacts] = [:]
    @State private var editorialState: EditorialState = .reserved
    @State private var isEditorialExpanded = false
    @State private var isFetchingCover = false
    @State private var coverStatusMessage: String?
    @State private var lyricsStatusMessage: String?
    @State private var sonicDNAProfile: SonicDNA?
    @State private var isAnalysingSonicDNA = false
    @State private var similarTracks: [(track: Track, similarityPercent: UInt8)] = []
    @State private var isFindingSimilar = false
    @State private var sonicDNAStatusMessage: String?
    @State private var personalLinerNoteStory = ""
    @State private var personalLinerNoteAcquiredAt = ""
    @State private var personalLinerNoteIntroducedBy = ""
    @State private var personalLinerNoteStatusMessage: String?

    private let notesProvider: (@Sendable (LibrarySelection) async -> String?)?
    private let onRemove: (@MainActor () -> Void)?

    /// - Parameters:
    ///   - selection: the track, album or artist to show.
    ///   - notesProvider: the on-request source of credits, release notes or a
    ///     biography. `nil` means this build has no metadata database, and the
    ///     button says nothing was found rather than inventing text.
    ///   - onRemove: closes the page after the staged copy is removed.
    public init(
        selection: LibrarySelection,
        notesProvider: (@Sendable (LibrarySelection) async -> String?)? = nil,
        onRemove: (@MainActor () -> Void)? = nil
    ) {
        self.selection = selection
        self.notesProvider = notesProvider
        self.onRemove = onRemove
    }

    public var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                header

                if selection.tracks.count > 1 {
                    trackList
                }

                if selection.primaryTrack != nil {
                    sonicDNASection
                }

                if personalLinerNoteSubject != nil {
                    personalLinerNoteSection
                }

                editorial
            }
        }
        .background(DenPodTheme.canvas)
        .task(id: selection) {
            await load()
        }
    }

    // MARK: Header

    private var header: some View {
        VStack(alignment: .leading, spacing: 20) {
            LibraryCoverView(track: selection.primaryTrack, size: 220)

            VStack(alignment: .leading, spacing: 8) {
                Text(selection.kindLabel)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                Text(displayTitle)
                    .font(DenPodTheme.headingFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)

                if isUnsorted {
                    Text("Files with no metadata")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)

                    if displayTitle != unsortedFolder {
                        Text(unsortedFolder)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                } else {
                    if let artist = displayArtist, !artist.isEmpty {
                        Text(artist)
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.ink)
                    }

                    if let album = displayAlbum, !album.isEmpty, album != displayTitle {
                        Text(album)
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                }

                if let formatLine {
                    Text(formatLine)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }

                if let countLine {
                    Text(countLine)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }

                HStack(spacing: 12) {
                    Button(removalLabel) {
                        removeSelection()
                    }
                    .buttonStyle(.plain)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                    if hasScheduledRemoval {
                        Text("Removal scheduled for next sync")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.roomEmpty)

                        Button("Cancel Pending Removals") {
                            store.cancelPendingDeviceRemovals()
                        }
                        .buttonStyle(.glass)
                        .controlSize(.small)
                    }
                }
                .padding(.top, 4)
            }
        }
        .padding(.horizontal, 32)
        .padding(.top, 32)
        .padding(.bottom, 26)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var displayTitle: String {
        switch selection {
        case .album(let title, _, _):
            return title
        case .artist(let name, _):
            return name
        case .track(let track):
            return primaryFacts?.metadata.title ?? denPodDisplayFilename(track)
        }
    }

    private var displayArtist: String? {
        switch selection {
        case .album(_, let artist, _):
            return artist
        case .artist:
            return nil
        case .track:
            guard let metadata = primaryFacts?.metadata, !metadata.isEmpty else { return nil }
            return metadata.artist ?? "Unknown Artist"
        }
    }

    private var displayAlbum: String? {
        switch selection {
        case .album, .artist:
            return nil
        case .track:
            guard let metadata = primaryFacts?.metadata, !metadata.isEmpty else { return nil }
            return metadata.album
        }
    }

    private var isUnsorted: Bool {
        if selection.isUnsortedPlace { return true }
        if case .track = selection, let metadata = primaryFacts?.metadata {
            return metadata.isEmpty
        }
        return false
    }

    private var primaryFacts: TrackFacts? {
        guard let track = selection.primaryTrack else { return nil }
        return loadedFacts[track.contentHash]
    }

    private var formatLine: String? {
        if selection.tracks.count > 1 {
            return denPodAlbumFormatLine(
                for: selection.tracks,
                facts: loadedFacts,
                showFormat: store.showFormatAndBitrate
            )
        }

        guard store.showFormatAndBitrate,
              let track = selection.primaryTrack,
              let facts = loadedFacts[track.contentHash] else {
            return nil
        }

        return denPodFormatLine(for: track, bitrateKbps: facts.bitrateKbps)
    }

    private var countLine: String? {
        switch selection {
        case .track:
            return nil
        case .album(_, _, let tracks):
            return denPodCountText(tracks.count, singular: "track")
        case .artist(_, let tracks):
            let albums = Set(tracks.compactMap {
                loadedFacts[$0.contentHash]?.metadata.album
            }).count

            var parts: [String] = []
            if albums > 0 {
                parts.append(denPodCountText(albums, singular: "album"))
            }
            parts.append(denPodCountText(tracks.count, singular: "track"))
            return parts.joined(separator: " · ")
        }
    }

    private var removalLabel: String {
        DenPodLibraryPresentation.removalLabel(for: selection) {
            store.isStaged($0)
        }
    }

    private var hasScheduledRemoval: Bool {
        let pending = store.pendingDeviceRemovalPaths
        guard !pending.isEmpty else { return false }
        return selection.tracks.contains {
            DenPodLibraryPresentation.isRemovalScheduled($0, pendingPaths: pending)
        }
    }

    // MARK: Tracks

    private var trackList: some View {
        VStack(alignment: .leading, spacing: 0) {
            Text("Tracks")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)
                .padding(.bottom, 10)

            ForEach(selection.tracks, id: \.contentHash) { track in
                trackRow(track)
            }
        }
        .padding(.horizontal, 32)
        .padding(.vertical, 22)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func trackRow(_ track: Track) -> some View {
        let facts = loadedFacts[track.contentHash]
        let metadata = facts?.metadata

        return HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text(metadata?.title ?? denPodDisplayFilename(track))
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)
                .lineLimit(1)

            if selection.isArtist, let album = metadata?.album, !album.isEmpty {
                Text(album)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
            }

            Spacer(minLength: 16)

            if store.showFormatAndBitrate, let facts {
                Text(denPodFormatLine(for: track, bitrateKbps: facts.bitrateKbps))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
            }
        }
        .padding(.vertical, 6)
    }

    // MARK: Sonic DNA

    /// The Sonic DNA section: a local acoustic fingerprint shown as an
    /// eight-band visual with plain-language descriptors, plus "Find
    /// Similar" when enough profiles exist. Everything is offline and
    /// user-initiated (§7.4).
    private var sonicDNASection: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Sonic DNA")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            if let profile = sonicDNAProfile {
                sonicDNAContent(profile)
            } else {
                Text("Local acoustic fingerprint — timbre, tempo, energy and dynamics, completely offline.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)

                HStack(spacing: 10) {
                    Button {
                        analyseSonicDNA()
                    } label: {
                        HStack(spacing: 6) {
                            if isAnalysingSonicDNA {
                                ProgressView().controlSize(.small)
                            }
                            Text(isAnalysingSonicDNA ? "Analysing…" : "Analyse Sonic DNA")
                                .font(DenPodTheme.infoFont)
                        }
                    }
                    .buttonStyle(.glass)
                    .disabled(isAnalysingSonicDNA)

                    if store.libraryTracks.count > 1 {
                        Button {
                            analyseLibrarySonicDNA()
                        } label: {
                            Text("Analyse Library")
                                .font(DenPodTheme.infoFont)
                        }
                        .buttonStyle(.glass)
                        .disabled(isAnalysingSonicDNA)
                        .help("Analyse every track so Find Similar has neighbours to compare")
                    }
                }
            }

            if let sonicDNAStatusMessage {
                Text(sonicDNAStatusMessage)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.horizontal, 32)
        .padding(.vertical, 26)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    @ViewBuilder
    private func sonicDNAContent(_ profile: SonicDNA) -> some View {
        // Eight-band frequency visual.
        VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .bottom, spacing: 4) {
                ForEach(Array(profile.bands.enumerated()), id: \.offset) { index, band in
                    VStack(spacing: 2) {
                        Rectangle()
                            .fill(DenPodTheme.ink)
                            .frame(width: 22,
                                   height: max(2, CGFloat(band) / 255 * 64))
                        Text(SonicDNA.bandLabels[index])
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                }
            }

            // Tempo and plain-language badges.
            HStack(spacing: 16) {
                Text(profile.bpm > 0 ? "\(profile.bpm) BPM" : "Free")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)

                Text(profile.energyLabel)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Text(profile.dynamicsLabel)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Text(profile.pulseLabel)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        }

        HStack(spacing: 10) {
            Button {
                findSimilar()
            } label: {
                HStack(spacing: 6) {
                    if isFindingSimilar {
                        ProgressView().controlSize(.small)
                    }
                    Text(isFindingSimilar ? "Finding…" : "Find Similar")
                        .font(DenPodTheme.infoFont)
                }
            }
            .buttonStyle(.glass)
            .disabled(isFindingSimilar)
        }

        if !similarTracks.isEmpty {
            VStack(alignment: .leading, spacing: 4) {
                ForEach(Array(similarTracks.enumerated()), id: \.offset) { _, entry in
                    HStack(spacing: 8) {
                        Text("\(entry.similarityPercent)%")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .frame(width: 40, alignment: .trailing)
                        Text(denPodDisplayFilename(entry.track))
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.ink)
                            .lineLimit(1)
                    }
                }

                Button {
                    saveSimilarAsPlaylist()
                } label: {
                    Text("Save as Playlist")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .padding(.top, 4)
            }
        }
    }

    private func analyseSonicDNA() {
        guard let track = selection.primaryTrack, !isAnalysingSonicDNA else { return }
        isAnalysingSonicDNA = true
        sonicDNAStatusMessage = nil
        Task { @MainActor in
            defer { isAnalysingSonicDNA = false }
            let results = await store.analyseSonicDNA(for: [track])
            if let profile = results.values.first {
                sonicDNAProfile = profile
            } else {
                sonicDNAStatusMessage = "Sonic DNA could not be analysed for this track."
            }
        }
    }

    private func analyseLibrarySonicDNA() {
        guard !isAnalysingSonicDNA else { return }
        isAnalysingSonicDNA = true
        sonicDNAStatusMessage = nil
        let tracks = store.libraryTracks
        Task { @MainActor in
            defer { isAnalysingSonicDNA = false }
            let results = await store.analyseSonicDNA(for: tracks)
            if let track = selection.primaryTrack {
                sonicDNAProfile = await store.sonicDNA(for: track)
            }
            sonicDNAStatusMessage = "Analysed \(results.count) of \(tracks.count) tracks."
        }
    }

    private func findSimilar() {
        guard let track = selection.primaryTrack, !isFindingSimilar else { return }
        isFindingSimilar = true
        sonicDNAStatusMessage = nil
        Task { @MainActor in
            defer { isFindingSimilar = false }
            let matches = await store.findSimilarTracks(to: track)
            similarTracks = matches
            if matches.isEmpty {
                sonicDNAStatusMessage = "No similar tracks found. Analyse more of the library first."
            }
        }
    }

    private func saveSimilarAsPlaylist() {
        guard let track = selection.primaryTrack else { return }
        let title = primaryFacts?.metadata.title ?? denPodDisplayFilename(track)
        let name = "Similar to \(title)"
        let tracks = similarTracks.map(\.track)
        store.createSimilarPlaylist(name: name, tracks: tracks)
        sonicDNAStatusMessage = "Saved \"\(name)\" with \(tracks.count) tracks."
    }

    // MARK: Personal Liner Note

    /// The permanent note's subject: the inspected track by content hash, or
    /// the inspected album by its artist and title. An artist page has no
    /// personal note subject, so the section stays off it.
    private var personalLinerNoteSubject: LinerNoteSubject? {
        switch selection {
        case .track(let track):
            return .track(contentHashHex: track.contentHash.hex)
        case .album(let title, let artist, _):
            return .album(artist: artist, title: title)
        case .artist:
            return nil
        }
    }

    private var personalLinerNoteSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Personal Liner Note")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("A small, permanent story attached to this selection. Personal notes are never evicted and sync to the iPod.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            VStack(alignment: .leading, spacing: 4) {
                Text("Story")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                TextField("Where does it come from? Why does it matter?",
                          text: $personalLinerNoteStory, axis: .vertical)
                    .textFieldStyle(.plain)
                    .font(DenPodTheme.bodySerifFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(3...10)
                    .padding(10)
                    .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 8))
                    .overlay {
                        RoundedRectangle(cornerRadius: 8)
                            .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
                    }
            }

            HStack(alignment: .top, spacing: 16) {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Acquired")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    TextField("Record shop, year…", text: $personalLinerNoteAcquiredAt)
                        .discoverInputField()
                        .frame(maxWidth: 240)
                }

                VStack(alignment: .leading, spacing: 4) {
                    Text("Introduced by")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    TextField("Who shared it?", text: $personalLinerNoteIntroducedBy)
                        .discoverInputField()
                        .frame(maxWidth: 240)
                }
            }

            HStack(spacing: 10) {
                Button {
                    savePersonalLinerNote()
                } label: {
                    Text("Save Liner Note")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(personalLinerNoteSubject == nil)
            }

            if let personalLinerNoteStatusMessage {
                Text(personalLinerNoteStatusMessage)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.horizontal, 32)
        .padding(.vertical, 26)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func savePersonalLinerNote() {
        guard let subject = personalLinerNoteSubject else { return }
        let story = personalLinerNoteStory
            .trimmingCharacters(in: .whitespacesAndNewlines)
        guard !story.isEmpty else {
            personalLinerNoteStatusMessage = "Write a story before saving."
            return
        }
        let acquiredAt = personalLinerNoteAcquiredAt
            .trimmingCharacters(in: .whitespacesAndNewlines)
        let introducedBy = personalLinerNoteIntroducedBy
            .trimmingCharacters(in: .whitespacesAndNewlines)
        let note = PersonalLinerNote(
            subject: subject,
            story: story,
            acquiredAt: acquiredAt.isEmpty ? nil : acquiredAt,
            introducedBy: introducedBy.isEmpty ? nil : introducedBy)
        do {
            try store.personalLinerNotesStore.save(note)
            if let mount = store.monitor.connectedDevice?.mountURL {
                let synced = store.syncPersonalLinerNotes(
                    to: mount, store: store.personalLinerNotesStore)
                personalLinerNoteStatusMessage = synced > 0
                    ? "Saved. Personal liner note synced to the iPod."
                    : "Saved. Personal liner note will sync on the next device sync."
            } else {
                personalLinerNoteStatusMessage = "Saved. Personal notes are permanent and sync to the iPod when connected."
            }
        } catch {
            personalLinerNoteStatusMessage = "Could not save the note: \(error.localizedDescription)"
        }
    }

    // MARK: Editorial

    private var editorial: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Editorial")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Credits, release notes and biography.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            editorialBody

            HStack(spacing: 10) {
                Button {
                    fetchEditorialNotes()
                } label: {
                    Text(editorialState == .fetching ? "Fetching…" : "Look Up Metadata")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(editorialState == .fetching)

                Button {
                    fetchCoverArt()
                } label: {
                    Text(isFetchingCover ? "Fetching Cover…" : "Fetch Cover Art")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(isFetchingCover || selection.isUnsortedPlace)

                Button {
                    fetchLyrics()
                } label: {
                    HStack(spacing: 6) {
                        if store.isFetchingLyrics {
                            ProgressView()
                                .controlSize(.small)
                        }
                        Text(store.isFetchingLyrics ? "Fetching Lyrics…" : "Fetch Lyrics")
                            .font(DenPodTheme.infoFont)
                    }
                }
                .buttonStyle(.glass)
                .disabled(store.isFetchingLyrics || selection.tracks.isEmpty)
                .help("Look up timed lyrics for this selection")
            }

            if let coverStatusMessage {
                Text(coverStatusMessage)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if let lyricsStatusMessage {
                Text(lyricsStatusMessage)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.horizontal, 32)
        .padding(.vertical, 26)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    @ViewBuilder
    private var editorialBody: some View {
        switch editorialState {
        case .reserved:
            Text("This space is reserved. Fetch editorial notes to fill it; nothing is fetched automatically.")
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)

        case .fetching:
            Text("Looking for editorial notes…")
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)

        case .loaded(let text):
            VStack(alignment: .leading, spacing: 8) {
                Text(text)
                    .font(DenPodTheme.bodySerifFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineSpacing(4)
                    .lineLimit(isEditorialExpanded ? nil : 12)
                    .denPodChange(on: isEditorialExpanded)

                if !isEditorialExpanded {
                    Button("Show More") {
                        isEditorialExpanded = true
                    }
                    .buttonStyle(.plain)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                }
            }

        case .unavailable(let reason):
            Text(reason)
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)
        }
    }

    // MARK: Reading and acting

    private var editorialCacheKey: String {
        switch selection {
        case .album(let title, let artist, _):
            return "album::\(artist)::\(title)"
        case .artist(let name, _):
            return "artist::\(name)"
        case .track(let track):
            return "track::\(track.contentHash.hex)"
        }
    }

    @MainActor
    private func load() async {
        let cacheKey = editorialCacheKey
        if let cachedText = store.editorialCache.loadEditorial(key: cacheKey),
           !cachedText.isEmpty {
            editorialState = .loaded(cachedText)
        } else {
            editorialState = .reserved
        }
        isEditorialExpanded = false
        isFetchingCover = false
        coverStatusMessage = nil
        lyricsStatusMessage = nil
        sonicDNAProfile = nil
        similarTracks = []
        sonicDNAStatusMessage = nil
        personalLinerNoteStatusMessage = nil
        if let subject = personalLinerNoteSubject,
           let note = store.personalLinerNotesStore.load(for: subject) {
            personalLinerNoteStory = note.story
            personalLinerNoteAcquiredAt = note.acquiredAt ?? ""
            personalLinerNoteIntroducedBy = note.introducedBy ?? ""
        } else {
            personalLinerNoteStory = ""
            personalLinerNoteAcquiredAt = ""
            personalLinerNoteIntroducedBy = ""
        }

        for track in selection.tracks where store.fetchedCovers[track.contentHash] == nil {
            if let cached = store.cachedArtwork(for: track.contentHash) {
                store.fetchedCovers[track.contentHash] = cached
            }
        }
        if let cachedCover = store.editorialCache.loadCoverData(forKey: cacheKey) {
            for track in selection.tracks where store.fetchedCovers[track.contentHash] == nil {
                store.fetchedCovers[track.contentHash] = cachedCover
            }
        }

        let root = store.monitor.connectedDevice?.mountURL
        let facts = await LibraryMedia.allFacts(for: selection.tracks, deviceRoot: root)

        if Task.isCancelled { return }
        loadedFacts.merge(facts) { _, new in new }

        // Load any cached Sonic DNA profile for the primary track.
        if let track = selection.primaryTrack {
            sonicDNAProfile = await store.sonicDNA(for: track)
        }
    }

    private func fetchEditorialNotes() {
        guard editorialState != .fetching else { return }
        editorialState = .fetching

        let requested = selection
        let cacheKey = editorialCacheKey
        let provider = notesProvider
        let lookupEnabled = store.metadataLookupEnabled
        let artistQuery = displayArtist ?? ""
        let titleQuery = displayTitle

        Task {
            if let provider {
                let text = await provider(requested)
                guard requested == selection else { return }
                let trimmed = text?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                if !trimmed.isEmpty {
                    try? store.editorialCache.saveEditorial(trimmed, forKey: cacheKey)
                    editorialState = .loaded(trimmed)
                } else {
                    editorialState = .unavailable("No editorial notes were found for this release.")
                }
                return
            }

            guard lookupEnabled else {
                guard requested == selection else { return }
                editorialState = .unavailable("Online metadata lookup is turned off in Settings.")
                return
            }

            let client = MetadataLookupClient(isEnabled: true)
            do {
                let summary = try await client.fetchWikipediaSummary(title: titleQuery)
                guard requested == selection else { return }
                let text = summary.extract.trimmingCharacters(in: .whitespacesAndNewlines)
                if !text.isEmpty {
                    try? store.editorialCache.saveEditorial(text, forKey: cacheKey)
                    editorialState = .loaded(text)
                } else {
                    editorialState = .unavailable("No online notes were found for this item.")
                }
            } catch {
                if !artistQuery.isEmpty,
                   let releases = try? await client.searchRelease(artist: artistQuery, album: titleQuery),
                   let first = releases.first {
                    guard requested == selection else { return }
                    let datePart = first.date.map { " (\($0))" } ?? ""
                    let text = "MusicBrainz release: \(first.title)\(datePart) by \(first.artist)."
                    try? store.editorialCache.saveEditorial(text, forKey: cacheKey)
                    editorialState = .loaded(text)
                } else {
                    guard requested == selection else { return }
                    editorialState = .unavailable("No online notes were found for this item.")
                }
            }
        }
    }

    private func fetchCoverArt() {
        guard !isFetchingCover else { return }
        guard store.metadataLookupEnabled else {
            coverStatusMessage = "Online metadata lookup is turned off in Settings."
            return
        }

        let requested = selection
        let cacheKey = editorialCacheKey
        let artistQuery: String
        let albumQuery: String
        switch selection {
        case .album(let title, let artist, _):
            artistQuery = artist
            albumQuery = title
        case .artist(let name, _):
            artistQuery = name
            albumQuery = primaryFacts?.metadata.album ?? ""
        case .track:
            artistQuery = displayArtist ?? ""
            albumQuery = displayAlbum ?? displayTitle
        }

        guard !albumQuery.isEmpty || !artistQuery.isEmpty else {
            coverStatusMessage = "Not enough metadata to search for cover art."
            return
        }

        isFetchingCover = true
        coverStatusMessage = nil

        Task {
            defer {
                if requested == selection {
                    isFetchingCover = false
                }
            }

            let client = MetadataLookupClient(isEnabled: true)
            do {
                let releases = try await client.searchRelease(artist: artistQuery, album: albumQuery)
                guard requested == selection else { return }
                guard let release = releases.first(where: { $0.coverArtURL != nil }) ?? releases.first else {
                    coverStatusMessage = "No matching release was found for cover art."
                    return
                }

                if let coverURL = release.coverArtURL {
                    _ = try await store.editorialCache.fetchAndCacheCover(from: coverURL, forKey: cacheKey)
                    if let cached = store.editorialCache.loadCoverData(forKey: cacheKey) {
                        guard requested == selection else { return }
                        try store.cacheFetchedCover(cached, for: requested.tracks, cacheKey: cacheKey)
                        coverStatusMessage = "Cover art fetched and cached for \(release.title)."
                        return
                    }
                }

                let data = try await client.fetchFrontCoverArt(releaseMBID: release.releaseMBID)
                guard requested == selection else { return }
                try store.cacheFetchedCover(data, for: requested.tracks, cacheKey: cacheKey)
                coverStatusMessage = "Cover art fetched and cached for \(release.title)."
            } catch {
                guard requested == selection else { return }
                coverStatusMessage = error.localizedDescription
            }
        }
    }

    private func fetchLyrics() {
        guard !store.isFetchingLyrics else { return }
        let requested = selection
        lyricsStatusMessage = nil
        Task { @MainActor in
            let count = await store.fetchLyrics(for: requested.tracks)
            guard requested == selection else { return }
            if count > 0 {
                lyricsStatusMessage = "Fetched lyrics for \(count) track\(count == 1 ? "" : "s")."
            } else if let status = store.statusMessage, !status.isEmpty {
                lyricsStatusMessage = status
            } else {
                lyricsStatusMessage = "No lyrics were found for this selection."
            }
        }
    }

    private func removeSelection() {
        if let onRemove {
            onRemove()
            return
        }

        store.removeFromLibrary(selection.tracks)
    }
}

// MARK: - Editorial state

private enum EditorialState: Equatable {
    /// Empty and waiting.
    case reserved

    /// Lookup in progress.
    case fetching

    /// Text about the music.
    case loaded(String)

    /// Unavailable or turned off.
    case unavailable(String)
}
