// DenPod companion — the editorial detail page's model.
//
// One object, read: the model owns the loaded facts, the reserved editorial
// space, Sonic DNA, the personal liner note and the on-demand lookups. The
// view sections stay presentational and the root stays a small composition.
//
// §7.4: lookups happen only after a person asks. Nothing here becomes a
// recommendation, a "more like this" or a store.

import Foundation
import Observation
import DenPodCompanion

struct SimilarTrackMatch: Hashable, Sendable {
    let track: Track
    let similarityPercent: UInt8
}

@Observable
@MainActor
final class EditorialDetailModel {
    let selection: LibrarySelection
    let notesProvider: (@Sendable (LibrarySelection) async -> String?)?
    let onRemove: (@MainActor () -> Void)?

    private(set) var loadedFacts: [ContentHash: TrackFacts] = [:]
    var editorialState: EditorialState = .reserved
    var isEditorialExpanded = false
    var isFetchingCover = false
    var coverStatusMessage: String?
    var lyricsStatusMessage: String?
    var sonicDNAProfile: SonicDNA?
    var isAnalysingSonicDNA = false
    var similarTracks: [SimilarTrackMatch] = []
    var isFindingSimilar = false
    var sonicDNAStatusMessage: String?
    var personalLinerNoteStory = ""
    var personalLinerNoteAcquiredAt = ""
    var personalLinerNoteIntroducedBy = ""
    var personalLinerNoteStatusMessage: String?

    init(selection: LibrarySelection,
         notesProvider: (@Sendable (LibrarySelection) async -> String?)? = nil,
         onRemove: (@MainActor () -> Void)? = nil) {
        self.selection = selection
        self.notesProvider = notesProvider
        self.onRemove = onRemove
    }

    // MARK: - Derived presentation

    var primaryFacts: TrackFacts? {
        guard let track = selection.primaryTrack else { return nil }
        return loadedFacts[track.contentHash]
    }

    var displayTitle: String {
        switch selection {
        case .album(let title, _, _):
            return title
        case .artist(let name, _):
            return name
        case .track(let track):
            return primaryFacts?.metadata.title ?? denPodDisplayFilename(track)
        }
    }

    var displayArtist: String? {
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

    var displayAlbum: String? {
        switch selection {
        case .album, .artist:
            return nil
        case .track:
            guard let metadata = primaryFacts?.metadata, !metadata.isEmpty else { return nil }
            return metadata.album
        }
    }

    var isUnsorted: Bool {
        if selection.isUnsortedPlace { return true }
        if case .track = selection, let metadata = primaryFacts?.metadata {
            return metadata.isEmpty
        }
        return false
    }

    func formatLine(showFormat: Bool) -> String? {
        if selection.tracks.count > 1 {
            return denPodAlbumFormatLine(
                for: selection.tracks,
                facts: loadedFacts,
                showFormat: showFormat
            )
        }

        guard showFormat,
              let track = selection.primaryTrack,
              let facts = loadedFacts[track.contentHash] else {
            return nil
        }
        return denPodFormatLine(for: track, bitrateKbps: facts.bitrateKbps)
    }

    var countLine: String? {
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

    var personalLinerNoteSubject: LinerNoteSubject? {
        switch selection {
        case .track(let track):
            return .track(contentHashHex: track.contentHash.hex)
        case .album(let title, let artist, _):
            return .album(artist: artist, title: title)
        case .artist:
            return nil
        }
    }

    // MARK: - Loading and reading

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

    func load(store: CompanionStore) async {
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
        let facts = await LibraryMedia.allFacts(
            for: selection.tracks,
            deviceRoot: root,
            sourceURLs: store.stagedSourceURLs
        )

        if Task.isCancelled { return }
        loadedFacts.merge(facts) { _, new in new }

        if let track = selection.primaryTrack {
            sonicDNAProfile = await store.sonicDNA(for: track)
        }
    }

    // MARK: - Sonic DNA

    func analyseSonicDNA(store: CompanionStore) {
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

    func analyseLibrarySonicDNA(store: CompanionStore) {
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

    func findSimilar(store: CompanionStore) {
        guard let track = selection.primaryTrack, !isFindingSimilar else { return }
        isFindingSimilar = true
        sonicDNAStatusMessage = nil
        Task { @MainActor in
            defer { isFindingSimilar = false }
            let matches = await store.findSimilarTracks(to: track)
            similarTracks = matches.map {
                SimilarTrackMatch(track: $0.track,
                                  similarityPercent: $0.similarityPercent)
            }
            if matches.isEmpty {
                sonicDNAStatusMessage = "No similar tracks found. Analyse more of the library first."
            }
        }
    }

    func saveSimilarAsPlaylist(store: CompanionStore) {
        guard let track = selection.primaryTrack else { return }
        let title = primaryFacts?.metadata.title ?? denPodDisplayFilename(track)
        let name = "Similar to \(title)"
        let tracks = similarTracks.map(\.track)
        store.createSimilarPlaylist(name: name, tracks: tracks)
        sonicDNAStatusMessage = "Saved \"\(name)\" with \(tracks.count) tracks."
    }

    // MARK: - Personal liner note

    func savePersonalLinerNote(store: CompanionStore) {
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

    // MARK: - Editorial, cover and lyrics

    func fetchEditorialNotes(store: CompanionStore) {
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

    func fetchCoverArt(store: CompanionStore) {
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

    func fetchLyrics(store: CompanionStore) {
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

    // MARK: - Removal

    func removeSelection(store: CompanionStore) {
        if let onRemove {
            onRemove()
            return
        }
        store.removeFromLibrary(selection.tracks)
    }
}
