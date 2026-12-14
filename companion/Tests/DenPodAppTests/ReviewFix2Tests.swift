// DenPod companion app tests — path-qualified library row identity and
// duplicate-content-hash selection disambiguation.

import XCTest
@testable import DenPodApp
import DenPodCompanion

final class ReviewFix2Tests: XCTestCase {

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func track(_ value: Int, path: String) -> Track {
        Track(contentHash: hash(value), path: path, bytes: 1_000,
              format: .flac, sampleRate: 44_100, bitDepth: 16)
    }

    func testTrackRowIDsAreUniqueAcrossDuplicateContentHashesAtDifferentPaths() {
        let first = track(1, path: "Music/Duplicate A.flac")
        let second = track(1, path: "Music/Duplicate B.flac")

        let firstID = DenPodLibraryRowIdentity.trackID(for: first)
        let secondID = DenPodLibraryRowIdentity.trackID(for: second)

        XCTAssertNotEqual(firstID, secondID,
                          "two device paths with one hash need distinct row ids")
        XCTAssertTrue(firstID.contains(hash(1).hex))
        XCTAssertTrue(secondID.contains(hash(1).hex))
        XCTAssertTrue(firstID.contains(SyncPlanner.foldedDevicePath(first.path)))
        XCTAssertTrue(secondID.contains(SyncPlanner.foldedDevicePath(second.path)))
    }

    func testExplicitRowSelectionDoesNotHighlightDuplicateHashSibling() {
        let selected = track(1, path: "Music/Duplicate B.flac")
        let sibling = track(1, path: "Music/Duplicate A.flac")
        let selectedID = DenPodLibraryRowIdentity.trackID(for: selected)

        XCTAssertTrue(DenPodLibraryRowIdentity.isSelected(
            rowID: selectedID,
            rowTracks: [selected],
            selectedRowID: selectedID,
            storeSelectedTrackID: hash(1).hex,
            selectedTrackPath: selected.path))
        XCTAssertFalse(DenPodLibraryRowIdentity.isSelected(
            rowID: DenPodLibraryRowIdentity.trackID(for: sibling),
            rowTracks: [sibling],
            selectedRowID: selectedID,
            storeSelectedTrackID: hash(1).hex,
            selectedTrackPath: selected.path))
    }

    func testStoreHashSelectionUsesKnownPathToPickExactlyOneDuplicateRow() {
        let first = track(1, path: "Music/Duplicate A.flac")
        let second = track(1, path: "Music/Duplicate B.flac")
        let firstID = DenPodLibraryRowIdentity.trackID(for: first)
        let secondID = DenPodLibraryRowIdentity.trackID(for: second)

        XCTAssertFalse(DenPodLibraryRowIdentity.isSelected(
            rowID: firstID,
            rowTracks: [first],
            selectedRowID: nil,
            storeSelectedTrackID: hash(1).hex,
            selectedTrackPath: second.path))
        XCTAssertTrue(DenPodLibraryRowIdentity.isSelected(
            rowID: secondID,
            rowTracks: [second],
            selectedRowID: nil,
            storeSelectedTrackID: hash(1).hex,
            selectedTrackPath: "MUSIC/DUPLICATE B.FLAC"),
            "path match folds case and Unicode composition like the volume")
        XCTAssertTrue(DenPodLibraryRowIdentity.matches(
            track: second,
            contentHashID: hash(1).hex,
            selectedPath: "music/duplicate b.flac"))
        XCTAssertFalse(DenPodLibraryRowIdentity.matches(
            track: second,
            contentHashID: hash(2).hex,
            selectedPath: "music/duplicate b.flac"))
    }
}
