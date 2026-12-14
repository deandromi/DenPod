// DenPod companion — the device library projection is pure arithmetic over a
// snapshot: browsable rows, deterministic groupings, and the removal request
// that feeds `SyncPlanner.plan`'s selective-removal parameters.

import XCTest
@testable import DenPodCompanion

final class DeviceLibrarySupportTests: XCTestCase {

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func entry(_ value: Int, path: String, bytes: UInt64 = 1_000,
                       kind: LibraryKind = .music) -> DeviceEntry
    {
        DeviceEntry(sourceHash: hash(value), path: path, bytes: bytes, kind: kind)
    }

    func testBrowsableEntriesCarryPathKindBytesHashAndDisplayFallbacks() throws {
        let snapshot = DeviceSnapshot(
            entries: [
                entry(2, path: "Podcasts/Show/Episode.m4a", bytes: 300,
                      kind: .podcasts),
                entry(1, path: "Music/Album/01 Café Song.flac", bytes: 4_096),
                entry(3, path: "Games/Readme", bytes: 52, kind: .games),
                entry(4, path: "single.flac", bytes: 100),
                entry(5, path: "Unknown//Unsorted/untagged.flac", bytes: 75),
            ],
            freeBytes: 10_000,
            lyricsEntries: [
                LyricsDeviceEntry(sourceHash: hash(99),
                                  path: "Music/Album/01 Café Song.lrc",
                                  bytes: 12),
            ])

        let rows = DeviceLibrarySupport.browsableEntries(from: snapshot)

        XCTAssertEqual(rows.map(\.path), [
            "Games/Readme",
            "Music/Album/01 Café Song.flac",
            "Podcasts/Show/Episode.m4a",
            "Unknown//Unsorted/untagged.flac",
            "single.flac",
        ])

        let song = try XCTUnwrap(rows.first {
            $0.path == "Music/Album/01 Café Song.flac"
        })
        XCTAssertEqual(song.sourceHash, hash(1))
        XCTAssertEqual(song.kind, .music)
        XCTAssertEqual(song.bytes, 4_096)
        XCTAssertEqual(song.displayFilename, "01 Café Song.flac")
        XCTAssertEqual(song.displayTitle, "01 Café Song")
        XCTAssertEqual(song.folderPath, "Music/Album")
        XCTAssertEqual(song.fileExtension, "flac")
        XCTAssertTrue(song.hasLyrics)

        let podcast = try XCTUnwrap(rows.first {
            $0.path == "Podcasts/Show/Episode.m4a"
        })
        XCTAssertEqual(podcast.kind, .podcasts)
        XCTAssertEqual(podcast.displayFilename, "Episode.m4a")
        XCTAssertEqual(podcast.displayTitle, "Episode")
        XCTAssertEqual(podcast.folderPath, "Podcasts/Show")
        XCTAssertEqual(podcast.fileExtension, "m4a")
        XCTAssertFalse(podcast.hasLyrics)

        let noExtension = try XCTUnwrap(rows.first {
            $0.path == "Games/Readme"
        })
        XCTAssertEqual(noExtension.displayFilename, "Readme")
        XCTAssertEqual(noExtension.displayTitle, "Readme",
                       "a file with no extension falls back to its filename")
        XCTAssertEqual(noExtension.folderPath, "Games")
        XCTAssertEqual(noExtension.fileExtension, "")

        let root = try XCTUnwrap(rows.first { $0.path == "single.flac" })
        XCTAssertEqual(root.displayFilename, "single.flac")
        XCTAssertEqual(root.displayTitle, "single")
        XCTAssertEqual(root.folderPath, "")

        let doubled = try XCTUnwrap(rows.first {
            $0.path == "Unknown//Unsorted/untagged.flac"
        })
        XCTAssertEqual(doubled.displayFilename, "untagged.flac")
        XCTAssertEqual(doubled.displayTitle, "untagged")
        XCTAssertEqual(doubled.folderPath, "Unknown/Unsorted",
                       "§7.5's doubled slash resolves to one folder")
    }

    func testHasLyricsFoldsCaseAndUnicodeSidecarPaths() {
        let snapshot = DeviceSnapshot(
            entries: [
                entry(1, path: "Music/Café.flac"),
                entry(2, path: "Music/Éclair.flac"),
            ],
            freeBytes: 0,
            lyricsEntries: [
                LyricsDeviceEntry(sourceHash: hash(10),
                                  path: "MUSIC/CAFE\u{301}.LRC", bytes: 8),
                LyricsDeviceEntry(sourceHash: hash(11),
                                  path: "music/E\u{301}CLAIR.lrc", bytes: 9),
            ])

        let rows = DeviceLibrarySupport.browsableEntries(from: snapshot)
        XCTAssertEqual(rows.count, 2)
        XCTAssertTrue(rows.allSatisfy(\.hasLyrics))
        XCTAssertEqual(Set(rows.map(\.id)).count, rows.count)
    }

    /// HFS+ folds case and Unicode composition, so two snapshot entries whose
    /// paths fold to one volume path are one row, not two rows sharing an id.
    /// The winner is the deterministic first path in raw UTF-8 byte order,
    /// independent of input order, and the folded sidecar still associates.
    func testFoldedDuplicateEntriesCollapseToUniqueDeterministicRows() throws {
        let nfc = "Music/Caf\u{e9}.flac"
        let nfd = "Music/Cafe\u{301}.flac"
        let upper = "Music/A.flac"
        let lower = "Music/a.flac"

        let forward = DeviceSnapshot(
            entries: [
                entry(1, path: nfc, bytes: 100),
                entry(2, path: upper, bytes: 200),
                entry(3, path: nfd, bytes: 300),
                entry(4, path: lower, bytes: 400),
                entry(5, path: "Music/Keep.flac", bytes: 500),
            ],
            freeBytes: 0,
            lyricsEntries: [
                LyricsDeviceEntry(sourceHash: hash(10),
                                  path: "music/A.LRC", bytes: 10),
                LyricsDeviceEntry(sourceHash: hash(11),
                                  path: "MUSIC/CAFE\u{301}.lrc", bytes: 11),
            ])
        let reversed = DeviceSnapshot(
            entries: Array(forward.entries.reversed()),
            freeBytes: 0,
            lyricsEntries: forward.lyricsEntries)

        let forwardRows = DeviceLibrarySupport.browsableEntries(from: forward)
        let reversedRows = DeviceLibrarySupport.browsableEntries(from: reversed)

        let expectedPaths = [
            upper,
            nfd,
            "Music/Keep.flac",
        ]
        XCTAssertEqual(forwardRows.map(\.path), expectedPaths,
                       "folded duplicates keep the byte-order first path")
        XCTAssertEqual(reversedRows.map(\.path), expectedPaths,
                       "the winner does not depend on snapshot order")
        XCTAssertEqual(Set(forwardRows.map(\.id)).count, forwardRows.count,
                       "row ids must be unique for SwiftUI identity")
        XCTAssertEqual(forwardRows.map(\.id),
                       forwardRows.map { SyncPlanner.foldedDevicePath($0.path) })

        let aRow = try XCTUnwrap(forwardRows.first { $0.path == upper })
        XCTAssertEqual(aRow.bytes, 200)
        XCTAssertTrue(aRow.hasLyrics)
        let cafeRow = try XCTUnwrap(forwardRows.first { $0.path == nfd })
        XCTAssertEqual(cafeRow.bytes, 300)
        XCTAssertTrue(cafeRow.hasLyrics)
        let keepRow = try XCTUnwrap(forwardRows.first {
            $0.path == "Music/Keep.flac"
        })
        XCTAssertFalse(keepRow.hasLyrics)
    }

    func testSectionsFollowDesignOrderAndOmitEmptyKinds() {
        let rows = DeviceLibrarySupport.browsableEntries(from: DeviceSnapshot(
            entries: [
                entry(1, path: "Music/a.flac", bytes: 100, kind: .music),
                entry(2, path: "Music/b.flac", bytes: 250, kind: .music),
                entry(3, path: "Podcasts/p.mp3", bytes: 75, kind: .podcasts),
                entry(4, path: "Books/b.m4a", bytes: 400, kind: .audiobooks),
            ],
            freeBytes: 0))

        let sections = DeviceLibrarySupport.sections(from: rows)

        XCTAssertEqual(sections.map(\.kind), [.music, .podcasts, .audiobooks])
        XCTAssertEqual(sections.map(\.count), [2, 1, 1])
        XCTAssertEqual(sections.map(\.bytes), [350, 75, 400])
        XCTAssertEqual(sections[0].entries.map(\.path),
                       ["Music/a.flac", "Music/b.flac"])
        XCTAssertEqual(sections.map(\.id), ["music", "podcasts", "audiobooks"])
    }

    func testFolderGroupsSortByFolderAndSumBytes() {
        let rows = DeviceLibrarySupport.browsableEntries(from: DeviceSnapshot(
            entries: [
                entry(1, path: "Music/Album/b.flac", bytes: 200),
                entry(2, path: "Music/Album/a.flac", bytes: 100),
                entry(3, path: "Music/Single/c.flac", bytes: 50),
                entry(4, path: "root.flac", bytes: 25),
            ],
            freeBytes: 0))

        let groups = DeviceLibrarySupport.folderGroups(from: rows)

        XCTAssertEqual(groups.map(\.folderPath),
                       ["", "Music/Album", "Music/Single"])
        XCTAssertEqual(groups.map(\.title),
                       ["/", "Music/Album", "Music/Single"])
        XCTAssertEqual(groups.map(\.bytes), [25, 300, 50])
        XCTAssertEqual(groups[1].entries.map(\.path),
                       ["Music/Album/a.flac", "Music/Album/b.flac"])
    }

    func testRemovalRequestFromSelectedRowsNamesExactPaths() {
        let rows = DeviceLibrarySupport.browsableEntries(from: DeviceSnapshot(
            entries: [
                entry(1, path: "Music/A.flac"),
                entry(2, path: "Music/B.flac"),
                entry(3, path: "Music/C.flac"),
            ],
            freeBytes: 0))

        let request = DeviceLibrarySupport.removalRequest(
            for: [rows[0], rows[2]])
        XCTAssertEqual(request.paths, ["Music/A.flac", "Music/C.flac"])
        XCTAssertTrue(request.hashes.isEmpty)
        XCTAssertFalse(request.isEmpty)

        let setRequest = DeviceLibrarySupport.removalRequest(
            for: Set([rows[1]]))
        XCTAssertEqual(setRequest.paths, ["Music/B.flac"])

        XCTAssertTrue(DeviceLibrarySupport.removalRequest(
            for: [DeviceLibrarySupport.BrowsableEntry]()).isEmpty)
    }

    func testRemovalRequestNormalisesCaseAndNFDSelection() {
        let snapshot = DeviceSnapshot(
            entries: [
                entry(1, path: "Music/Café.flac", bytes: 100),
                entry(2, path: "Music/Éclair.flac", bytes: 200),
                entry(3, path: "Music/Keep.flac", bytes: 300),
            ],
            freeBytes: 0)

        let pathRequest = DeviceLibrarySupport.removalRequest(
            selectedPaths: [
                "music/Cafe\u{301}.FLAC",
                "MUSIC/e\u{301}clair.flac",
                "Music/NotThere.flac",
            ],
            in: snapshot)
        XCTAssertEqual(pathRequest.paths,
                       ["Music/Café.flac", "Music/Éclair.flac"],
                       "selections map onto the snapshot's own spellings")
        XCTAssertTrue(pathRequest.hashes.isEmpty)

        let hashRequest = DeviceLibrarySupport.removalRequest(
            selectedHashes: [hash(1), hash(99)], in: snapshot)
        XCTAssertTrue(hashRequest.paths.isEmpty)
        XCTAssertEqual(hashRequest.hashes, [hash(1)],
                       "a hash the device does not hold is dropped")

        let directPaths = DeviceLibrarySupport.removalRequest(
            forPaths: ["Music/Keep.flac"])
        XCTAssertEqual(directPaths.paths, ["Music/Keep.flac"])
        let directHashes = DeviceLibrarySupport.removalRequest(
            forHashes: [hash(2)])
        XCTAssertEqual(directHashes.hashes, [hash(2)])
    }
}
