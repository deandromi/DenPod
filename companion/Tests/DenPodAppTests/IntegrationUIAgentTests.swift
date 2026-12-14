// DenPod companion app tests — the small pure decisions behind the integration
// UI: dropped-file URL resolution, section-to-kind mapping, removal wording and
// pending-removal path folding.

import XCTest
@testable import DenPodApp
import DenPodCompanion

final class IntegrationUIAgentTests: XCTestCase {

    // MARK: - Dropped file URLs

    func testDroppedFileURLsAcceptFileFormsAndRejectRemoteOrRelativeStrings() {
        let fileURL = URL(fileURLWithPath: "/tmp/DenPodTest/song.flac")
        XCTAssertEqual(DenPodDroppedFileURLs.fileURL(from: fileURL)?.path,
                       fileURL.path)
        XCTAssertEqual(DenPodDroppedFileURLs.fileURL(from: fileURL as NSURL)?.path,
                       fileURL.path)
        XCTAssertEqual(
            DenPodDroppedFileURLs.fileURL(fromString: fileURL.absoluteString)?.path,
            fileURL.path)
        XCTAssertEqual(
            DenPodDroppedFileURLs.fileURL(fromString: "  /tmp/DenPodTest/folder  ")?.path,
            "/tmp/DenPodTest/folder")
        XCTAssertEqual(
            DenPodDroppedFileURLs.fileURL(from: Data(fileURL.absoluteString.utf8))?.path,
            fileURL.path)
        XCTAssertEqual(
            DenPodDroppedFileURLs.fileURL(from: fileURL.absoluteString)?.path,
            fileURL.path)

        XCTAssertNil(DenPodDroppedFileURLs.fileURL(fromString: "https://example.com/a.mp3"))
        XCTAssertNil(DenPodDroppedFileURLs.fileURL(fromString: "relative/song.flac"))
        XCTAssertNil(DenPodDroppedFileURLs.fileURL(fromString: "   "))
        XCTAssertNil(DenPodDroppedFileURLs.fileURL(from: nil))
    }

    // MARK: - Section presentation

    func testSectionKindsMatchLibraryKinds() {
        XCTAssertEqual(DenPodLibraryPresentation.sectionKind(for: .albums), .music)
        XCTAssertEqual(DenPodLibraryPresentation.sectionKind(for: .artists), .music)
        XCTAssertEqual(DenPodLibraryPresentation.sectionKind(for: .tracks), .music)
        XCTAssertEqual(DenPodLibraryPresentation.sectionKind(for: .podcasts), .podcasts)
        XCTAssertEqual(DenPodLibraryPresentation.sectionKind(for: .audiobooks), .audiobooks)
        XCTAssertEqual(DenPodLibraryPresentation.sectionKind(for: .games), .games)
        XCTAssertNil(DenPodLibraryPresentation.sectionKind(for: .playlists))
        XCTAssertNil(DenPodLibraryPresentation.sectionKind(for: .history))
        XCTAssertNil(DenPodLibraryPresentation.sectionKind(for: .settings))
        XCTAssertNil(DenPodLibraryPresentation.sectionKind(for: .updatesAndRepair))

        XCTAssertEqual(DenPodLibraryPresentation.importKind(for: .podcasts), .podcasts)
        XCTAssertEqual(DenPodLibraryPresentation.importKind(for: .audiobooks), .audiobooks)
        XCTAssertEqual(DenPodLibraryPresentation.importKind(for: .games), .games)
        XCTAssertEqual(DenPodLibraryPresentation.importKind(for: .albums), .music)
        XCTAssertEqual(DenPodLibraryPresentation.importKind(for: .playlists), .music)
    }

    func testRemovalLabelsNeverCallDeviceOnlyItemsStaged() {
        let staged = makeTrack(path: "Music/Staged.flac", fill: 0x01)
        let device = makeTrack(path: "Music/Device.flac", fill: 0x02)

        let stagedOnly = LibrarySelection.track(staged)
        let deviceOnly = LibrarySelection.track(device)
        let mixed = LibrarySelection.album(title: "Album", artist: "Artist",
                                           tracks: [staged, device])

        XCTAssertEqual(
            DenPodLibraryPresentation.removalLabel(for: stagedOnly) { _ in true },
            "Remove from Staging")
        XCTAssertEqual(
            DenPodLibraryPresentation.removalLabel(for: deviceOnly) { _ in false },
            "Remove from Device")
        XCTAssertEqual(
            DenPodLibraryPresentation.removalLabel(for: mixed) { $0 == staged },
            "Remove Album")
        XCTAssertEqual(
            DenPodLibraryPresentation.removalLabel(
                for: .artist(name: "Artist", tracks: [device])) { _ in false },
            "Remove Artist from Device")
    }

    func testPendingRemovalMatchingFoldsCaseAndUnicodeComposition() {
        let nfcPath = "Music/Caf\u{00E9}.flac"
        let nfdPath = "Music/Cafe\u{0301}.flac"
        let track = makeTrack(path: nfcPath, fill: 0x03)

        XCTAssertTrue(DenPodLibraryPresentation.isRemovalScheduled(
            track, pendingPaths: [nfdPath]))
        XCTAssertTrue(DenPodLibraryPresentation.isRemovalScheduled(
            track, pendingPaths: ["music/caf\u{00E9}.FLAC"]))
        XCTAssertFalse(DenPodLibraryPresentation.isRemovalScheduled(
            track, pendingPaths: []))
        XCTAssertFalse(DenPodLibraryPresentation.isRemovalScheduled(
            track, pendingPaths: ["Music/Other.flac"]))
    }

    // MARK: - Helpers

    private func makeTrack(path: String, fill: UInt8) -> Track {
        Track(
            contentHash: ContentHash.of(data: Data([fill])),
            path: path,
            bytes: 1,
            format: .flac,
            sampleRate: 44_100,
            bitDepth: 16,
            kind: .music
        )
    }
}
