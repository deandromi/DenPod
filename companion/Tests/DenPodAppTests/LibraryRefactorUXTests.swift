// DenPod companion tests — the library refactor's P0 and UX guarantees.
//
// * A staged file imported from outside `~/Music` resolves through its exact
//   source URL so tags and cover art appear before the first sync.
// * Sort and filter preserve §7.5's unsorted tail invariant, and the browser
//   model memoizes its derived rows.
// * The catalog's caches are bounded LRUs rather than unbounded dictionaries.

import Foundation
import AppKit
import XCTest
@testable import DenPodApp
@testable import DenPodCompanion

@MainActor
final class LibraryRefactorUXTests: XCTestCase {

    private func hash(_ seed: String) -> ContentHash {
        var bytes = [UInt8](repeating: 0, count: 32)
        for (index, byte) in Array(seed.utf8).prefix(32).enumerated() {
            bytes[index] = byte
        }
        return ContentHash(bytes.map { String(format: "%02x", $0) }.joined())!
    }

    private func track(hash: ContentHash, path: String, bytes: UInt64 = 100) -> Track {
        Track(contentHash: hash,
              path: path,
              bytes: bytes,
              format: .flac,
              sampleRate: 44_100,
              bitDepth: 16)
    }

    // MARK: - P0: staged source URL outside ~/Music

    func testStagedSourceURLResolvesImportedFileOutsideMusicFolder() async throws {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodStagedSource-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        defer {
            LibraryMedia.resetCachesForTesting()
            try? FileManager.default.removeItem(at: directory)
        }
        LibraryMedia.resetCachesForTesting()

        let name = "Imported Outside \(UUID().uuidString).flac"
        let source = directory.appendingPathComponent(name)
        try Data("readable-but-not-really-audio".utf8).write(to: source)

        let imported = track(hash: hash("staged-outside-music"),
                             path: "Music/\(name)",
                             bytes: 29)

        // The staged path has no file beside the device or in ~/Music; only the
        // exact source URL identifies the Mac file.
        let resolved = LibraryMedia.fileURL(for: imported,
                                            deviceRoot: nil,
                                            sourceURL: source)
        XCTAssertEqual(resolved?.resolvingSymlinksInPath().path,
                       source.resolvingSymlinksInPath().path)
        XCTAssertNil(LibraryMedia.fileURL(for: imported,
                                          deviceRoot: nil,
                                          sourceURL: nil),
                     "without the staged source URL the imported file is unreachable")

        _ = await LibraryMedia.facts(for: imported,
                                     deviceRoot: nil,
                                     sourceURL: source)
        XCTAssertEqual(LibraryMedia.factsCacheCountForTesting, 1,
                       "the reachable staged source is read and cached")

        LibraryMedia.resetCachesForTesting()
        let loaded = await LibraryMedia.allFacts(
            for: [imported],
            deviceRoot: nil,
            sourceURLs: [imported.contentHash: source]
        )
        XCTAssertEqual(loaded.count, 1)
        XCTAssertNotNil(loaded[imported.contentHash])
        XCTAssertEqual(LibraryMedia.factsCacheCountForTesting, 1,
                       "allFacts forwards the staged source URL map")
    }

    // MARK: - Sort and filter

    func testSortAndFilterPreserveUnsortedTailAndMemoize() {
        let hashA = hash("library-sort-a")
        let hashB = hash("library-sort-b")
        let hashC = hash("library-sort-c")
        let trackA = track(hash: hashA, path: "Music/zeta.flac", bytes: 300)
        let trackB = track(hash: hashB, path: "Music/alpha.flac", bytes: 100)
        // Alphabetically early, byte-size huge: still the tail by §7.5.
        let trackC = track(hash: hashC, path: "Music/Unknown//Unsorted/aaa.flac",
                           bytes: 999)
        let facts: [ContentHash: TrackFacts] = [
            hashA: TrackFacts(
                metadata: TrackMetadata(title: "Zeta", artist: "Alpha",
                                        album: "First", hasEmbeddedCover: true),
                bitrateKbps: 900),
            hashB: TrackFacts(
                metadata: TrackMetadata(title: "Alpha", artist: "Beta",
                                        album: "Second", hasEmbeddedCover: false),
                bitrateKbps: 700),
            hashC: .empty
        ]
        let tracks = [trackA, trackB, trackC]

        let model = LibraryBrowserModel()
        let base = LibraryBrowserModel.Request(
            section: .tracks,
            tracks: tracks,
            facts: facts,
            sort: .title)
        model.update(base)
        XCTAssertEqual(model.displayedRows.map(\.title), ["Alpha", "Zeta", "aaa"])
        XCTAssertEqual(model.displayedRows.last?.isUnsorted, true)
        XCTAssertEqual(model.recomputeCountForTesting, 1)

        // Identical request is memoized and does not rebuild.
        XCTAssertFalse(model.update(base))
        XCTAssertEqual(model.recomputeCountForTesting, 1)

        model.update(LibraryBrowserModel.Request(
            section: .tracks, tracks: tracks, facts: facts, sort: .fileSize))
        XCTAssertEqual(model.displayedRows.map(\.title), ["Zeta", "Alpha", "aaa"],
                       "file-size sort still leaves the unsorted place last")
        XCTAssertEqual(model.displayedRows.last?.isUnsorted, true)

        model.update(LibraryBrowserModel.Request(
            section: .tracks, tracks: tracks, facts: facts, sort: .artist))
        XCTAssertEqual(model.displayedRows.map(\.title), ["Zeta", "Alpha", "aaa"])
        XCTAssertEqual(model.displayedRows.last?.isUnsorted, true)

        model.update(LibraryBrowserModel.Request(
            section: .tracks, tracks: tracks, facts: facts, sort: .album))
        XCTAssertEqual(model.displayedRows.map(\.title), ["Zeta", "Alpha", "aaa"])
        XCTAssertEqual(model.displayedRows.last?.isUnsorted, true)

        model.update(LibraryBrowserModel.Request(
            section: .tracks, tracks: tracks, facts: facts, sort: .title,
            filter: .staged, stagedHashes: [hashA]))
        XCTAssertEqual(model.displayedRows.map(\.title), ["Zeta"])

        model.update(LibraryBrowserModel.Request(
            section: .tracks, tracks: tracks, facts: facts, sort: .title,
            filter: .onDevice, deviceHashes: [hashB]))
        XCTAssertEqual(model.displayedRows.map(\.title), ["Alpha"])

        model.update(LibraryBrowserModel.Request(
            section: .tracks, tracks: tracks, facts: facts, sort: .title,
            filter: .pending, pendingHashes: [hashA]))
        XCTAssertEqual(model.displayedRows.map(\.title), ["Zeta"])

        model.update(LibraryBrowserModel.Request(
            section: .tracks, tracks: tracks, facts: facts, sort: .title,
            filter: .unsorted))
        XCTAssertEqual(model.displayedRows.map(\.title), ["aaa"])

        model.update(LibraryBrowserModel.Request(
            section: .tracks, tracks: tracks, facts: facts, sort: .title,
            filter: .missingCover, missingCoverHashes: [hashB]))
        XCTAssertEqual(model.displayedRows.map(\.title), ["Alpha"])
    }

    // MARK: - Bounded LRU catalog

    func testLibraryCatalogEvictsLeastRecentlyUsedEntries() {
        let catalog = LibraryCatalog(factsCapacity: 2, artworkCapacity: 1)
        let hashA = hash("lru-a")
        let hashB = hash("lru-b")
        let hashC = hash("lru-c")

        catalog.storeFacts(.empty, for: hashA)
        catalog.storeFacts(.empty, for: hashB)
        XCTAssertEqual(catalog.factsCount, 2)

        // Touch A so B becomes the least recently used entry.
        XCTAssertNotNil(catalog.cachedFacts(for: hashA))
        catalog.storeFacts(.empty, for: hashC)

        XCTAssertEqual(catalog.factsCount, 2)
        XCTAssertNil(catalog.cachedFacts(for: hashB),
                     "least recently used entry is evicted at the capacity")
        XCTAssertNotNil(catalog.cachedFacts(for: hashA))
        XCTAssertNotNil(catalog.cachedFacts(for: hashC))

        let imageA = NSImage(size: NSSize(width: 1, height: 1))
        let imageB = NSImage(size: NSSize(width: 1, height: 1))
        catalog.storeArtwork(imageA, for: hashA)
        catalog.storeArtwork(imageB, for: hashB)
        XCTAssertEqual(catalog.artworkCount, 1)
        XCTAssertNil(catalog.cachedArtwork(for: hashA))
        XCTAssertNotNil(catalog.cachedArtwork(for: hashB))
    }
}
