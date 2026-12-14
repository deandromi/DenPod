// DenPod companion tests — playlist editing helpers and M3U transfer.

import XCTest
@testable import DenPodCompanion

final class PlaylistTransferTests: XCTestCase {

    private func temporaryDirectory() throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodPlaylistTransfer-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir,
                                                withIntermediateDirectories: true)
        return dir
    }

    private func utf8Bytes(_ string: String) -> [UInt8] {
        Array(string.utf8)
    }

    // MARK: - DenPodPlaylist helpers

    func testPlaylistAddRemoveReorderAndRename() throws {
        var playlist = DenPodPlaylist(name: "  Mix  ")
        XCTAssertEqual(playlist.id, "Mix")
        XCTAssertEqual(playlist.name, "Mix")

        let composed = "Music/Björk/Homogenic/Jóga.flac"
        XCTAssertTrue(try playlist.addTrack(composed))
        XCTAssertEqual(playlist.trackPaths.count, 1)
        XCTAssertEqual(utf8Bytes(playlist.trackPaths[0]),
                       utf8Bytes(composed.decomposedStringWithCanonicalMapping))
        XCTAssertFalse(try playlist.addTrack(composed),
                       "same path in composed spelling is a duplicate after NFD")
        XCTAssertTrue(try playlist.addTrack("Music/Björk/Homogenic/Bachelorette.flac"))
        XCTAssertTrue(try playlist.addTrack("Music/Björk/Homogenic/All Is Full of Love.flac"))
        XCTAssertThrowsError(try playlist.addTrack("../escape.flac"))

        XCTAssertEqual(playlist.trackPaths.count, 3)
        XCTAssertTrue(playlist.removeTrack(at: 1))
        XCTAssertEqual(playlist.trackPaths.count, 2)
        XCTAssertFalse(playlist.removeTrack(at: 99))

        let first = playlist.trackPaths[0]
        let last = playlist.trackPaths[1]
        XCTAssertTrue(playlist.moveTrack(from: 0, to: 1))
        XCTAssertEqual(playlist.trackPaths, [last, first])
        XCTAssertFalse(playlist.moveTrack(from: 0, to: 0))
        XCTAssertFalse(playlist.moveTrack(from: 0, to: 5))

        // removeTrack(path:) normalises composed input to the stored NFD path.
        XCTAssertTrue(playlist.removeTrack(path: composed))
        XCTAssertEqual(playlist.trackPaths, [last])
        XCTAssertFalse(playlist.removeTrack(path: composed))

        try playlist.rename(to: "  Road Trip  ")
        XCTAssertEqual(playlist.name, "Road Trip")
        XCTAssertEqual(playlist.id, "Road Trip", "derived id follows the name")
        XCTAssertThrowsError(try playlist.rename(to: "../bad"))

        let renamed = try playlist.renamed(to: "Night")
        XCTAssertEqual(renamed.name, "Night")
        XCTAssertEqual(playlist.name, "Road Trip")
    }

    func testCustomPlaylistIDStaysStableAcrossRename() throws {
        var playlist = DenPodPlaylist(id: "stable-id", name: "Old",
                                      trackPaths: ["Music/a.flac"])
        try playlist.rename(to: "New")
        XCTAssertEqual(playlist.id, "stable-id")
        XCTAssertEqual(playlist.name, "New")
    }

    func testReplaceTrackPathFollowsARenamedFile() throws {
        var playlist = DenPodPlaylist(name: "Mix", trackPaths: [
            "Music/old.flac",
            "Music/Björk/Homogenic/Jóga.flac",
        ])
        XCTAssertTrue(try playlist.replaceTrackPath(
            "Music/Björk/Homogenic/Jóga.flac",
            with: "Music/Björk/Homogenic/Joga (Remastered).flac"))
        XCTAssertEqual(utf8Bytes(playlist.trackPaths[1]),
                       utf8Bytes("Music/Björk/Homogenic/Joga (Remastered).flac"
                           .decomposedStringWithCanonicalMapping))
        XCTAssertFalse(try playlist.replaceTrackPath("Music/missing.flac",
                                                     with: "Music/new.flac"))
        XCTAssertThrowsError(try playlist.replaceTrackPath("Music/old.flac",
                                                           with: "../bad.flac"))
    }

    // MARK: - DenPodPlaylistStore

    func testPlaylistStoreAddsRenamesRemovesAndEditsTracks() throws {
        var store = DenPodPlaylistStore()
        let jazz = try store.add(name: "jazz", trackPaths: [
            "Music/Coltrane/01.alac",
            "Music/Miles/01.flac",
        ])
        let ambient = try store.add(name: "Ambient", trackPaths: ["Music/Eno/01.flac"])
        XCTAssertEqual(store.playlists.map(\.name), ["Ambient", "jazz"],
                       "playlists sort case-insensitively")

        XCTAssertThrowsError(try store.add(name: "JAZZ")) {
            XCTAssertEqual($0 as? PlaylistError, .duplicatePlaylistName("JAZZ"))
        }
        XCTAssertThrowsError(try store.add(name: "../bad")) {
            XCTAssertEqual($0 as? PlaylistError, .invalidPlaylistName("../bad"))
        }

        XCTAssertTrue(store.playlists.contains(jazz))
        XCTAssertEqual(store.playlist(id: "Ambient"), ambient)
        XCTAssertEqual(store.playlist(named: "JAZZ"), jazz)

        XCTAssertTrue(try store.addTrack("Music/Miles/02.flac", toPlaylist: "jazz"))
        XCTAssertFalse(try store.addTrack("Music/Miles/02.flac", toPlaylist: "jazz"))
        XCTAssertFalse(try store.addTrack("Music/x.flac", toPlaylist: "missing"))
        XCTAssertTrue(store.moveTrack(inPlaylist: "jazz", from: 2, to: 0))
        XCTAssertEqual(store.playlist(id: "jazz")?.trackPaths,
                       ["Music/Miles/02.flac", "Music/Coltrane/01.alac",
                        "Music/Miles/01.flac"])
        XCTAssertTrue(store.removeTrack(at: 1, fromPlaylist: "jazz"))
        XCTAssertTrue(try store.removeTrack("Music/Miles/01.flac", fromPlaylist: "jazz"))
        XCTAssertFalse(try store.removeTrack("Music/none.flac", fromPlaylist: "jazz"))

        XCTAssertTrue(try store.renameTrackPath(inPlaylist: "Ambient",
                                               from: "Music/Eno/01.flac",
                                               to: "Music/Eno/01 (Edit).flac"))
        XCTAssertEqual(store.playlist(id: "Ambient")?.trackPaths,
                       ["Music/Eno/01 (Edit).flac"])

        XCTAssertTrue(try store.renamePlaylist(id: "jazz", to: "Late Night Jazz"))
        XCTAssertEqual(store.playlist(id: "Late Night Jazz")?.name,
                       "Late Night Jazz")
        XCTAssertNil(store.playlist(id: "jazz"))
        XCTAssertEqual(store.playlists.map(\.name),
                       ["Ambient", "Late Night Jazz"])
        XCTAssertThrowsError(try store.renamePlaylist(id: "Late Night Jazz",
                                                      to: "ambient")) {
            XCTAssertEqual($0 as? PlaylistError, .duplicatePlaylistName("ambient"))
        }
        XCTAssertFalse(try store.renamePlaylist(id: "missing", to: "X"))

        XCTAssertTrue(store.removePlaylist(id: "Ambient"))
        XCTAssertFalse(store.removePlaylist(id: "Ambient"))
        XCTAssertEqual(store.playlists.map(\.name), ["Late Night Jazz"])
    }

    // MARK: - M3U import/export

    func testParseM3UToleratesCommentsExtInfBOMAndNormalizesNFD() throws {
        let text = "\u{FEFF}#EXTM3U\r\n"
            + "# comment line\r\n"
            + "#EXTINF:562,So What\r\n"
            + "\r\n"
            + "/Music/Miles Davis/Kind of Blue/01 So What.flac\r\n"
            + "Music\\Björk\\Homogenic\\Jóga.flac\r\n"
            + "#EXTINF:-1,Live\r\n"
            + "Music/Talk Talk/Spirit of Eden/01 The Rainbow.alac\r\n"

        let parsed = try PlaylistTransfer.parseM3U(text, name: "Late Night")
        XCTAssertEqual(parsed.name, "Late Night")
        XCTAssertEqual(parsed.trackPaths.count, 3)
        XCTAssertEqual(parsed.trackPaths[0],
                       "Music/Miles Davis/Kind of Blue/01 So What.flac")
        XCTAssertEqual(utf8Bytes(parsed.trackPaths[1]),
                       utf8Bytes("Music/Björk/Homogenic/Jóga.flac"
                           .decomposedStringWithCanonicalMapping))
        XCTAssertEqual(parsed.trackPaths[2],
                       "Music/Talk Talk/Spirit of Eden/01 The Rainbow.alac")
    }

    func testParseSkipsOrRejectsUnsafeLinesAccordingToFlag() throws {
        let text = "#EXTM3U\n../escape.flac\nMusic/good.flac\n"
        let tolerant = try PlaylistTransfer.parseM3U(text, name: "Mix")
        XCTAssertEqual(tolerant.trackPaths, ["Music/good.flac"])

        XCTAssertThrowsError(try PlaylistTransfer.parseM3U(
            text, name: "Mix", skipInvalidLines: false)) {
            XCTAssertEqual($0 as? PlaylistError, .unsafeTrackPath("../escape.flac"))
        }

        XCTAssertThrowsError(try PlaylistTransfer.parseM3U(
            data: Data([0xFF, 0xFE, 0x00]), name: "Broken")) {
            XCTAssertEqual($0 as? PlaylistError, .readFailed("Broken"))
        }
    }

    func testExportIsCompatibleWithPlaylistDirectoryAndUTF8RoundTrip() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }

        let playlist = DenPodPlaylist(name: "Mix", trackPaths: [
            "/Music/Björk/Homogenic/Jóga.flac",
            "Music\\Talk Talk\\Spirit of Eden\\01 The Rainbow.alac",
        ])
        let exported = try PlaylistTransfer.exportM3U(playlist)
        XCTAssertTrue(exported.hasPrefix("#EXTM3U\n"))
        XCTAssertTrue(exported.hasSuffix("\n"))
        let lines = exported.split(separator: "\n", omittingEmptySubsequences: false)
        XCTAssertEqual(lines.count, 4)
        let exportedPaths = exported.split(separator: "\n").dropFirst()
        XCTAssertEqual(exportedPaths.count, 2)
        for path in exportedPaths {
            XCTAssertFalse(path.hasPrefix("/"))
            XCTAssertFalse(path.contains("\\"))
        }

        // Device directory sync reads the same bytes back identically.
        try PlaylistDirectory.sync([playlist], to: dir)
        let deviceFile = PlaylistDirectory.directoryURL(for: dir)
            .appendingPathComponent("Mix.m3u")
        XCTAssertEqual(try Data(contentsOf: deviceFile),
                       Data(exported.utf8))
        let dirRead = try PlaylistDirectory.readAll(from: dir)
        XCTAssertEqual(dirRead, [DenPodPlaylist(name: "Mix",
                                                trackPaths: playlist.trackPaths
                                                    .map { $0.hasPrefix("/")
                                                        ? String($0.dropFirst())
                                                        : $0.replacingOccurrences(of: "\\", with: "/") }
                                                    .map { $0.decomposedStringWithCanonicalMapping })])

        // File export + import round trip in a user-chosen location.
        let fileURL = dir.appendingPathComponent("Exports/Road Trip.m3u8")
        try PlaylistTransfer.export(playlist, to: fileURL)
        let imported = try PlaylistTransfer.importM3U(from: fileURL)
        XCTAssertEqual(imported.name, "Road Trip")
        XCTAssertEqual(imported.trackPaths, dirRead[0].trackPaths)

        let named = try PlaylistTransfer.importM3U(from: fileURL, name: "Custom")
        XCTAssertEqual(named.name, "Custom")
        XCTAssertEqual(named.trackPaths, imported.trackPaths)
    }

    func testImportReadFailureAndInvalidUTF8ThrowReadFailed() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }

        let missing = dir.appendingPathComponent("Missing.m3u")
        XCTAssertThrowsError(try PlaylistTransfer.importM3U(from: missing)) {
            XCTAssertEqual($0 as? PlaylistError, .readFailed("Missing.m3u"))
        }

        let invalid = dir.appendingPathComponent("Invalid.m3u")
        try Data([0xFF, 0xFE, 0x00]).write(to: invalid)
        XCTAssertThrowsError(try PlaylistTransfer.importM3U(from: invalid)) {
            XCTAssertEqual($0 as? PlaylistError, .readFailed("Invalid.m3u"))
        }
    }
}
