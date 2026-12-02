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
}
