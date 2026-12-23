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

    // MARK: - haystack with lyrics

    func testHaystackWithLyricsIncludesLyricText() {
        let stack = LibrarySearch.haystack(
            title: "Song", artist: "Artist", album: "Album",
            filename: "song.flac", lyrics: "hello world from the song")
        XCTAssertTrue(LibrarySearch.matches(query: "hello world", haystack: stack))
        XCTAssertTrue(LibrarySearch.matches(query: "song", haystack: stack))
    }

    func testHaystackWithoutLyricsStillWorks() {
        // The 4-arg call must compile and behave identically to before.
        let stack = LibrarySearch.haystack(
            title: "Song", artist: "Artist", album: "Album", filename: "song.flac")
        XCTAssertTrue(LibrarySearch.matches(query: "song", haystack: stack))
        XCTAssertFalse(LibrarySearch.matches(query: "nonexistent", haystack: stack))
    }

    func testHaystackWithNilLyricsMatchesWithoutLyrics() {
        let withNil = LibrarySearch.haystack(
            title: "Song", artist: "Artist", album: "Album",
            filename: "song.flac", lyrics: nil)
        let without = LibrarySearch.haystack(
            title: "Song", artist: "Artist", album: "Album", filename: "song.flac")
        XCTAssertEqual(withNil, without)
    }

    func testHaystackWithEmptyLyricsMatchesWithoutLyrics() {
        let withEmpty = LibrarySearch.haystack(
            title: "Song", artist: "Artist", album: "Album",
            filename: "song.flac", lyrics: "")
        let without = LibrarySearch.haystack(
            title: "Song", artist: "Artist", album: "Album", filename: "song.flac")
        XCTAssertEqual(withEmpty, without)
    }

    func testLyricTokensNeverFuseAcrossFieldBoundary() {
        let stack = LibrarySearch.haystack(
            title: "Song", artist: nil, album: nil,
            filename: nil, lyrics: "hello")
        // "hello" is in lyrics, "song" is in title — they must not fuse.
        XCTAssertFalse(LibrarySearch.matches(query: "hellosong", haystack: stack))
        XCTAssertTrue(LibrarySearch.matches(query: "hello song", haystack: stack))
    }

    // MARK: - lyricSearchText

    func testLyricSearchTextJoinsLines() {
        let lines = [
            LyricsLine(timeMilliseconds: 1000, text: "first line"),
            LyricsLine(timeMilliseconds: 2000, text: "second line"),
            LyricsLine(timeMilliseconds: 3000, text: "third line"),
        ]
        XCTAssertEqual(LibrarySearch.lyricSearchText(from: lines),
                       "first line second line third line")
    }

    func testLyricSearchTextSkipsEmptyLines() {
        let lines = [
            LyricsLine(timeMilliseconds: 1000, text: "first"),
            LyricsLine(timeMilliseconds: 2000, text: "   "),
            LyricsLine(timeMilliseconds: 3000, text: "third"),
        ]
        XCTAssertEqual(LibrarySearch.lyricSearchText(from: lines), "first third")
    }

    func testLyricSearchTextEmptyInput() {
        XCTAssertEqual(LibrarySearch.lyricSearchText(from: []), "")
    }

    // MARK: - matchingLyricLine

    func testMatchingLyricLineFindsSingleLine() {
        let lines = [
            LyricsLine(timeMilliseconds: 1000, text: "hello world"),
            LyricsLine(timeMilliseconds: 5000, text: "goodbye world"),
        ]
        let match = LibrarySearch.matchingLyricLine(query: "hello", in: lines)
        XCTAssertEqual(match?.timeMilliseconds, 1000)
        XCTAssertEqual(match?.text, "hello world")
    }

    func testMatchingLyricLineReturnsFirstMatch() {
        let lines = [
            LyricsLine(timeMilliseconds: 1000, text: "the sun is shining"),
            LyricsLine(timeMilliseconds: 5000, text: "the sun is setting"),
        ]
        let match = LibrarySearch.matchingLyricLine(query: "sun", in: lines)
        XCTAssertEqual(match?.timeMilliseconds, 1000)
    }

    func testMatchingLyricLineMultiWordPhrase() {
        let lines = [
            LyricsLine(timeMilliseconds: 1000, text: "walking down the street"),
            LyricsLine(timeMilliseconds: 5000, text: "in the middle of the night"),
        ]
        let match = LibrarySearch.matchingLyricLine(query: "down the street", in: lines)
        XCTAssertEqual(match?.timeMilliseconds, 1000)
    }

    func testMatchingLyricLineDiacritics() {
        let lines = [
            LyricsLine(timeMilliseconds: 1000, text: "café au lait"),
            LyricsLine(timeMilliseconds: 5000, text: "naïve and brave"),
        ]
        let match = LibrarySearch.matchingLyricLine(query: "cafe au lait", in: lines)
        XCTAssertEqual(match?.timeMilliseconds, 1000)
        let match2 = LibrarySearch.matchingLyricLine(query: "naive", in: lines)
        XCTAssertEqual(match2?.timeMilliseconds, 5000)
    }

    func testMatchingLyricLineCaseInsensitive() {
        let lines = [
            LyricsLine(timeMilliseconds: 1000, text: "Hello World"),
        ]
        let match = LibrarySearch.matchingLyricLine(query: "HELLO", in: lines)
        XCTAssertEqual(match?.timeMilliseconds, 1000)
    }

    func testMatchingLyricLineBlankQueryReturnsNil() {
        let lines = [LyricsLine(timeMilliseconds: 1000, text: "hello")]
        XCTAssertNil(LibrarySearch.matchingLyricLine(query: "", in: lines))
        XCTAssertNil(LibrarySearch.matchingLyricLine(query: "   ", in: lines))
    }

    func testMatchingLyricLineNoMatchReturnsNil() {
        let lines = [
            LyricsLine(timeMilliseconds: 1000, text: "hello world"),
            LyricsLine(timeMilliseconds: 5000, text: "goodbye world"),
        ]
        XCTAssertNil(LibrarySearch.matchingLyricLine(query: "xyz", in: lines))
        XCTAssertNil(LibrarySearch.matchingLyricLine(query: "hello goodbye", in: lines))
    }

    func testMatchingLyricLineEmptyLinesReturnsNil() {
        XCTAssertNil(LibrarySearch.matchingLyricLine(query: "hello", in: []))
    }

    func testMatchingLyricLineAdjacentLinesSpanPhrase() {
        // A phrase split across two adjacent lines should still match,
        // returning the first line's timestamp.
        let lines = [
            LyricsLine(timeMilliseconds: 1000, text: "walking down"),
            LyricsLine(timeMilliseconds: 3000, text: "the street alone"),
            LyricsLine(timeMilliseconds: 5000, text: "something else entirely"),
        ]
        let match = LibrarySearch.matchingLyricLine(query: "down the street", in: lines)
        XCTAssertEqual(match?.timeMilliseconds, 1000)
    }

    func testMatchingLyricLinePrefersSingleLineOverAdjacent() {
        // When a phrase exists on a single line, that line's exact
    // timestamp wins over an adjacent-line span.
        let lines = [
            LyricsLine(timeMilliseconds: 1000, text: "hello"),
            LyricsLine(timeMilliseconds: 2000, text: "world"),
            LyricsLine(timeMilliseconds: 3000, text: "hello world"),
        ]
        let match = LibrarySearch.matchingLyricLine(query: "hello world", in: lines)
        // Single-line match at 3000 wins because single lines are checked first.
        XCTAssertEqual(match?.timeMilliseconds, 3000)
    }

    // MARK: - formatTimestamp

    func testFormatTimestamp() {
        XCTAssertEqual(DenPodLyrics.formatTimestamp(0), "0:00")
        XCTAssertEqual(DenPodLyrics.formatTimestamp(84_000), "1:24")
        XCTAssertEqual(DenPodLyrics.formatTimestamp(5_000), "0:05")
        XCTAssertEqual(DenPodLyrics.formatTimestamp(61_000), "1:01")
        XCTAssertEqual(DenPodLyrics.formatTimestamp(600_000), "10:00")
        XCTAssertEqual(DenPodLyrics.formatTimestamp(3_600_000), "60:00")
    }

    // MARK: - parseTimedLines

    func testParseTimedLinesFromText() {
        let lines = DenPodLyrics.parseTimedLines(from: """
            [00:05.00]second
            [00:01.50]first
            [00:03.00]third
            """)
        XCTAssertEqual(lines.count, 3)
        XCTAssertEqual(lines[0].timeMilliseconds, 1500)
        XCTAssertEqual(lines[0].text, "first")
        XCTAssertEqual(lines[1].timeMilliseconds, 3000)
        XCTAssertEqual(lines[1].text, "third")
        XCTAssertEqual(lines[2].timeMilliseconds, 5000)
        XCTAssertEqual(lines[2].text, "second")
    }

    func testParseTimedLinesAppliesOffset() {
        let lines = DenPodLyrics.parseTimedLines(from: """
            [offset:-500]
            [00:01.00]a
            [00:02.00]b
            """)
        XCTAssertEqual(lines.count, 2)
        XCTAssertEqual(lines[0].timeMilliseconds, 500)
        XCTAssertEqual(lines[1].timeMilliseconds, 1500)
    }

    func testParseTimedLinesNoDeviceCap() {
        // More than the device's 96-line cap: Companion search covers the
        // whole song, so every line survives.
        let text = (0..<200).map { index in
            String(format: "[%02d:%02d.00]line%d", index / 60, index % 60, index)
        }.joined(separator: "\n")
        let lines = DenPodLyrics.parseTimedLines(from: text)
        XCTAssertEqual(lines.count, 200)
    }

    func testParseTimedLinesNoLineTruncation() {
        // A line longer than the device's 95-byte cap is kept whole for
        // Companion search.
        let longText = String(repeating: "a", count: 200)
        let lines = DenPodLyrics.parseTimedLines(from: "[00:01.00]\(longText)")
        XCTAssertEqual(lines.count, 1)
        XCTAssertEqual(lines[0].text.count, 200)
    }

    func testParseTimedLinesFromData() {
        let data = Data("[00:01.00]hello\n[00:02.00]world".utf8)
        let lines = DenPodLyrics.parseTimedLines(from: data)
        XCTAssertEqual(lines.count, 2)
        XCTAssertEqual(lines[0].text, "hello")
        XCTAssertEqual(lines[1].text, "world")
    }

    func testParseTimedLinesFromDataStripsBOM() {
        var data = Data([0xEF, 0xBB, 0xBF])
        data.append(Data("[00:01.00]hello".utf8))
        let lines = DenPodLyrics.parseTimedLines(from: data)
        XCTAssertEqual(lines.count, 1)
        XCTAssertEqual(lines[0].text, "hello")
    }

    func testParseTimedLinesSkipsMetadataAndEmpty() {
        let lines = DenPodLyrics.parseTimedLines(from: """
            [ti:A Title]
            [ar:An Artist]
            no timestamp here
            [00:01.00]sung
            [00:02.00]
            """)
        XCTAssertEqual(lines.count, 1)
        XCTAssertEqual(lines[0].text, "sung")
    }

    func testParseTimedLinesMultipleTagsPerLine() {
        let lines = DenPodLyrics.parseTimedLines(from: "[00:01.00][00:05.00]repeated")
        XCTAssertEqual(lines.count, 2)
        XCTAssertEqual(lines[0].timeMilliseconds, 1000)
        XCTAssertEqual(lines[1].timeMilliseconds, 5000)
        XCTAssertEqual(lines[0].text, "repeated")
        XCTAssertEqual(lines[1].text, "repeated")
    }

    func testParseTimedLinesEmptyInput() {
        XCTAssertEqual(DenPodLyrics.parseTimedLines(from: ""), [])
        XCTAssertEqual(DenPodLyrics.parseTimedLines(from: Data()), [])
    }
}
