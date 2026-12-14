// DenPod companion tests — pure storage breakdown over DeviceSnapshot entries.

import XCTest
@testable import DenPodCompanion

final class StorageBreakdownTests: XCTestCase {

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func entry(_ value: Int, path: String, bytes: UInt64,
                       kind: LibraryKind = .music) -> DeviceEntry {
        DeviceEntry(sourceHash: hash(value), path: path, bytes: bytes, kind: kind)
    }

    private func snapshot(_ entries: [DeviceEntry]) -> DeviceSnapshot {
        DeviceSnapshot(entries: entries, freeBytes: 1_000_000)
    }

    func testTotalsByKindLargestFilesAlbumsAndCoverBytes() {
        let entries = [
            entry(1, path: "Music/Miles Davis/Kind of Blue/01 So What.flac", bytes: 1_000),
            entry(2, path: "Music/Miles Davis/Kind of Blue/02 Freddie Freeloader.flac", bytes: 2_000),
            entry(3, path: "Music/Talk Talk/Spirit of Eden/01 The Rainbow.flac", bytes: 500),
            entry(4, path: "Music/single.flac", bytes: 100),
            entry(5, path: "Podcasts/Show/ep1.mp3", bytes: 400, kind: .podcasts),
            entry(6, path: "Audiobooks/Book/ch1.m4b", bytes: 700, kind: .audiobooks),
            entry(7, path: "Games/game.bin", bytes: 300, kind: .games),
            entry(8, path: "Settings/settings.json", bytes: 50, kind: .settings),
        ]
        let covers = ["cover-a.img": UInt64(123), "cover-b.img": UInt64(77)]
        let breakdown = StorageBreakdown.compute(
            snapshot: snapshot(entries),
            coverFileSizes: covers,
            topLimit: 2)

        XCTAssertEqual(breakdown.bytes(for: .music), 3_600)
        XCTAssertEqual(breakdown.bytes(for: .podcasts), 400)
        XCTAssertEqual(breakdown.bytes(for: .audiobooks), 700)
        XCTAssertEqual(breakdown.bytes(for: .games), 300)
        XCTAssertEqual(breakdown.bytes(for: .settings), 50)
        XCTAssertEqual(breakdown.fileCount(for: .music), 4)
        XCTAssertEqual(breakdown.fileCount(for: .podcasts), 1)
        XCTAssertEqual(breakdown.entriesBytes, 5_050)
        XCTAssertEqual(breakdown.coverBytes, 200)
        XCTAssertEqual(breakdown.totalBytes, 5_250)
        XCTAssertEqual(breakdown.entryCount, 8)
        XCTAssertEqual(breakdown.coverFileCount, 2)
        XCTAssertEqual(breakdown.totalsByKind.count, LibraryKind.allCases.count)
        XCTAssertEqual(breakdown.kindTotals.map(\.kind), LibraryKind.designOrder)
        XCTAssertEqual(breakdown.kindTotals.first?.bytes, 3_600)

        XCTAssertEqual(breakdown.largestFiles.map(\.path), [
            "Music/Miles Davis/Kind of Blue/02 Freddie Freeloader.flac",
            "Music/Miles Davis/Kind of Blue/01 So What.flac",
        ])
        XCTAssertEqual(breakdown.largestFiles.map(\.bytes), [2_000, 1_000])
        XCTAssertEqual(breakdown.largestFiles.first?.kind, .music)

        XCTAssertEqual(breakdown.largestAlbums.map(\.album), [
            "Miles Davis/Kind of Blue",
            "Book",
        ])
        XCTAssertEqual(breakdown.largestAlbums.first?.bytes, 3_000)
        XCTAssertEqual(breakdown.largestAlbums.first?.fileCount, 2)
    }

    func testDefaultAlbumNamingStripsKindRootAndGroupsRootFiles() {
        XCTAssertEqual(StorageBreakdown.defaultAlbumName(
            for: "Music/Miles Davis/Kind of Blue/01.flac"),
            "Miles Davis/Kind of Blue")
        XCTAssertEqual(StorageBreakdown.defaultAlbumName(
            for: "/Music/Talk Talk/Spirit of Eden/01.flac"),
            "Talk Talk/Spirit of Eden")
        XCTAssertEqual(StorageBreakdown.defaultAlbumName(for: "Music/single.flac"),
                       "Music")
        XCTAssertEqual(StorageBreakdown.defaultAlbumName(for: "loose.flac"),
                       StorageBreakdown.ungroupedAlbumName)
        XCTAssertEqual(StorageBreakdown.defaultAlbumName(for: ""),
                       StorageBreakdown.ungroupedAlbumName)
    }

    func testCustomAlbumResolverMergesTracksAcrossPaths() {
        let entries = [
            entry(1, path: "Music/Disc 1/01.flac", bytes: 600),
            entry(2, path: "Music/Disc 2/02.flac", bytes: 500),
            entry(3, path: "Music/Other/01.flac", bytes: 400),
            entry(4, path: "Music/Unknown/01.flac", bytes: 300),
        ]
        let breakdown = StorageBreakdown.compute(
            snapshot: snapshot(entries),
            topLimit: 5,
            albumResolver: { entry in
                switch entry.path {
                case "Music/Disc 1/01.flac", "Music/Disc 2/02.flac":
                    return "  Double Album  "
                case "Music/Other/01.flac":
                    return "Other Album"
                default:
                    return "   " // whitespace falls back to path grouping
                }
            })

        XCTAssertEqual(breakdown.largestAlbums.map(\.album), [
            "Double Album",
            "Other Album",
            "Unknown",
        ])
        XCTAssertEqual(breakdown.largestAlbums.map(\.bytes), [1_100, 400, 300])
        XCTAssertEqual(breakdown.largestAlbums.first?.fileCount, 2)
    }

    func testEqualSizesUseDeterministicPathAndAlbumTieBreaks() {
        let entries = [
            entry(1, path: "Music/Z/01.flac", bytes: 100),
            entry(2, path: "Music/A/01.flac", bytes: 100),
        ]
        let breakdown = StorageBreakdown.compute(snapshot: snapshot(entries))
        XCTAssertEqual(breakdown.largestFiles.map(\.path),
                       ["Music/A/01.flac", "Music/Z/01.flac"])
        XCTAssertEqual(breakdown.largestAlbums.map(\.album), ["A", "Z"])
    }

    func testEmptySnapshotAndTopLimitEdgeCases() {
        let empty = StorageBreakdown.compute(
            snapshot: snapshot([]),
            coverFileSizes: ["only-cover.img": 42],
            topLimit: 0)
        XCTAssertEqual(empty.entriesBytes, 0)
        XCTAssertEqual(empty.coverBytes, 42)
        XCTAssertEqual(empty.totalBytes, 42)
        XCTAssertTrue(empty.largestFiles.isEmpty)
        XCTAssertTrue(empty.largestAlbums.isEmpty)
        XCTAssertEqual(empty.totalsByKind.count, LibraryKind.allCases.count)
        for kind in LibraryKind.allCases {
            XCTAssertEqual(empty.bytes(for: kind), 0)
            XCTAssertEqual(empty.fileCount(for: kind), 0)
        }

        let negativeLimit = StorageBreakdown.compute(
            snapshot: snapshot([entry(1, path: "Music/A/01.flac", bytes: 10)]),
            topLimit: -1)
        XCTAssertTrue(negativeLimit.largestFiles.isEmpty)
        XCTAssertTrue(negativeLimit.largestAlbums.isEmpty)
        XCTAssertEqual(negativeLimit.entriesBytes, 10)
    }

    func testLyricsSidecarsAreIncludedInTotalsKindCountsAlbumsAndTotalBytes() {
        let snap = DeviceSnapshot(
            entries: [
                entry(1, path: "Music/A/01.flac", bytes: 1_000),
                entry(2, path: "Podcasts/Show/ep1.mp3", bytes: 400,
                      kind: .podcasts),
            ],
            freeBytes: 0,
            lyricsEntries: [
                LyricsDeviceEntry(sourceHash: hash(99),
                                  path: "Music/A/01.lrc",
                                  bytes: 200,
                                  kind: .music),
                LyricsDeviceEntry(sourceHash: hash(98),
                                  path: "Podcasts/Show/ep1.lrc",
                                  bytes: 50,
                                  kind: .podcasts),
            ])
        let breakdown = StorageBreakdown.compute(
            snapshot: snap,
            coverFileSizes: ["cover.img": 300])

        // Lyrics are files on the volume: bytes, counts, per-kind totals,
        // album totals and the grand total include them under their kind.
        XCTAssertEqual(breakdown.entriesBytes, 1_650)
        XCTAssertEqual(breakdown.bytes(for: .music), 1_200)
        XCTAssertEqual(breakdown.fileCount(for: .music), 2)
        XCTAssertEqual(breakdown.bytes(for: .podcasts), 450)
        XCTAssertEqual(breakdown.fileCount(for: .podcasts), 2)
        XCTAssertEqual(breakdown.entryCount, 4)
        XCTAssertEqual(breakdown.coverBytes, 300)
        XCTAssertEqual(breakdown.coverFileCount, 1)
        XCTAssertEqual(breakdown.totalBytes, 1_950)
        XCTAssertEqual(breakdown.totalsByKind.values.reduce(0, +),
                       breakdown.entriesBytes)
        XCTAssertEqual(breakdown.kindTotals.map(\.fileCount).reduce(0, +),
                       breakdown.entryCount)

        XCTAssertEqual(breakdown.largestFiles.map(\.path), [
            "Music/A/01.flac",
            "Podcasts/Show/ep1.mp3",
            "Music/A/01.lrc",
            "Podcasts/Show/ep1.lrc",
        ])
        XCTAssertEqual(breakdown.largestFiles.map(\.kind),
                       [.music, .podcasts, .music, .podcasts])

        XCTAssertEqual(breakdown.largestAlbums.map(\.album), ["A", "Show"])
        XCTAssertEqual(breakdown.largestAlbums.map(\.bytes), [1_200, 450])
        XCTAssertEqual(breakdown.largestAlbums.map(\.fileCount), [2, 2])
        XCTAssertEqual(breakdown.largestAlbums.map(\.bytes).reduce(0, +),
                       breakdown.entriesBytes)
    }

    func testCustomAlbumResolverAlsoGroupsLyricSidecars() {
        let snap = DeviceSnapshot(
            entries: [entry(1, path: "Music/Disc 1/01.flac", bytes: 600)],
            freeBytes: 0,
            lyricsEntries: [
                LyricsDeviceEntry(sourceHash: hash(99),
                                  path: "Music/Disc 1/01.lrc",
                                  bytes: 100,
                                  kind: .music),
            ])
        let breakdown = StorageBreakdown.compute(
            snapshot: snap,
            albumResolver: { _ in "Double Album" })

        XCTAssertEqual(breakdown.largestAlbums.map(\.album), ["Double Album"])
        XCTAssertEqual(breakdown.largestAlbums.first?.bytes, 700)
        XCTAssertEqual(breakdown.largestAlbums.first?.fileCount, 2)
    }
}
