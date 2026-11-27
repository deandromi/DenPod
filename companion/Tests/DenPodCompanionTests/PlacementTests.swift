// DenPod companion — `Unknown//Unsorted`, against §7.5.
//
// The cases are the two halves of the sentence: files with no metadata are
// *placed*, never rejected; and the place they are put in is the end of every
// list, not a spot the alphabet happens to leave them in.
//
// The exhaustive switch in `testThereIsNoRejectedCase` is a compile-time check
// with a test around it: if someone adds a third case to `Placement` — a
// `.rejected`, a `.hidden` — this suite stops compiling, and the build says why.

import XCTest
@testable import DenPodCompanion

final class PlacementTests: XCTestCase {

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    // MARK: - the file that says nothing is placed, not rejected

    func testAFileWithNothingAtAllGoesToTheOnePlace() {
        let metadata = TrackMetadata()
        XCTAssertTrue(metadata.isEmpty)
        XCTAssertEqual(placement(of: metadata), .unsorted)
        XCTAssertEqual(placement(of: metadata).folder, "Unknown//Unsorted")
    }

    func testThePlaceIsSpelledWithTheDoubledSlash() {
        // §7.5 spells it `Unknown//Unsorted`: the artist `Unknown`, the album
        // `Unsorted`. A single slash would be a different folder name.
        XCTAssertEqual(unsortedFolder, "Unknown//Unsorted")
        XCTAssertTrue(unsortedFolder.contains("//"))
    }

    func testATitleAloneIsEnoughToBeTagged() {
        XCTAssertEqual(placement(of: TrackMetadata(title: "Untitled")),
                       .tagged(artist: nil, album: nil))
    }

    func testACoverAloneIsEnoughToBeTagged() {
        // A file with art but no text still has something to show, so it is not
        // §7.5's "no metadata at all".
        let metadata = TrackMetadata(hasEmbeddedCover: true)
        XCTAssertFalse(metadata.isEmpty)
        XCTAssertEqual(placement(of: metadata), .tagged(artist: nil, album: nil))
    }

    func testBlankTagsAreMissingTags() {
        let metadata = TrackMetadata(title: "   ", artist: "", album: "\n")
        XCTAssertTrue(metadata.isEmpty)
        XCTAssertEqual(placement(of: metadata), .unsorted)
    }

    func testATaggedFileDoesNotGetAFolderFromHere() {
        // §9 owns where a tagged record is filed; this module decides only the
        // unsorted case.
        XCTAssertNil(placement(of: TrackMetadata(artist: "A", album: "B")).folder)
    }

    func testThereIsNoRejectedCase() {
        // Exhaustive: adding a case to `Placement` breaks this switch.
        for metadata in [TrackMetadata(), TrackMetadata(title: "T")] {
            switch placement(of: metadata) {
            case .unsorted:
                XCTAssertTrue(metadata.isEmpty)
            case .tagged:
                XCTAssertFalse(metadata.isEmpty)
            }
        }
    }

    // MARK: - the place sorts to the very end

    func testUnsortedComesAfterTheAlphabet() {
        let unsorted = TrackMetadata()
        let zzz = TrackMetadata(title: "Zzz", artist: "Zzz", album: "Zzz")
        XCTAssertGreaterThan(unsorted.sortOrder, zzz.sortOrder)
        XCTAssertLessThan(zzz.sortOrder, unsorted.sortOrder)
    }

    func testEveryTaggedFileComesBeforeEveryUnsortedOne() {
        let library = [
            TrackMetadata(),
            TrackMetadata(title: "Zzz", artist: "Zzz", album: "Zzz"),
            TrackMetadata(),
            TrackMetadata(title: "A", artist: "A", album: "A"),
        ]
        let sorted = library.sorted { $0.sortOrder < $1.sortOrder }
        XCTAssertEqual(sorted.map { placement(of: $0).isUnsorted },
                       [false, false, true, true])
        XCTAssertEqual(sorted.first?.artist, "A")
        XCTAssertEqual(sorted.last?.isEmpty, true)
    }

    func testWithinAGroupTheOrderIsArtistThenAlbumThenTitle() {
        let bSide = TrackMetadata(title: "B", artist: "Artist", album: "Album")
        let aSide = TrackMetadata(title: "A", artist: "Artist", album: "Album")
        let earlierAlbum = TrackMetadata(artist: "Artist", album: "Aardvark")
        let sorted = [bSide, aSide, earlierAlbum].sorted { $0.sortOrder < $1.sortOrder }
        XCTAssertEqual(sorted.map(\.title), [nil, "A", "B"])
    }

    func testCaseDoesNotSplitTheList() {
        let lower = TrackMetadata(artist: "the beatles")
        let upper = TrackMetadata(artist: "The Beatles")
        // Same key, so neither sorts before the other; the pair is adjacent
        // rather than split across the alphabet.
        XCTAssertFalse(lower.sortOrder < upper.sortOrder)
        XCTAssertFalse(upper.sortOrder < lower.sortOrder)
    }

    func testAMissingArtistComesFirstWithinItsGroup() {
        let named = TrackMetadata(artist: "A")
        let nameless = TrackMetadata(title: "Song")
        XCTAssertLessThan(nameless.sortOrder, named.sortOrder)
    }

    func testTheSameLibrarySortsTheSameWayTwice() {
        let library = [
            TrackMetadata(title: "2", artist: "B", album: "X"),
            TrackMetadata(title: "1", artist: "A", album: "Y"),
            TrackMetadata(),
        ]
        let first = library.sorted { $0.sortOrder < $1.sortOrder }.map(\.sortOrder)
        let second = library.reversed().sorted { $0.sortOrder < $1.sortOrder }.map(\.sortOrder)
        XCTAssertEqual(first, second)
    }
}
