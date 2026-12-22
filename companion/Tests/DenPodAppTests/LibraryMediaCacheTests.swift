// DenPod companion tests — the library media caches hold only positive answers.
//
// A static cache that remembers a miss makes the miss permanent: a track whose
// file was unreachable at that moment (the device unmounted, the path moved)
// would never be read again, even after a reconnect, because nothing ever
// asks a second time. These tests pin that misses are never cached, that a
// later reachable read is not blocked by an earlier miss, and that reachable
// reads still are cached. All temp-directory work: no cable, no device.

import Foundation
import XCTest
@testable import DenPodApp
@testable import DenPodCompanion

@MainActor
final class LibraryMediaCacheTests: XCTestCase {

    /// Each test builds its own directory here, on the main actor: XCTest's
    /// setUp/tearDown hooks are nonisolated, so no main-actor state (this
    /// suite's directory, LibraryMedia's caches) is touched from them.
    private func makeTemporaryDirectory() throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodLibraryMedia-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        LibraryMedia.resetCachesForTesting()
        return dir
    }

    private func track(_ name: String, hashCharacter: String) -> Track {
        Track(contentHash: ContentHash(String(repeating: hashCharacter, count: 64))!,
              path: "Music/\(name)",
              bytes: 100,
              format: .flac,
              sampleRate: 44_100,
              bitDepth: 16)
    }

    /// An unreachable file reports empty facts for display, but the miss must
    /// not enter the static cache — otherwise the emptiness would outlive the
    /// condition that caused it.
    func testAMissIsNeverCached() async throws {
        let dir = try makeTemporaryDirectory()
        defer {
            LibraryMedia.resetCachesForTesting()
            try? FileManager.default.removeItem(at: dir)
        }
        let missing = track("denpod-missing-\(UUID().uuidString).flac",
                            hashCharacter: "a")

        let facts = await LibraryMedia.facts(for: missing, deviceRoot: dir)
        XCTAssertEqual(facts, .empty)
        XCTAssertEqual(LibraryMedia.factsCacheCountForTesting, 0,
                       "an unreachable file must not be cached as a fact")

        let artwork = await LibraryMedia.artwork(for: missing, deviceRoot: dir)
        XCTAssertNil(artwork)
        XCTAssertEqual(LibraryMedia.artworkCacheCountForTesting, 0,
                       "a miss must not enter the artwork cache either")
    }

    /// The same track asked again after its file appears must be read fresh:
    /// a sticky miss cache would keep returning the first answer forever.
    func testAMissDoesNotBlockALaterReachableRead() async throws {
        let dir = try makeTemporaryDirectory()
        defer {
            LibraryMedia.resetCachesForTesting()
            try? FileManager.default.removeItem(at: dir)
        }
        let name = "denpod-present-\(UUID().uuidString).flac"
        let track = track(name, hashCharacter: "b")

        _ = await LibraryMedia.facts(for: track, deviceRoot: dir)
        XCTAssertEqual(LibraryMedia.factsCacheCountForTesting, 0)

        let fileURL = dir.appendingPathComponent("Music", isDirectory: true)
            .appendingPathComponent(name)
        try FileManager.default.createDirectory(
            at: fileURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data("not really audio".utf8).write(to: fileURL)

        _ = await LibraryMedia.facts(for: track, deviceRoot: dir)
        XCTAssertEqual(LibraryMedia.factsCacheCountForTesting, 1,
                       "a reachable read is cached; an earlier miss must not block it")
    }

    /// Positive answers are still cached: the second ask costs no read.
    func testAReachableReadIsCached() async throws {
        let dir = try makeTemporaryDirectory()
        defer {
            LibraryMedia.resetCachesForTesting()
            try? FileManager.default.removeItem(at: dir)
        }
        let name = "denpod-cached-\(UUID().uuidString).flac"
        let track = track(name, hashCharacter: "c")
        let fileURL = dir.appendingPathComponent("Music", isDirectory: true)
            .appendingPathComponent(name)
        try FileManager.default.createDirectory(
            at: fileURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data("not really audio".utf8).write(to: fileURL)

        _ = await LibraryMedia.facts(for: track, deviceRoot: dir)
        XCTAssertEqual(LibraryMedia.factsCacheCountForTesting, 1)
        _ = await LibraryMedia.facts(for: track, deviceRoot: dir)
        XCTAssertEqual(LibraryMedia.factsCacheCountForTesting, 1,
                       "the cached answer is served without growing the cache")
    }
}
