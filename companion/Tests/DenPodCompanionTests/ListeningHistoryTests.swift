// DenPod companion tests — listening-history aggregation (§2.7, §3.10).
//
// The fixtures are value types, not partitions: `ListeningHistory.build`
// consumes the snapshot `StateLogReader` already proved. What is pinned
// here is the merge rule — a stored entry consumes its ring play at or
// below the import watermark, so counts never double — plus ordering,
// unknown-hash labelling and the resume rules.

import XCTest
@testable import DenPodCompanion

final class ListeningHistoryTests: XCTestCase {

    private let dawnHash: UInt64 = 0x1111_2222_3333_4444
    private let edenHash: UInt64 = 0x5555_6666_7777_8888
    private let unknownHash: UInt64 = 0x9999_AAAA_BBBB_CCCC

    /// A `DenPodIndexTrack` whose low 64-bit hash is `hashLow`: digest byte 0
    /// is least significant, matching `contentHashLow`'s definition.
    private func indexTrack(hashLow: UInt64, artist: String, title: String,
                            album: String = "", durationMS: UInt64 = 0) -> DenPodIndexTrack {
        var bytes = [UInt8](repeating: 0, count: 32)
        for index in 0..<8 {
            bytes[index] = UInt8(truncatingIfNeeded: hashLow >> (8 * UInt64(index)))
        }
        let hex = bytes.map { String(format: "%02x", $0) }.joined()
        return DenPodIndexTrack(
            contentHash: ContentHash(hex)!,
            path: "Music/\(title).mp3",
            artist: artist,
            album: album,
            title: title,
            lengthBytes: 1,
            durationMilliseconds: durationMS)
    }

    private func snapshot(scrobbles: [StateLogScrobble],
                          resumes: [UInt64: UInt32] = [:]) -> StateLogSnapshot {
        StateLogSnapshot(activeBank: 0, sequence: 9, rawRecordCount: scrobbles.count,
                         resumes: resumes, lastFailure: nil, scrobbles: scrobbles)
    }

    private func ringPlay(hash: UInt64, sequence: UInt32,
                          playedMS: UInt32 = 200_000, durationMS: UInt32 = 210_000) -> StateLogScrobble {
        StateLogScrobble(contentHash: hash, playedMS: playedMS,
                         durationMS: durationMS, sequence: sequence, flags: 0)
    }

    func testRingPlaysNewestFirstWithCountsAndUnknownLabel() {
        let summary = ListeningHistory.build(
            snapshot: snapshot(
                scrobbles: [
                    ringPlay(hash: dawnHash, sequence: 1),
                    ringPlay(hash: edenHash, sequence: 2),
                    ringPlay(hash: dawnHash, sequence: 3),
                    ringPlay(hash: unknownHash, sequence: 4),
                ],
                resumes: [dawnHash: 65_000, edenHash: 0, unknownHash: 30_000]),
            indexTracks: [
                indexTrack(hashLow: dawnHash, artist: "Boards of Canada",
                           title: "Dawn Chorus", album: "Geogaddi", durationMS: 200_000),
                indexTrack(hashLow: edenHash, artist: "Talk Talk",
                           title: "Eden", album: "Spirit of Eden"),
            ])

        XCTAssertEqual(summary.plays.map(\.sequence), [4, 3, 2, 1])
        XCTAssertEqual(summary.plays.first?.title, "Unknown track")
        XCTAssertEqual(summary.plays.last?.artist, "Boards of Canada")

        XCTAssertEqual(summary.playCounts.count, 3)
        XCTAssertEqual(summary.playCounts.first?.title, "Dawn Chorus")
        XCTAssertEqual(summary.playCounts.first?.count, 2)
        XCTAssertEqual(summary.totalPlayCount, 4)
        XCTAssertEqual(summary.distinctTrackCount, 3)

        // Zero position is not a place left; unknown hash still lists.
        // Resumes sort by artist, so the unknown entry (no artist) is first.
        XCTAssertEqual(summary.resumes.map(\.contentHashLow), [unknownHash, dawnHash])
        let dawnResume = summary.resumes.first { $0.contentHashLow == dawnHash }
        XCTAssertEqual(dawnResume?.elapsedMS, 65_000)
        XCTAssertEqual(dawnResume?.durationMS, 200_000)
        XCTAssertEqual(dawnResume?.title, "Dawn Chorus")
        XCTAssertNil(summary.resumes.first { $0.contentHashLow == unknownHash }?.durationMS)
    }

    func testStoredEntriesConsumeRingPlaysBelowWatermark() {
        let tracks = [
            indexTrack(hashLow: dawnHash, artist: "Boards of Canada", title: "Dawn Chorus"),
            indexTrack(hashLow: edenHash, artist: "Talk Talk", title: "Eden"),
        ]
        let snap = snapshot(scrobbles: [
            ringPlay(hash: dawnHash, sequence: 1),
            ringPlay(hash: edenHash, sequence: 2),
            ringPlay(hash: dawnHash, sequence: 3),
        ])
        let stored = [
            ScrobbleEntry(artist: "Boards of Canada", track: "Dawn Chorus",
                          playedAtUnixSeconds: 1_760_000_000),
            ScrobbleEntry(artist: "Talk Talk", track: "Eden",
                          playedAtUnixSeconds: 1_760_000_100),
        ]

        // Watermark 2: both stored entries consume ring plays 1 and 2 and
        // inherit their identity; ring play 3 is new. No play doubles.
        let summary = ListeningHistory.build(
            snapshot: snap, indexTracks: tracks, storedEntries: stored,
            importedThroughSequence: 2)

        XCTAssertEqual(summary.plays.count, 3)
        XCTAssertEqual(summary.plays.map(\.sequence), [3, 2, 1])
        let merged = summary.plays.first { $0.sequence == 1 }
        XCTAssertEqual(merged?.playedAtUnixSeconds, 1_760_000_000)
        XCTAssertEqual(merged?.playedMS, 200_000)
        XCTAssertEqual(summary.playCounts.first { $0.title == "Dawn Chorus" }?.count, 2)
    }

    func testDuplicateStoredSequencesCountOnce() {
        // A re-import before the watermark was persisted stored the same ring
        // play twice. Both entries carry sequence 1, so the merge treats them
        // as the one play they are instead of inflating the counts.
        let tracks = [
            indexTrack(hashLow: dawnHash, artist: "Boards of Canada",
                       title: "Dawn Chorus"),
        ]
        let snap = snapshot(scrobbles: [
            ringPlay(hash: dawnHash, sequence: 1),
            ringPlay(hash: dawnHash, sequence: 2),
        ])
        let stored = [
            ScrobbleEntry(artist: "Boards of Canada", track: "Dawn Chorus",
                          playedAtUnixSeconds: 100, sequence: 1),
            ScrobbleEntry(artist: "Boards of Canada", track: "Dawn Chorus",
                          playedAtUnixSeconds: 200, sequence: 1),
            ScrobbleEntry(artist: "Boards of Canada", track: "Dawn Chorus",
                          playedAtUnixSeconds: 300, sequence: 2),
        ]

        let summary = ListeningHistory.build(
            snapshot: snap, indexTracks: tracks, storedEntries: stored,
            importedThroughSequence: 2)

        XCTAssertEqual(summary.totalPlayCount, 2)
        XCTAssertEqual(summary.plays.map(\.sequence), [2, 1])
        XCTAssertEqual(summary.playCounts.first?.count, 2)
    }

    func testTwoTracksSharingAStoredSequenceAreBothKept() {
        // A wiped device restarts its sequence counter, so two different
        // tracks can arrive as stored entries with the same sequence. The
        // dedup identity is (sequence, artist, track), so both plays survive;
        // only an exact re-import of the same play dedups. Timestamps and
        // played/duration milliseconds are independent per play, so each
        // assertion names the play it proves.
        let tracks = [
            indexTrack(hashLow: dawnHash, artist: "Boards of Canada",
                       title: "Dawn Chorus"),
            indexTrack(hashLow: edenHash, artist: "Talk Talk", title: "Eden"),
        ]
        let snap = snapshot(scrobbles: [
            ringPlay(hash: dawnHash, sequence: 1,
                     playedMS: 101, durationMS: 1_001),
            ringPlay(hash: edenHash, sequence: 2,
                     playedMS: 202, durationMS: 2_002),
        ])
        let stored = [
            ScrobbleEntry(artist: "Boards of Canada", track: "Dawn Chorus",
                          playedAtUnixSeconds: 100, sequence: 1),
            ScrobbleEntry(artist: "Talk Talk", track: "Eden",
                          playedAtUnixSeconds: 200, sequence: 1),
            // A re-import of the first play: same identity, fresh timestamp.
            ScrobbleEntry(artist: "Boards of Canada", track: "Dawn Chorus",
                          playedAtUnixSeconds: 300, sequence: 1),
        ]

        let summary = ListeningHistory.build(
            snapshot: snap, indexTracks: tracks, storedEntries: stored,
            importedThroughSequence: 2)

        // Both same-sequence tracks survive; the exact re-import counts once.
        XCTAssertEqual(summary.totalPlayCount, 3)

        // The first entry pairs with its exact ring record and inherits the
        // ring play's identity, content hash and milliseconds.
        let dawn = summary.plays.first {
            $0.title == "Dawn Chorus" && $0.playedAtUnixSeconds != nil
        }
        XCTAssertEqual(dawn?.sequence, 1)
        XCTAssertEqual(dawn?.playedAtUnixSeconds, 100)
        XCTAssertEqual(dawn?.contentHashLow, dawnHash)
        XCTAssertEqual(dawn?.playedMS, 101)
        XCTAssertEqual(dawn?.durationMS, 1_001)

        // The second track finds no ring record with sequence 1 and its own
        // title, so it stays a stored-only play — keeping its sequence.
        let edenStored = summary.plays.first {
            $0.title == "Eden" && $0.playedAtUnixSeconds != nil
        }
        XCTAssertEqual(edenStored?.sequence, 1)
        XCTAssertEqual(edenStored?.playedAtUnixSeconds, 200)

        // The ring's own sequence-2 play is nobody's match and still appears.
        let edenRing = summary.plays.first {
            $0.title == "Eden" && $0.playedAtUnixSeconds == nil
        }
        XCTAssertEqual(edenRing?.sequence, 2)
        XCTAssertEqual(edenRing?.playedMS, 202)
        XCTAssertEqual(edenRing?.durationMS, 2_002)
    }

    func testStoredSequenceTwoPairsWithRingSequenceTwoNotOne() {
        // A sequenced stored entry was imported from one ring record: it must
        // consume exactly that sequence, not the first same-titled ring play
        // at or below the watermark (which paired stored sequence 2 with ring
        // sequence 1 and double-counted the play). Independent milliseconds
        // prove which ring record was consumed.
        let tracks = [
            indexTrack(hashLow: dawnHash, artist: "Boards of Canada",
                       title: "Dawn Chorus"),
        ]
        let snap = snapshot(scrobbles: [
            ringPlay(hash: dawnHash, sequence: 1,
                     playedMS: 111, durationMS: 1_111),
            ringPlay(hash: dawnHash, sequence: 2,
                     playedMS: 222, durationMS: 2_222),
        ])
        let stored = [
            ScrobbleEntry(artist: "Boards of Canada", track: "Dawn Chorus",
                          playedAtUnixSeconds: 500, sequence: 2),
        ]

        let summary = ListeningHistory.build(
            snapshot: snap, indexTracks: tracks, storedEntries: stored,
            importedThroughSequence: 2)

        XCTAssertEqual(summary.totalPlayCount, 2)
        let merged = summary.plays.first { $0.playedAtUnixSeconds == 500 }
        XCTAssertEqual(merged?.sequence, 2)
        XCTAssertEqual(merged?.contentHashLow, dawnHash)
        XCTAssertEqual(merged?.playedMS, 222)
        XCTAssertEqual(merged?.durationMS, 2_222)

        // Ring sequence 1 was never imported and still appears from the ring.
        let ringOnly = summary.plays.first { $0.playedAtUnixSeconds == nil }
        XCTAssertEqual(ringOnly?.sequence, 1)
        XCTAssertEqual(ringOnly?.playedMS, 111)
        XCTAssertEqual(ringOnly?.durationMS, 1_111)

        // One track, two plays, one count row: no double-count, no split.
        XCTAssertEqual(summary.playCounts.count, 1)
        XCTAssertEqual(summary.playCounts.first?.count, 2)
    }

    func testFlushRestoresRingPlaysWithoutStoredEntries() {
        // After an opt-in flush the stored file is cleared; the ring plays
        // remain the record and must not vanish or double.
        let summary = ListeningHistory.build(
            snapshot: snapshot(scrobbles: [
                ringPlay(hash: dawnHash, sequence: 1),
                ringPlay(hash: dawnHash, sequence: 2),
            ]),
            indexTracks: [
                indexTrack(hashLow: dawnHash, artist: "Boards of Canada", title: "Dawn Chorus"),
            ],
            storedEntries: [],
            importedThroughSequence: 2)

        XCTAssertEqual(summary.plays.count, 2)
        XCTAssertEqual(summary.playCounts.first?.count, 2)
        XCTAssertTrue(summary.resumes.isEmpty)
    }

    func testStoredOnlyBuildOrdersByTimestamp() {
        let summary = ListeningHistory.build(
            snapshot: nil,
            storedEntries: [
                ScrobbleEntry(artist: "Burial", track: "Archangel",
                              playedAtUnixSeconds: 100),
                ScrobbleEntry(artist: "Burial", track: "Archangel",
                              playedAtUnixSeconds: 300),
                ScrobbleEntry(artist: "Burial", track: "Ghost Hardware",
                              playedAtUnixSeconds: 200),
            ])

        XCTAssertEqual(summary.plays.map(\.playedAtUnixSeconds), [300, 200, 100])
        XCTAssertEqual(summary.playCounts.first?.title, "Archangel")
        XCTAssertEqual(summary.playCounts.first?.count, 2)
        // Duplicate plays keep distinct identities for list rendering.
        XCTAssertEqual(Set(summary.plays.map(\.id)).count, 3)
    }

    func testEmptyInputsGiveEmptySummary() {
        XCTAssertEqual(
            ListeningHistory.build(snapshot: nil), .empty)
        XCTAssertTrue(ListeningHistory.build(snapshot: nil).isEmpty)
    }
}
