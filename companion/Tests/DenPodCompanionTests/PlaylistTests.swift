import XCTest
@testable import DenPodCompanion

final class PlaylistTests: XCTestCase {

    func testEncodeAndParseM3URoundTrip() throws {
        let playlist = DenPodPlaylist(
            name: "Late Night",
            trackPaths: [
                "/Music/Miles Davis/Kind of Blue/01 So What.flac",
                "Music\\Talk Talk\\Spirit of Eden\\01 The Rainbow.alac",
            ]
        )

        let text = try PlaylistCodec.encodeM3U(playlist)
        XCTAssertTrue(text.hasPrefix("#EXTM3U\n"))

        let withMetadata = "#EXTM3U\n#EXTINF:562,So What\nMusic/Miles Davis/Kind of Blue/01 So What.flac\n\nMusic/Talk Talk/Spirit of Eden/01 The Rainbow.alac\n"
        let parsed = try PlaylistCodec.parseM3U(withMetadata, name: "Late Night")
        XCTAssertEqual(parsed.trackPaths, [
            "Music/Miles Davis/Kind of Blue/01 So What.flac",
            "Music/Talk Talk/Spirit of Eden/01 The Rainbow.alac",
        ])
    }

    /// Playlist track paths are spelled NFD, segment by segment — the
    /// spelling HFS+ holds on the volume and the index paths are built
    /// with — so a composed name from a tagger matches its file
    /// byte-for-byte. Compared as UTF-8 bytes, because Swift's `==`
    /// treats the two spellings as one string.
    func testPlaylistTrackPathsAreDecomposedNFD() throws {
        let composed = "Music/Björk/Homogenic/Jóga.flac"
        let normalized = try PlaylistCodec.normalizeTrackPath(composed)
        XCTAssertEqual(
            Array(normalized.utf8),
            Array(composed.decomposedStringWithCanonicalMapping.utf8))

        let parsed = try PlaylistCodec.parseM3U(
            "#EXTM3U\nMusic/Björk/Homogenic/Jóga.flac\n", name: "Mix")
        XCTAssertEqual(
            parsed.trackPaths.map { Array($0.utf8) },
            [Array(composed.decomposedStringWithCanonicalMapping.utf8)])
    }

    func testRejectsPathTraversalAndBadNames() {
        XCTAssertThrowsError(try PlaylistCodec.normalizeTrackPath("../etc/passwd"))
        XCTAssertThrowsError(try PlaylistCodec.normalizeTrackPath("Music/../../secret.flac"))
        XCTAssertThrowsError(try PlaylistCodec.normalizeTrackPath("   "))
        XCTAssertThrowsError(try PlaylistCodec.sanitizeName("../bad"))
        XCTAssertThrowsError(try PlaylistCodec.sanitizeName("a/b"))
        XCTAssertThrowsError(try PlaylistCodec.sanitizeName(""))
    }

    func testPlaylistDirectorySyncCreatesUpdatesAndRemovesStaleFiles() throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodPlaylists-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let initial = [
            DenPodPlaylist(name: "Ambient", trackPaths: ["Music/Eno/01.flac"]),
            DenPodPlaylist(name: "Old", trackPaths: ["Music/Old/01.flac"]),
        ]
        try PlaylistDirectory.sync(initial, to: dir)

        let firstRead = try PlaylistDirectory.readAll(from: dir)
        XCTAssertEqual(firstRead.map(\.name), ["Ambient", "Old"])

        let updated = [
            DenPodPlaylist(name: "Ambient", trackPaths: ["Music/Eno/01.flac", "Music/Eno/02.flac"]),
            DenPodPlaylist(name: "Jazz", trackPaths: ["Music/Coltrane/01.alac"]),
        ]
        try PlaylistDirectory.sync(updated, to: dir)

        let secondRead = try PlaylistDirectory.readAll(from: dir)
        XCTAssertEqual(secondRead.map(\.name), ["Ambient", "Jazz"])
        XCTAssertEqual(secondRead.first?.trackPaths, ["Music/Eno/01.flac", "Music/Eno/02.flac"])
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: PlaylistDirectory.directoryURL(for: dir).appendingPathComponent("Old.m3u").path
        ))
    }

    // MARK: - unreadable playlists are thrown, never dropped (COMP-01)

    private func playlistTempDir() throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodPlaylistsBad-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    func testReadAllReturnsEmptyWhenPlaylistsDirectoryDoesNotExist() throws {
        let dir = try playlistTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        XCTAssertEqual(try PlaylistDirectory.readAll(from: dir), [])
    }

    /// A `.m3u` that is a directory is an existing playlist file that
    /// cannot be read as one: `readAll` throws rather than dropping it
    /// (a dropped playlist would be deleted by the next sync).
    func testReadAllThrowsOnUnreadablePlaylistFile() throws {
        let dir = try playlistTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let playlistsDir = PlaylistDirectory.directoryURL(for: dir)
        try FileManager.default.createDirectory(
            at: playlistsDir.appendingPathComponent("Broken.m3u"),
            withIntermediateDirectories: true)

        XCTAssertThrowsError(try PlaylistDirectory.readAll(from: dir)) { error in
            XCTAssertEqual(error as? PlaylistError, .readFailed("Broken.m3u"))
        }
    }

    func testReadAllThrowsInsteadOfDroppingABadFileBesideAGoodOne() throws {
        let dir = try playlistTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        try PlaylistDirectory.sync(
            [DenPodPlaylist(name: "Good", trackPaths: ["Music/a.flac"])], to: dir)
        let playlistsDir = PlaylistDirectory.directoryURL(for: dir)
        try FileManager.default.createDirectory(
            at: playlistsDir.appendingPathComponent("Broken.m3u8"),
            withIntermediateDirectories: true)

        XCTAssertThrowsError(try PlaylistDirectory.readAll(from: dir))
    }

    func testReadAllThrowsWhenPlaylistsPathIsAFile() throws {
        let dir = try playlistTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        try Data("not a directory".utf8).write(
            to: PlaylistDirectory.directoryURL(for: dir))

        XCTAssertThrowsError(try PlaylistDirectory.readAll(from: dir))
    }
}
