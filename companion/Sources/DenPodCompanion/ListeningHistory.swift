// DenPod companion — the device's listening history, aggregated on the Mac.
//
// §2.7: the device already records listening history on-device. §3.10 lets
// it leave the Mac only through the one opt-in scrobble exception, and §2.4
// refuses anything automatic beyond that — so this file only ever *reads*
// what the companion already imports and shapes it for a local view:
//
//   * `StateLogSnapshot.scrobbles` — the device's live 32-slot scrobble ring
//     (§9.5), newest last by the device's own sequence. A ring slot is
//     overwritten every 32 plays, so this is a window on recent plays, not
//     an all-time record, and the view says so.
//   * `StateLogSnapshot.resumes` — the last position (`elapsed_ms`, per
//     `den_prefs.c`) the device stored per track.
//   * `[ScrobbleEntry]` — plays already imported into
//     `.denpod/scrobbles.json` / this session by
//     `CompanionStore.importStateLogScrobbles`. These accumulate beyond the
//     ring until an opt-in flush clears them, which is why they are merged
//     here rather than shown beside the ring plays.
//
// The merge's one hard rule: no play is counted twice. A stored entry that
// carries a device sequence was imported from exactly one ring record, so it
// consumes at most the unconsumed ring play with that same sequence and
// artist/title — never any same-titled play merely at or below the import
// watermark, which paired a stored sequence 2 with ring sequence 1 and
// counted the play twice. A stored entry without a sequence keeps the older
// rule: it consumes one unconsumed ring play with the same artist/title at
// or below the watermark (`importedThroughSequence`). A matched entry
// inherits the ring play's sequence, content hash and played/duration
// milliseconds; an unmatched entry keeps its own identity fields, sequence
// included. Ring plays nobody consumed — never imported, or imported and
// since flushed — still appear once, from the ring. Nothing here invents a
// timestamp: ring plays carry the device sequence and no wall-clock time
// (the same honesty `StateLogReader.scrobbleEntries` documents), and only
// stored entries carry the timestamps that were synthesised at import.

import Foundation

/// One play, newest-first once aggregated. `sequence` is the device's own
/// counter for ring plays; `playedAtUnixSeconds` exists only for plays that
/// arrived as `ScrobbleEntry` values.
public struct ListeningHistoryPlay: Equatable, Sendable, Identifiable {
    public let artist: String
    public let title: String
    public let album: String?
    public let contentHashLow: UInt64?
    public let sequence: UInt32?
    public let playedAtUnixSeconds: UInt64?
    public let playedMS: UInt32?
    public let durationMS: UInt32?
    /// Position in the aggregated list, assigned by `ListeningHistory.build`
    /// so two plays of the same track keep distinct identities.
    public let occurrence: Int

    public init(artist: String, title: String, album: String? = nil,
                contentHashLow: UInt64? = nil, sequence: UInt32? = nil,
                playedAtUnixSeconds: UInt64? = nil,
                playedMS: UInt32? = nil, durationMS: UInt32? = nil,
                occurrence: Int = 0) {
        self.artist = artist
        self.title = title
        self.album = album
        self.contentHashLow = contentHashLow
        self.sequence = sequence
        self.playedAtUnixSeconds = playedAtUnixSeconds
        self.playedMS = playedMS
        self.durationMS = durationMS
        self.occurrence = occurrence
    }

    public var id: String {
        "\(sequence ?? 0)|\(playedAtUnixSeconds ?? 0)|\(artist)|\(title)|\(occurrence)"
    }

    func withOccurrence(_ occurrence: Int) -> ListeningHistoryPlay {
        ListeningHistoryPlay(artist: artist, title: title, album: album,
                             contentHashLow: contentHashLow,
                             sequence: sequence,
                             playedAtUnixSeconds: playedAtUnixSeconds,
                             playedMS: playedMS, durationMS: durationMS,
                             occurrence: occurrence)
    }
}

/// Play count for one track, aggregated over every play source above.
public struct ListeningHistoryPlayCount: Equatable, Sendable, Identifiable {
    public let artist: String
    public let title: String
    public let album: String?
    public let contentHashLow: UInt64?
    public let count: Int

    public init(artist: String, title: String, album: String? = nil,
                contentHashLow: UInt64? = nil, count: Int) {
        self.artist = artist
        self.title = title
        self.album = album
        self.contentHashLow = contentHashLow
        self.count = count
    }

    public var id: String {
        contentHashLow.map { "hash-\($0)" }
            ?? "text-\(artist.lowercased())|\(title.lowercased())"
    }
}

/// The last position the device stored for one track. `elapsedMS` is
/// `den_prefs`' resume value; `durationMS` comes from the device index
/// record when one was joined, and is nil for a hash the index no longer
/// holds.
public struct ListeningHistoryResume: Equatable, Sendable, Identifiable {
    public let artist: String
    public let title: String
    public let album: String?
    public let contentHashLow: UInt64
    public let elapsedMS: UInt32
    public let durationMS: UInt64?

    public init(artist: String, title: String, album: String? = nil,
                contentHashLow: UInt64, elapsedMS: UInt32,
                durationMS: UInt64? = nil) {
        self.artist = artist
        self.title = title
        self.album = album
        self.contentHashLow = contentHashLow
        self.elapsedMS = elapsedMS
        self.durationMS = durationMS
    }

    public var id: UInt64 { contentHashLow }
}

/// What the history view shows: recently played (newest first), play counts
/// (most played first), and last positions.
public struct ListeningHistorySummary: Equatable, Sendable {
    public let plays: [ListeningHistoryPlay]
    public let playCounts: [ListeningHistoryPlayCount]
    public let resumes: [ListeningHistoryResume]

    public init(plays: [ListeningHistoryPlay],
                playCounts: [ListeningHistoryPlayCount],
                resumes: [ListeningHistoryResume]) {
        self.plays = plays
        self.playCounts = playCounts
        self.resumes = resumes
    }

    public static let empty = ListeningHistorySummary(
        plays: [], playCounts: [], resumes: [])

    public var totalPlayCount: Int { plays.count }
    public var distinctTrackCount: Int { playCounts.count }
    public var isEmpty: Bool { plays.isEmpty && resumes.isEmpty }
}

public enum ListeningHistory {

    /// Aggregate one history snapshot. `snapshot` may be nil when only
    /// stored entries exist (a mounted device whose state log has not been
    /// imported this session); `importedThroughSequence` is the import
    /// watermark `scrobbleEntries(from:afterSequence:)` last returned, and
    /// bounds which ring plays a stored entry *without* a sequence may
    /// consume (a sequenced entry pairs only with its exact ring sequence).
    public static func build(
        snapshot: StateLogSnapshot?,
        indexTracks: [DenPodIndexTrack] = [],
        storedEntries: [ScrobbleEntry] = [],
        importedThroughSequence: UInt32 = 0
    ) -> ListeningHistorySummary {
        var tracksByHash: [UInt64: DenPodIndexTrack] = [:]
        tracksByHash.reserveCapacity(indexTracks.count)
        for track in indexTracks {
            tracksByHash[track.contentHashLow] = track
        }

        // The ring as plays. A hash the index no longer holds is still a
        // play the device recorded; it is labelled, not dropped.
        let ringPlays: [ListeningHistoryPlay] = (snapshot?.scrobbles ?? []).map { scrobble in
            let track = tracksByHash[scrobble.contentHash]
            return ListeningHistoryPlay(
                artist: track?.artist ?? "",
                title: displayTitle(track),
                album: nonEmpty(track?.album),
                contentHashLow: scrobble.contentHash,
                sequence: scrobble.sequence,
                playedMS: scrobble.playedMS,
                durationMS: scrobble.durationMS)
        }

        var consumed = [Bool](repeating: false, count: ringPlays.count)
        var plays: [ListeningHistoryPlay] = []
        plays.reserveCapacity(ringPlays.count + storedEntries.count)

        // A stored entry that carries a device sequence is one play; the same
        // play stored twice is the same play imported twice (the bug a lost
        // import watermark used to cause), so it is counted once. The dedup
        // identity is the stable (sequence, artist, track) key
        // `ScrobbleEntry.identity` and `ScrobbleHistoryStore.append` use, not
        // the sequence alone: a wiped device restarts its sequence counter,
        // and one track's play must not swallow a different track's play that
        // happens to carry the same sequence. Old entries without a sequence
        // cannot be told apart and are kept.
        var storedIdentities = Set<String>()

        for entry in storedEntries {
            if entry.sequence != nil,
               !storedIdentities.insert(entry.identity).inserted {
                continue
            }
            let match = ringPlays.indices.first { index in
                guard !consumed[index],
                      let ringSequence = ringPlays[index].sequence else {
                    return false
                }
                if let sequence = entry.sequence {
                    // A sequenced stored entry was imported from one ring
                    // record: only that exact sequence may pair with it.
                    guard ringSequence == sequence else { return false }
                } else {
                    guard ringSequence <= importedThroughSequence else {
                        return false
                    }
                }
                return ringPlays[index].artist.lowercased() == entry.artist.lowercased()
                    && ringPlays[index].title.lowercased() == entry.track.lowercased()
            }
            if let match {
                consumed[match] = true
                let ring = ringPlays[match]
                plays.append(ListeningHistoryPlay(
                    artist: entry.artist,
                    title: entry.track,
                    album: entry.album ?? ring.album,
                    contentHashLow: ring.contentHashLow,
                    sequence: ring.sequence,
                    playedAtUnixSeconds: entry.playedAtUnixSeconds,
                    playedMS: ring.playedMS,
                    durationMS: ring.durationMS))
            } else {
                // No ring record pairs with this entry (never imported from
                // this ring, or the ring has wrapped past it): the play keeps
                // every identity field the entry carries, sequence included.
                plays.append(ListeningHistoryPlay(
                    artist: entry.artist,
                    title: entry.track,
                    album: entry.album,
                    sequence: entry.sequence,
                    playedAtUnixSeconds: entry.playedAtUnixSeconds))
            }
        }

        for index in ringPlays.indices where !consumed[index] {
            plays.append(ringPlays[index])
        }

        let sorted = plays.sorted(by: newestFirst)
        let numbered = sorted.enumerated().map { $0.element.withOccurrence($0.offset) }

        return ListeningHistorySummary(
            plays: numbered,
            playCounts: playCounts(in: numbered),
            resumes: resumes(snapshot: snapshot, tracksByHash: tracksByHash))
    }

    // MARK: - ordering and counting

    /// Newest first. Two plays with device sequences order by sequence —
    /// the only order the device itself recorded. A sequenced play precedes
    /// a stored-only play, whose synthesised timestamp is not comparable to
    /// a sequence across sessions; stored-only plays order by timestamp.
    private static func newestFirst(_ lhs: ListeningHistoryPlay,
                                    _ rhs: ListeningHistoryPlay) -> Bool {
        switch (lhs.sequence, rhs.sequence) {
        case let (left?, right?) where left != right:
            return left > right
        case (_?, .none):
            return true
        case (.none, _?):
            return false
        default:
            let leftTime = lhs.playedAtUnixSeconds ?? 0
            let rightTime = rhs.playedAtUnixSeconds ?? 0
            if leftTime != rightTime { return leftTime > rightTime }
            if lhs.artist != rhs.artist { return lhs.artist < rhs.artist }
            return lhs.title < rhs.title
        }
    }

    private static func playCounts(
        in plays: [ListeningHistoryPlay]
    ) -> [ListeningHistoryPlayCount] {
        var counts: [String: ListeningHistoryPlayCount] = [:]
        for play in plays {
            let key = play.contentHashLow.map { "hash-\($0)" }
                ?? "text-\(play.artist.lowercased())|\(play.title.lowercased())"
            if let existing = counts[key] {
                counts[key] = ListeningHistoryPlayCount(
                    artist: existing.artist,
                    title: existing.title,
                    album: existing.album ?? play.album,
                    contentHashLow: existing.contentHashLow ?? play.contentHashLow,
                    count: existing.count + 1)
            } else {
                counts[key] = ListeningHistoryPlayCount(
                    artist: play.artist,
                    title: play.title,
                    album: play.album,
                    contentHashLow: play.contentHashLow,
                    count: 1)
            }
        }
        return counts.values.sorted {
            if $0.count != $1.count { return $0.count > $1.count }
            if $0.artist != $1.artist { return $0.artist < $1.artist }
            return $0.title < $1.title
        }
    }

    /// Last positions. A stored position of 0 ms is the start of the track,
    /// not a place the listener left, so it is not shown as one.
    private static func resumes(
        snapshot: StateLogSnapshot?,
        tracksByHash: [UInt64: DenPodIndexTrack]
    ) -> [ListeningHistoryResume] {
        guard let snapshot else { return [] }
        return snapshot.resumes.compactMap { hash, elapsedMS in
            guard elapsedMS > 0 else { return nil }
            let track = tracksByHash[hash]
            let duration = track?.durationMilliseconds ?? 0
            return ListeningHistoryResume(
                artist: track?.artist ?? "",
                title: displayTitle(track),
                album: nonEmpty(track?.album),
                contentHashLow: hash,
                elapsedMS: elapsedMS,
                durationMS: duration > 0 ? duration : nil)
        }
        .sorted {
            if $0.artist != $1.artist { return $0.artist < $1.artist }
            return $0.title < $1.title
        }
    }

    private static func displayTitle(_ track: DenPodIndexTrack?) -> String {
        if let title = track?.title, !title.isEmpty { return title }
        return "Unknown track"
    }

    private static func nonEmpty(_ text: String?) -> String? {
        guard let text, !text.isEmpty else { return nil }
        return text
    }
}
