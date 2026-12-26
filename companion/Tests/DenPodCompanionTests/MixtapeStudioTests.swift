// DenPod companion tests — mixtape studio (roadmap #16).

import XCTest
@testable import DenPodCompanion

final class MixtapeStudioTests: XCTestCase {

    private func hash(_ character: Character) -> String {
        String(repeating: String(character), count: 64)
    }

    private func track(_ character: Character,
                       path: String = "Music/Track.flac") -> Track {
        Track(contentHash: ContentHash(hash(character))!,
              path: path,
              bytes: 1_000,
              format: .flac,
              sampleRate: 44_100,
              bitDepth: 16)
    }

    private func spec(_ title: String,
                      artist: String = "Artist",
                      album: String? = nil,
                      duration: Int = 180,
                      hash: String? = nil,
                      transition: String? = nil) -> MixtapeTrackSpec {
        MixtapeTrackSpec(title: title, artist: artist, album: album,
                         durationSeconds: duration, contentHashHex: hash,
                         transitionNote: transition)
    }

    // MARK: - cassette vocabulary

    func testCassetteLengthsAndSideLimits() {
        XCTAssertEqual(CassetteLength.allCases,
                       [.c46, .c60, .c90, .c120])
        XCTAssertEqual(CassetteLength.c46.rawValue, 46)
        XCTAssertEqual(CassetteLength.c60.rawValue, 60)
        XCTAssertEqual(CassetteLength.c90.rawValue, 90)
        XCTAssertEqual(CassetteLength.c120.rawValue, 120)
        XCTAssertEqual(CassetteLength.c46.sideLimitSeconds, 1_380)
        XCTAssertEqual(CassetteLength.c60.sideLimitSeconds, 1_800)
        XCTAssertEqual(CassetteLength.c90.sideLimitSeconds, 2_700)
        XCTAssertEqual(CassetteLength.c120.sideLimitSeconds, 3_600)
    }

    func testCassetteThemesAreAllCodableRawValues() throws {
        let expected: [(CassetteTheme, String)] = [
            (.creamPaper, "creamPaper"),
            (.smokedWalnut, "smokedWalnut"),
            (.terracotta, "terracotta"),
            (.cobalt, "cobalt"),
            (.studioBlack, "studioBlack"),
        ]
        XCTAssertEqual(CassetteTheme.allCases.count, expected.count)
        for (theme, raw) in expected {
            XCTAssertEqual(theme.rawValue, raw)
            let data = try JSONEncoder().encode(theme)
            XCTAssertEqual(try JSONDecoder().decode(CassetteTheme.self, from: data),
                           theme)
        }
    }

    // MARK: - document arithmetic and portability

    func testSideDurationsAndOverLimitFlags() {
        let document = MixtapeDocument(
            id: "doc", title: "Tape",
            theme: .cobalt, length: .c46,
            sideA: [spec("A1", duration: 600), spec("A2", duration: 780)],
            sideB: [spec("B1", duration: 1_381)])
        XCTAssertEqual(document.sideADurationSeconds, 1_380)
        XCTAssertEqual(document.sideBDurationSeconds, 1_381)
        XCTAssertFalse(document.sideAOverLimit, "exact limit fits")
        XCTAssertTrue(document.sideBOverLimit)

        let under = MixtapeDocument(id: "u", title: "Under", length: .c60,
                                    sideA: [spec("A", duration: 1_800)],
                                    sideB: [spec("B", duration: 1_801)])
        XCTAssertFalse(under.sideAOverLimit)
        XCTAssertTrue(under.sideBOverLimit)
    }

    func testDocumentDefaultsToFormatVersionOne() {
        let document = MixtapeDocument(title: "Draft")
        XCTAssertEqual(document.formatVersion, 1)
        XCTAssertEqual(document.theme, .creamPaper)
        XCTAssertEqual(document.length, .c60)
        XCTAssertFalse(document.id.isEmpty)
        XCTAssertTrue(document.sideA.isEmpty)
        XCTAssertTrue(document.sideB.isEmpty)
    }

    func testExportImportRoundTripIsPortableJSON() throws {
        let document = MixtapeDocument(
            id: "mixtape-1",
            title: "Rainy Sunday",
            personalMessage: "Play loud.",
            theme: .terracotta,
            length: .c90,
            sideA: [spec("One", artist: "Beyoncé", album: "Album",
                         duration: 200, hash: hash("a"),
                         transition: "Crossfade")],
            sideB: [spec("Two", artist: "Talk Talk", duration: 210)])
        let data = try document.exportData()
        let json = try XCTUnwrap(String(data: data, encoding: .utf8))
        XCTAssertTrue(json.contains("\"formatVersion\""))
        XCTAssertTrue(json.contains("\"Rainy Sunday\""))
        let imported = try MixtapeDocument.importData(data)
        XCTAssertEqual(imported, document)
    }

    func testImportRejectsUnsupportedVersionAndGarbage() throws {
        let document = MixtapeDocument(formatVersion: 2,
                                       id: "future", title: "Future")
        let data = try document.exportData()
        XCTAssertThrowsError(try MixtapeDocument.importData(data)) { error in
            XCTAssertEqual(error as? MixtapeStudioError,
                           .unsupportedFormatVersion(2))
        }
        XCTAssertThrowsError(try MixtapeDocument.importData(Data("{}".utf8)))
        XCTAssertThrowsError(try MixtapeDocument.importData(Data("nope".utf8)))
    }

    // MARK: - recreation

    func testRecreatePrefersExactHashOverFoldedNames() {
        let a = track("a", path: "Music/A.flac")
        let b = track("b", path: "Music/B.flac")
        let library: [MixtapeStudio.LibraryEntry] = [
            (track: a, title: "Halo", artist: "Beyoncé", album: "Renaissance"),
            (track: b, title: "Halo", artist: "Beyonce", album: "Other"),
        ]
        let document = MixtapeDocument(
            id: "d", title: "T",
            sideA: [spec("Completely Different", artist: "Nobody",
                         duration: 100, hash: hash("b"))],
            sideB: [])
        let result = MixtapeStudio.recreate(document, from: library)
        XCTAssertEqual(result.sideA.count, 1)
        XCTAssertEqual(result.sideA[0].matchedTrack, b)
        XCTAssertEqual(result.sideA[0].confidence, 1.0)
    }

    func testRecreateFoldsCaseAndDiacriticsWithAlbumTieBreak() {
        let a = track("a", path: "Music/A.flac")
        let b = track("b", path: "Music/B.flac")
        let library: [MixtapeStudio.LibraryEntry] = [
            (track: a, title: "Halo", artist: "Beyoncé", album: "Renaissance"),
            (track: b, title: "Halo", artist: "Beyonce", album: "Other"),
        ]
        let document = MixtapeDocument(
            id: "d", title: "T",
            sideA: [spec("HALO", artist: "BEYONCE", album: "Other",
                         duration: 100)],
            sideB: [spec("halo", artist: "beyoncé", album: "Renaissance",
                         duration: 100),
                    spec("Unknown Song", artist: "Nobody", duration: 50)])
        let result = MixtapeStudio.recreate(document, from: library)
        XCTAssertEqual(result.sideA[0].matchedTrack, b)
        XCTAssertGreaterThan(result.sideA[0].confidence, 0)
        XCTAssertEqual(result.sideB[0].matchedTrack, a)
        XCTAssertNil(result.sideB[1].matchedTrack)
        XCTAssertEqual(result.sideB[1].confidence, 0)
    }

    func testRecreateFallsBackToNamesWhenHashDoesNotMatch() {
        let a = track("a")
        let library: [MixtapeStudio.LibraryEntry] = [
            (track: a, title: "So What", artist: "Miles Davis",
             album: "Kind of Blue"),
        ]
        let document = MixtapeDocument(
            id: "d", title: "T",
            sideA: [spec("So What", artist: "Miles Davis",
                         hash: hash("f"))],
            sideB: [])
        let result = MixtapeStudio.recreate(document, from: library)
        XCTAssertEqual(result.sideA[0].matchedTrack, a)
        XCTAssertGreaterThan(result.sideA[0].confidence, 0)
    }

    func testRecreatePreservesSideOrderAndSpecs() {
        let a = track("a")
        let b = track("b")
        let library: [MixtapeStudio.LibraryEntry] = [
            (track: a, title: "A", artist: "X", album: nil),
            (track: b, title: "B", artist: "Y", album: nil),
        ]
        let specA = spec("A", artist: "X")
        let specB = spec("B", artist: "Y")
        let document = MixtapeDocument(id: "d", title: "T",
                                       sideA: [specA], sideB: [specB])
        let result = MixtapeStudio.recreate(document, from: library)
        XCTAssertEqual(result.sideA.map(\.spec), [specA])
        XCTAssertEqual(result.sideB.map(\.spec), [specB])
        XCTAssertEqual(result.sideA.map(\.matchedTrack), [a])
        XCTAssertEqual(result.sideB.map(\.matchedTrack), [b])
    }

    // MARK: - M3U

    func testRenderM3UEmitsHeaderExtinfAndPathsInSideOrder() {
        let document = MixtapeDocument(
            id: "d", title: "Rainy Sunday",
            personalMessage: "For the train.",
            theme: .cobalt, length: .c60,
            sideA: [spec("One", artist: "Beyoncé", duration: 100,
                         transition: "Fade in"),
                    spec("Two", artist: "Talk Talk", duration: 200)],
            sideB: [spec("Three", artist: "Miles Davis", duration: 300)])
        let paths = ["Music/A/01.flac", "Music/A/02.flac", "Music/B/01.flac"]
        let text = MixtapeStudio.renderM3U(document, resolvedPaths: paths)
        XCTAssertTrue(text.hasSuffix("\n"))
        let lines = text.split(separator: "\n", omittingEmptySubsequences: false)
            .map(String.init)
        XCTAssertEqual(lines.first, "#EXTM3U")
        XCTAssertTrue(text.contains("#PLAYLIST:Rainy Sunday"))
        XCTAssertTrue(text.contains("For the train."))
        XCTAssertTrue(text.contains("#EXTINF:100,Beyoncé - One"))
        XCTAssertTrue(text.contains("# transition: Fade in"))
        let pathIndexes = paths.compactMap { lines.firstIndex(of: $0) }
        XCTAssertEqual(pathIndexes.count, 3)
        XCTAssertEqual(pathIndexes, pathIndexes.sorted())
    }

    func testRenderM3UHandlesFewerAndEmptyResolvedPaths() {
        let document = MixtapeDocument(
            id: "d", title: "Short",
            sideA: [spec("One", duration: 10), spec("Two", duration: 20)],
            sideB: [spec("Three", duration: 30)])
        let text = MixtapeStudio.renderM3U(
            document, resolvedPaths: ["", "Music/02.flac", "Music/03.flac"])
        XCTAssertFalse(text.contains("#EXTINF:10"))
        XCTAssertTrue(text.contains("Music/02.flac"))
        XCTAssertTrue(text.contains("Music/03.flac"))
        let onlyOne = MixtapeStudio.renderM3U(
            document, resolvedPaths: ["Music/01.flac"])
        XCTAssertTrue(onlyOne.contains("Music/01.flac"))
        XCTAssertFalse(onlyOne.contains("Music/02.flac"))
        XCTAssertFalse(onlyOne.contains("Music/03.flac"))
    }

    func testM3USanitizesEmbeddedNewlines() {
        let document = MixtapeDocument(
            id: "d", title: "Line\nBreak",
            personalMessage: "Hello\nworld",
            sideA: [spec("A\nB", artist: "C\nD", duration: 1,
                         transition: "x\ny")])
        let text = MixtapeStudio.renderM3U(
            document, resolvedPaths: ["Music/A.flac"])
        let lines = text.split(separator: "\n").map(String.init)
        XCTAssertTrue(lines.contains("#PLAYLIST:Line Break"))
        XCTAssertFalse(lines.contains("# Thank"))
        XCTAssertTrue(lines.contains("# Hello"))
        XCTAssertTrue(lines.contains("# world"))
        XCTAssertTrue(lines.contains("#EXTINF:1,C D - A B"))
    }
}
