// DenPod companion tests — Digital Box Sets computed sections, JSON store and
// device playlist export.

import XCTest
@testable import DenPodCompanion

final class DigitalBoxSetsTests: XCTestCase {

    private func temporaryDirectory() throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodBoxSets-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir,
                                                withIntermediateDirectories: true)
        return dir
    }

    private func sampleBoxSet(id: String = "box-1",
                              updatedAt: UInt64 = 1_760_000_000)
        -> DigitalBoxSet {
        DigitalBoxSet(
            id: id,
            title: "Road to Red",
            artist: "King Crimson",
            era: "1973-1974",
            description: "Studio and live material.",
            coverAssetPath: "covers/red.jpg",
            items: [
                BoxSetItem(
                    id: "\(id)-studio", kind: .studioAlbum,
                    title: "Larks' Tongues in Aspic", subtitle: "Remaster",
                    year: 1973,
                    trackHashes: ["t1", "t2"],
                    assetRelativePath: "audio/larks",
                    noteText: "Opening statement"),
                BoxSetItem(
                    id: "\(id)-demo", kind: .demo, title: "Demos",
                    subtitle: nil, year: 1972,
                    trackHashes: ["t3"], assetRelativePath: nil,
                    noteText: nil),
                BoxSetItem(
                    id: "\(id)-live", kind: .liveRecording,
                    title: "Live at the Apollo", subtitle: nil,
                    year: 1974, trackHashes: ["t4"],
                    assetRelativePath: nil, noteText: nil),
                BoxSetItem(
                    id: "\(id)-photo", kind: .photo,
                    title: "Gatefold", subtitle: nil, year: 1973,
                    trackHashes: ["ignored"],
                    assetRelativePath: "photos/gatefold.jpg",
                    noteText: "Original gatefold"),
                BoxSetItem(
                    id: "\(id)-interview", kind: .interview,
                    title: "Interview", subtitle: nil, year: 1974,
                    trackHashes: ["t5"], assetRelativePath: nil,
                    noteText: nil),
                BoxSetItem(
                    id: "\(id)-booklet", kind: .booklet, title: "Booklet",
                    subtitle: nil, year: 1974, trackHashes: [],
                    assetRelativePath: "booklet.pdf", noteText: nil),
                BoxSetItem(
                    id: "\(id)-note", kind: .personalNote,
                    title: "Note to self", subtitle: nil, year: nil,
                    trackHashes: [], assetRelativePath: nil,
                    noteText: "Remember the 1974 shows")
            ],
            updatedAtUnixSeconds: updatedAt)
    }

    // MARK: - model

    func testBoxSetItemKindRawValuesAndAudioClassification() {
        XCTAssertEqual(BoxSetItemKind.allCases.map(\.rawValue), [
            "studioAlbum", "demo", "liveRecording", "interview",
            "photo", "booklet", "personalNote"
        ])
        XCTAssertTrue(BoxSetItemKind.studioAlbum.carriesAudio)
        XCTAssertTrue(BoxSetItemKind.demo.carriesAudio)
        XCTAssertTrue(BoxSetItemKind.liveRecording.carriesAudio)
        XCTAssertTrue(BoxSetItemKind.interview.carriesAudio)
        XCTAssertFalse(BoxSetItemKind.photo.carriesAudio)
        XCTAssertFalse(BoxSetItemKind.booklet.carriesAudio)
        XCTAssertFalse(BoxSetItemKind.personalNote.carriesAudio)
        XCTAssertTrue(BoxSetItemKind.allCases.allSatisfy {
            !$0.displayName.isEmpty
        })
    }

    func testBoxSetCodableRoundTrip() throws {
        let boxSet = sampleBoxSet()
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        let data = try encoder.encode(boxSet)
        let decoded = try JSONDecoder().decode(DigitalBoxSet.self, from: data)
        XCTAssertEqual(decoded, boxSet)
        XCTAssertEqual(decoded.items[0].subtitle, "Remaster")
        XCTAssertEqual(decoded.coverAssetPath, "covers/red.jpg")
    }

    func testAllAudioTrackHashesPreservesCurationOrderAndSkipsNonAudio() {
        let boxSet = sampleBoxSet()
        // The studio item ("t1", "t2") precedes demo ("t3"), live ("t4") and
        // interview ("t5"); photo/booklet/personalNote contribute nothing.
        XCTAssertEqual(boxSet.allAudioTrackHashes,
                       ["t1", "t2", "t3", "t4", "t5"])
    }

    func testAllAudioTrackHashesDeduplicatesAndSkipsEmptyHashes() {
        let boxSet = DigitalBoxSet(
            id: "b", title: "T", artist: "A", items: [
                BoxSetItem(id: "1", kind: .studioAlbum, title: "S",
                           trackHashes: ["a", "", "b"]),
                BoxSetItem(id: "2", kind: .liveRecording, title: "L",
                           trackHashes: ["b", "c", "a"])
            ])
        XCTAssertEqual(boxSet.allAudioTrackHashes, ["a", "b", "c"])
    }

    func testSectionCountsCountItemsPerPresentKind() {
        let boxSet = sampleBoxSet()
        let counts = boxSet.sectionCounts
        XCTAssertEqual(counts[.studioAlbum], 1)
        XCTAssertEqual(counts[.demo], 1)
        XCTAssertEqual(counts[.liveRecording], 1)
        XCTAssertEqual(counts[.interview], 1)
        XCTAssertEqual(counts[.photo], 1)
        XCTAssertEqual(counts[.booklet], 1)
        XCTAssertEqual(counts[.personalNote], 1)
        XCTAssertEqual(counts.count, BoxSetItemKind.allCases.count)

        let partial = DigitalBoxSet(
            id: "p", title: "T", artist: "A", items: [
                BoxSetItem(id: "1", kind: .studioAlbum, title: "One"),
                BoxSetItem(id: "2", kind: .studioAlbum, title: "Two"),
                BoxSetItem(id: "3", kind: .photo, title: "Three")
            ])
        XCTAssertEqual(partial.sectionCounts,
                       [.studioAlbum: 2, .photo: 1])
        XCTAssertNil(partial.sectionCounts[.demo])
    }

    // MARK: - store

    func testDefaultBaseURLNamesBoxSetsDirectory() {
        let url = DigitalBoxSetStore.defaultBaseURL()
        XCTAssertEqual(url.lastPathComponent, "BoxSets")
        XCTAssertEqual(url.deletingLastPathComponent().lastPathComponent,
                       "DenPod")
    }

    func testMissingFileLoadsEmptyAndSavePersistsAcrossInstances() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = DigitalBoxSetStore(baseURL: dir)
        XCTAssertEqual(store.fileURL.lastPathComponent, "boxsets.json")
        XCTAssertTrue(store.loadAll().isEmpty)
        XCTAssertFalse(FileManager.default.fileExists(atPath: store.fileURL.path))

        let first = sampleBoxSet(id: "box-1", updatedAt: 100)
        let second = sampleBoxSet(id: "box-2", updatedAt: 200)
        try store.save(first)
        try store.save(second)

        XCTAssertEqual(store.loadAll(), [first, second])
        XCTAssertTrue(FileManager.default.fileExists(atPath: store.fileURL.path))
        XCTAssertEqual(DigitalBoxSetStore(baseURL: dir).loadAll(),
                       [first, second])
    }

    func testSaveUpsertsByIdInPlace() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = DigitalBoxSetStore(baseURL: dir)
        let first = sampleBoxSet(id: "box-1", updatedAt: 100)
        let second = sampleBoxSet(id: "box-2", updatedAt: 200)
        try store.save(first)
        try store.save(second)

        let updated = DigitalBoxSet(
            id: "box-1", title: "Road to Red — Deluxe",
            artist: "King Crimson", era: "1973-1974",
            description: "Expanded", coverAssetPath: "covers/red.jpg",
            items: [], updatedAtUnixSeconds: 300)
        try store.save(updated)

        XCTAssertEqual(store.loadAll(), [updated, second])
    }

    func testDeleteRemovesSetAndMissingIdentifierIsNoOp() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = DigitalBoxSetStore(baseURL: dir)
        let first = sampleBoxSet(id: "box-1", updatedAt: 100)
        let second = sampleBoxSet(id: "box-2", updatedAt: 200)
        try store.save(first)
        try store.save(second)

        try store.delete(id: "box-1")
        XCTAssertEqual(store.loadAll(), [second])
        try store.delete(id: "missing")
        XCTAssertEqual(store.loadAll(), [second])
        try store.delete(id: "box-2")
        XCTAssertTrue(store.loadAll().isEmpty)
    }

    func testCorruptJSONLoadsEmptyButWritesRefuseToClobber() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = DigitalBoxSetStore(baseURL: dir)
        let corrupt = Data("not json".utf8)
        try corrupt.write(to: store.fileURL)

        // The safe load still reads a corrupt file as empty...
        XCTAssertTrue(store.loadAll().isEmpty)
        // ...but the strict load surfaces the corruption...
        XCTAssertThrowsError(try store.loadAllStrict()) { error in
            XCTAssertEqual(error as? DigitalBoxSetStoreError,
                           .corruptFile(store.fileURL))
        }
        // ...and writes refuse to overwrite the recoverable bytes.
        XCTAssertThrowsError(try store.save(sampleBoxSet(id: "fresh",
                                                         updatedAt: 50)))
        XCTAssertThrowsError(try store.delete(id: "fresh"))
        XCTAssertEqual(try Data(contentsOf: store.fileURL), corrupt)
    }

    // MARK: - device playlist export

    func testExportDevicePlaylistEmitsCleanCurationOrderedM3U() {
        let store = DigitalBoxSetStore(baseURL: FileManager.default.temporaryDirectory)
        let boxSet = sampleBoxSet()
        let paths: [String: String] = [
            "t1": "/music/larks-1.mp3",
            "t2": "/music/larks-2.mp3",
            "t3": "/music/demo.mp3",
            "t4": "/music/live.mp3",
            "t5": "/music/interview.mp3",
            "ignored": "/music/should-not-appear.mp3"
        ]
        let playlist = store.exportDevicePlaylist(boxSet) { paths[$0] }
        let expected = [
            "#EXTM3U",
            "#EXTINF:-1,King Crimson - Larks' Tongues in Aspic",
            "/music/larks-1.mp3",
            "#EXTINF:-1,King Crimson - Larks' Tongues in Aspic",
            "/music/larks-2.mp3",
            "#EXTINF:-1,King Crimson - Demos",
            "/music/demo.mp3",
            "#EXTINF:-1,King Crimson - Live at the Apollo",
            "/music/live.mp3",
            "#EXTINF:-1,King Crimson - Interview",
            "/music/interview.mp3"
        ].joined(separator: "\n") + "\n"
        XCTAssertEqual(playlist, expected)
        XCTAssertTrue(playlist.hasPrefix("#EXTM3U\n"))
        XCTAssertFalse(playlist.contains("should-not-appear"))
    }

    func testExportSkipsUnresolvedHashesAndDuplicates() {
        let store = DigitalBoxSetStore(baseURL: FileManager.default.temporaryDirectory)
        let boxSet = DigitalBoxSet(
            id: "b", title: "T", artist: "Artist", items: [
                BoxSetItem(id: "1", kind: .studioAlbum, title: "One",
                           trackHashes: ["h1", "missing", "h2"]),
                BoxSetItem(id: "2", kind: .liveRecording, title: "Two",
                           trackHashes: ["h2", "h3"])
            ])
        let paths = ["h1": "/a.mp3", "h2": "/b.mp3", "h3": "/c.mp3"]
        let playlist = store.exportDevicePlaylist(boxSet) { paths[$0] }
        let expected = [
            "#EXTM3U",
            "#EXTINF:-1,Artist - One",
            "/a.mp3",
            "#EXTINF:-1,Artist - One",
            "/b.mp3",
            "#EXTINF:-1,Artist - Two",
            "/c.mp3"
        ].joined(separator: "\n") + "\n"
        XCTAssertEqual(playlist, expected)
    }

    func testExportSanitizesLabelsAndHandlesEmptySets() {
        let store = DigitalBoxSetStore(baseURL: FileManager.default.temporaryDirectory)
        let boxSet = DigitalBoxSet(
            id: "b", title: "T", artist: "Artist\nName", items: [
                BoxSetItem(id: "1", kind: .studioAlbum,
                           title: "Live\r\n1974", trackHashes: ["h1"])
            ])
        let playlist = store.exportDevicePlaylist(boxSet) { _ in
            "/music/live.mp3"
        }
        XCTAssertEqual(playlist, [
            "#EXTM3U",
            "#EXTINF:-1,Artist Name - Live 1974",
            "/music/live.mp3"
        ].joined(separator: "\n") + "\n")

        let empty = DigitalBoxSet(id: "e", title: "Empty", artist: "A")
        XCTAssertEqual(store.exportDevicePlaylist(empty) { _ in "/x.mp3" },
                       "#EXTM3U\n")

        let nonAudio = DigitalBoxSet(
            id: "n", title: "Photos", artist: "A", items: [
                BoxSetItem(id: "p", kind: .photo, title: "P",
                           trackHashes: ["h1"])
            ])
        XCTAssertEqual(store.exportDevicePlaylist(nonAudio) { _ in "/x.mp3" },
                       "#EXTM3U\n")

        let unresolved = DigitalBoxSet(
            id: "u", title: "Unresolved", artist: "A", items: [
                BoxSetItem(id: "s", kind: .studioAlbum, title: "S",
                           trackHashes: ["h1"])
            ])
        XCTAssertEqual(store.exportDevicePlaylist(unresolved) { _ in nil },
                       "#EXTM3U\n")
    }
}
