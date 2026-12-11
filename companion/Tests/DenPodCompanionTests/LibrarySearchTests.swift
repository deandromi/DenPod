// DenPod companion tests — the Mac-side library search matcher.
//
// §4.6/§4.11 keep search off the device; §3.9 sets the scale the matcher
// must stay cheap at. These pin the semantics the browser relies on:
// case/diacritic folding, every token must match somewhere, a blank query
// matches everything, and fields never fuse across the separator.

import XCTest
@testable import DenPodCompanion

final class LibrarySearchTests: XCTestCase {

    private func haystack(_ title: String? = nil, _ artist: String? = nil,
                          _ album: String? = nil, _ file: String? = nil) -> String {
        LibrarySearch.haystack(title: title, artist: artist,
                               album: album, filename: file)
    }

    func testBlankQueryMatchesEverything() {
        XCTAssertTrue(LibrarySearch.matches(query: "", haystack: haystack("Song")))
        XCTAssertTrue(LibrarySearch.matches(query: "   ", haystack: haystack("Song")))
        XCTAssertTrue(LibrarySearch.matches(query: "", haystack: ""))
    }

    func testCaseAndDiacriticFolding() {
        let stack = haystack("Halo", "Beyoncé", "Renaissance")
        XCTAssertTrue(LibrarySearch.matches(query: "beyonce", haystack: stack))
        XCTAssertTrue(LibrarySearch.matches(query: "BEYONCÉ", haystack: stack))
        XCTAssertTrue(LibrarySearch.matches(query: "halo", haystack: stack))
    }

    func testEveryTokenMustMatchSomewhere() {
        let stack = haystack("So What", "Miles Davis", "Kind of Blue")
        XCTAssertTrue(LibrarySearch.matches(query: "miles kind", haystack: stack))
        XCTAssertTrue(LibrarySearch.matches(query: "davis blue so", haystack: stack))
        XCTAssertFalse(LibrarySearch.matches(query: "miles coltrane", haystack: stack))
    }

    func testFilenameIsSearchable() {
        let stack = haystack(nil, nil, nil, "01 - dawn chorus")
        XCTAssertTrue(LibrarySearch.matches(query: "dawn", haystack: stack))
        XCTAssertFalse(LibrarySearch.matches(query: "dusk", haystack: stack))
    }

    func testTokensNeverFuseAcrossFields() {
        // "ab" in artist and "cd" in album: a query token "abcd" must not
        // match by spanning the join.
        let stack = haystack("Song", "ab", "cd")
        XCTAssertFalse(LibrarySearch.matches(query: "abcd", haystack: stack))
        XCTAssertTrue(LibrarySearch.matches(query: "ab cd", haystack: stack))
    }

    func testFieldsConvenienceMatches() {
        XCTAssertTrue(LibrarySearch.matches(
            query: "talk eden",
            fields: ["Eden", "Talk Talk", "Spirit of Eden"]))
        XCTAssertFalse(LibrarySearch.matches(
            query: "spirit exile",
            fields: ["Eden", "Talk Talk", "Spirit of Eden"]))
    }

    func testFoldingCollapsesWhitespace() {
        XCTAssertEqual(LibrarySearch.folded("  Kind   of\tBlue "), "kind of blue")
        XCTAssertEqual(LibrarySearch.tokens("  Miles   Davis "), ["miles", "davis"])
        XCTAssertEqual(LibrarySearch.tokens(""), [])
    }
}
