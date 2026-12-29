// DenPod companion app tests — archive export sheet wiring.
//
// Covers the UI-level wiring for the museum archive export: the sheet
// instantiates on the main actor for both mixtape and time-capsule subjects,
// the subject derives a clean folder name from the document title, the
// track-input resolver produces one input per document track, and an
// end-to-end export through the same code path the sheet uses writes the
// archive folder and the PDF booklet to disk.

import Foundation
import XCTest
@testable import DenPodApp
@testable import DenPodCompanion

@MainActor
final class ArchiveExportUIWiringTests: XCTestCase {

    // MARK: - fixtures

    private func makeTempDirectory(_ label: String) throws -> URL {
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent(
                "ArchiveExportUIWiring-\(label)-\(UUID().uuidString)",
                isDirectory: true)
        try FileManager.default.createDirectory(
            at: url, withIntermediateDirectories: true)
        return url
    }

    private func hashHex(_ character: Character) -> String {
        String(repeating: String(character), count: 64)
    }

    private func writeAudioFile(in directory: URL, name: String,
                                byteCount: Int = 1024) throws -> URL {
        var data = Data()
        data.reserveCapacity(byteCount)
        for index in 0..<byteCount {
            data.append(UInt8(truncatingIfNeeded: index &* 17 &+ 31))
        }
        let url = directory.appendingPathComponent(name, isDirectory: false)
        try data.write(to: url)
        return url
    }

    private func makeMixtape() -> MixtapeDocument {
        MixtapeDocument(
            id: "tape-ui-1",
            title: "Rainy Sunday",
            personalMessage: "For the drive home.",
            theme: .terracotta,
            length: .c60,
            sideA: [
                MixtapeTrackSpec(title: "First Light",
                                 artist: "The Cartographers",
                                 album: "Meridian",
                                 durationSeconds: 214,
                                 contentHashHex: hashHex("a")),
                MixtapeTrackSpec(title: "Paper Boats",
                                 artist: "The Cartographers",
                                 album: "Meridian",
                                 durationSeconds: 187,
                                 contentHashHex: hashHex("b")),
            ],
            sideB: [
                MixtapeTrackSpec(title: "Northbound",
                                 artist: "Aster",
                                 album: "Long Way Down",
                                 durationSeconds: 243,
                                 contentHashHex: hashHex("c")),
            ])
    }

    private func makeSnapshot() -> TimeCapsuleSnapshot {
        TimeCapsuleSnapshot(
            id: "cap-ui-1",
            label: "Spring 2026",
            capturedAtUnixSeconds: 1_775_000_000,
            tracks: [
                TimeCapsuleTrack(contentHashHex: hashHex("a"),
                                 path: "Music/a.mp3",
                                 title: "First Light",
                                 artist: "The Cartographers",
                                 album: "Meridian",
                                 durationMS: 214_000),
                TimeCapsuleTrack(contentHashHex: hashHex("b"),
                                 path: "Music/b.mp3",
                                 title: "Paper Boats",
                                 artist: "The Cartographers",
                                 album: "Meridian",
                                 durationMS: 187_000),
            ],
            playlists: [
                TimeCapsulePlaylist(name: "Favourites",
                                    trackHashes: [hashHex("a"), hashHex("b")]),
            ],
            listeningPlayCount: 42,
            notes: [])
    }

    // MARK: - subject derivation

    func testMixtapeSubjectDerivesTitleKindAndFolderName() {
        let mixtape = makeMixtape()
        let subject = ArchiveExportSubject.mixtape(
            document: mixtape, tracks: [], transitionCues: [])

        XCTAssertEqual(subject.title, "Rainy Sunday")
        XCTAssertEqual(subject.kindLabel, "Mixtape")
        XCTAssertEqual(subject.trackCount, 3)
        XCTAssertEqual(subject.suggestedFolderName, "Rainy Sunday")
    }

    func testTimeCapsuleSubjectDerivesTitleKindAndFolderName() {
        let snapshot = makeSnapshot()
        let subject = ArchiveExportSubject.timeCapsule(
            snapshot: snapshot, tracks: [])

        XCTAssertEqual(subject.title, "Spring 2026")
        XCTAssertEqual(subject.kindLabel, "Time Capsule")
        XCTAssertEqual(subject.trackCount, 2)
        XCTAssertEqual(subject.suggestedFolderName, "Spring 2026")
    }

    func testSubjectFolderNameSanitizesPathHostileCharacters() {
        let mixtape = MixtapeDocument(
            title: "a/b\\c:d*e?f",
            sideA: [
                MixtapeTrackSpec(title: "T", artist: "A",
                                 durationSeconds: 60,
                                 contentHashHex: hashHex("a")),
            ])
        let subject = ArchiveExportSubject.mixtape(
            document: mixtape, tracks: [], transitionCues: [])
        let folder = subject.suggestedFolderName
        XCTAssertFalse(folder.contains("/"))
        XCTAssertFalse(folder.contains("\\"))
        XCTAssertFalse(folder.contains(":"))
        XCTAssertFalse(folder.isEmpty)
    }

    func testSubjectFolderNameFallsBackWhenTitleIsEmpty() {
        let mixtape = MixtapeDocument(title: "   ", sideA: [
            MixtapeTrackSpec(title: "T", artist: "A", durationSeconds: 60),
        ])
        let subject = ArchiveExportSubject.mixtape(
            document: mixtape, tracks: [], transitionCues: [])
        XCTAssertEqual(subject.suggestedFolderName, "Mixtape")
    }

    // MARK: - sheet instantiation on the main actor

    func testSheetInstantiatesForMixtapeSubject() {
        let mixtape = makeMixtape()
        let inputs = (mixtape.sideA + mixtape.sideB).map { spec in
            ArchiveTrackInput(title: spec.title, artist: spec.artist,
                              album: spec.album,
                              durationSeconds: spec.durationSeconds)
        }
        let subject = ArchiveExportSubject.mixtape(
            document: mixtape, tracks: inputs, transitionCues: [])

        let sheet = ArchiveExportSheet(subject: subject)
        XCTAssertNotNil(sheet)
        XCTAssertEqual(sheet.subject.trackCount, 3)
    }

    func testSheetInstantiatesForTimeCapsuleSubject() {
        let snapshot = makeSnapshot()
        let inputs = snapshot.tracks.map { track in
            ArchiveTrackInput(title: track.title, artist: track.artist,
                              album: track.album.isEmpty ? nil : track.album,
                              durationSeconds: Int(track.durationMS / 1000))
        }
        let subject = ArchiveExportSubject.timeCapsule(
            snapshot: snapshot, tracks: inputs)

        let sheet = ArchiveExportSheet(subject: subject)
        XCTAssertNotNil(sheet)
        XCTAssertEqual(sheet.subject.trackCount, 2)
    }

    // MARK: - track input resolution

    func testResolverProducesOneInputPerMixtapeSpec() async {
        let mixtape = makeMixtape()
        let store = CompanionStore(
            monitor: DeviceMonitor(),
            secretStore: InMemorySecretStore())

        let inputs = await ArchiveTrackInputResolver.resolve(
            mixtape: mixtape, store: store, infos: [:])

        // One input per spec across Side A then Side B, even when no library
        // track matches the hash — the exporter marks audio missing rather
        // than dropping the track.
        XCTAssertEqual(inputs.count, 3)
        XCTAssertEqual(inputs[0].title, "First Light")
        XCTAssertEqual(inputs[1].title, "Paper Boats")
        XCTAssertEqual(inputs[2].title, "Northbound")
    }

    func testResolverProducesOneInputPerSnapshotTrack() async {
        let snapshot = makeSnapshot()
        let store = CompanionStore(
            monitor: DeviceMonitor(),
            secretStore: InMemorySecretStore())

        let inputs = await ArchiveTrackInputResolver.resolve(
            snapshot: snapshot, store: store, infos: [:])

        XCTAssertEqual(inputs.count, 2)
    }

    func testResolverCarriesSpecMetadataWhenNoLibraryMatch() async {
        let mixtape = MixtapeDocument(
            title: "Sparse",
            sideA: [
                MixtapeTrackSpec(title: "Known Title",
                                 artist: "Known Artist",
                                 album: "Known Album",
                                 durationSeconds: 200,
                                 contentHashHex: hashHex("z")),
            ])
        let store = CompanionStore(
            monitor: DeviceMonitor(),
            secretStore: InMemorySecretStore())

        let inputs = await ArchiveTrackInputResolver.resolve(
            mixtape: mixtape, store: store, infos: [:])

        XCTAssertEqual(inputs.count, 1)
        // The spec's own metadata fills the input when the library has no
        // matching track, so the booklet still names the song.
        XCTAssertEqual(inputs[0].title, "Known Title")
        XCTAssertEqual(inputs[0].artist, "Known Artist")
    }

    // MARK: - end-to-end export through the sheet's code path

    func testEndToEndMixtapeExportWritesFolderAndBooklet() async throws {
        let temp = try makeTempDirectory("e2e-mixtape")
        defer { try? FileManager.default.removeItem(at: temp) }
        let sources = temp.appendingPathComponent("sources", isDirectory: true)
        try FileManager.default.createDirectory(
            at: sources, withIntermediateDirectories: true)

        let fileA = try writeAudioFile(in: sources, name: "a.mp3", byteCount: 2048)
        let fileB = try writeAudioFile(in: sources, name: "b.mp3", byteCount: 1024)
        let fileC = try writeAudioFile(in: sources, name: "c.mp3", byteCount: 512)

        let mixtape = makeMixtape()
        let inputs = [
            ArchiveTrackInput(title: "First Light",
                              artist: "The Cartographers",
                              album: "Meridian",
                              durationSeconds: 214,
                              sourceURL: fileA),
            ArchiveTrackInput(title: "Paper Boats",
                              artist: "The Cartographers",
                              album: "Meridian",
                              durationSeconds: 187,
                              sourceURL: fileB),
            ArchiveTrackInput(title: "Northbound",
                              artist: "Aster",
                              album: "Long Way Down",
                              durationSeconds: 243,
                              sourceURL: fileC),
        ]

        let subject = ArchiveExportSubject.mixtape(
            document: mixtape, tracks: inputs, transitionCues: [])
        let destination = temp.appendingPathComponent(
            subject.suggestedFolderName, isDirectory: true)

        // The same call the sheet's detached task makes.
        let exporter = ArchiveExporter()
        let options = ArchiveExportOptions(
            audioMode: .copyAudio,
            includePDFBooklet: true,
            includeLinerNotesText: true,
            includeTransitionsJSON: true,
            includeManifestJSON: true)
        let result: ArchiveExportResult
        switch subject {
        case .mixtape(let document, let tracks, let cues):
            result = try exporter.export(
                mixtape: document, tracks: tracks,
                transitionCues: cues, to: destination, options: options)
        case .timeCapsule(let snapshot, let tracks):
            result = try exporter.export(
                timeCapsule: snapshot, tracks: tracks,
                to: destination, options: options)
        }

        // The folder exists with the expected name.
        var isDirectory: ObjCBool = false
        XCTAssertTrue(FileManager.default.fileExists(
            atPath: destination.path, isDirectory: &isDirectory))
        XCTAssertTrue(isDirectory.boolValue)
        XCTAssertEqual(destination.lastPathComponent, "Rainy Sunday")

        // The PDF booklet was written and is a genuine PDF.
        let booklet = destination.appendingPathComponent("Booklet.pdf")
        XCTAssertTrue(FileManager.default.fileExists(atPath: booklet.path))
        let pdfData = try Data(contentsOf: booklet)
        XCTAssertTrue(pdfData.prefix(5) == Data("%PDF-".utf8))
        XCTAssertEqual(result.pdfURL?.standardizedFileURL,
                       booklet.standardizedFileURL)

        // Audio was copied and the playlist and manifest exist.
        XCTAssertEqual(result.exportedTrackCount, 3)
        XCTAssertEqual(result.skippedMissingAudioCount, 0)
        XCTAssertNotNil(result.m3uURL)
        XCTAssertNotNil(result.manifestURL)

        let audioDirectory = destination.appendingPathComponent(
            "Audio", isDirectory: true)
        let audioItems = try FileManager.default.contentsOfDirectory(
            atPath: audioDirectory.path).sorted()
        XCTAssertEqual(audioItems.count, 3)
    }

    func testEndToEndTimeCapsuleExportWritesFolderAndBooklet() async throws {
        let temp = try makeTempDirectory("e2e-capsule")
        defer { try? FileManager.default.removeItem(at: temp) }
        let sources = temp.appendingPathComponent("sources", isDirectory: true)
        try FileManager.default.createDirectory(
            at: sources, withIntermediateDirectories: true)

        let fileA = try writeAudioFile(in: sources, name: "a.mp3", byteCount: 2048)
        let fileB = try writeAudioFile(in: sources, name: "b.mp3", byteCount: 1024)

        let snapshot = makeSnapshot()
        let inputs = [
            ArchiveTrackInput(title: "First Light",
                              artist: "The Cartographers",
                              album: "Meridian",
                              durationSeconds: 214,
                              year: 1998,
                              sourceURL: fileA),
            ArchiveTrackInput(title: "Paper Boats",
                              artist: "The Cartographers",
                              album: "Meridian",
                              durationSeconds: 187,
                              year: 1998,
                              sourceURL: fileB),
        ]

        let subject = ArchiveExportSubject.timeCapsule(
            snapshot: snapshot, tracks: inputs)
        let destination = temp.appendingPathComponent(
            subject.suggestedFolderName, isDirectory: true)

        let exporter = ArchiveExporter()
        let options = ArchiveExportOptions(
            audioMode: .copyAudio,
            includePDFBooklet: true,
            includeLinerNotesText: true,
            includeTransitionsJSON: false,
            includeManifestJSON: true)
        let result = try exporter.export(
            timeCapsule: snapshot, tracks: inputs,
            to: destination, options: options)

        var isDirectory: ObjCBool = false
        XCTAssertTrue(FileManager.default.fileExists(
            atPath: destination.path, isDirectory: &isDirectory))
        XCTAssertTrue(isDirectory.boolValue)
        XCTAssertEqual(destination.lastPathComponent, "Spring 2026")

        let booklet = destination.appendingPathComponent("Booklet.pdf")
        XCTAssertTrue(FileManager.default.fileExists(atPath: booklet.path))
        let pdfData = try Data(contentsOf: booklet)
        XCTAssertTrue(pdfData.prefix(5) == Data("%PDF-".utf8))

        XCTAssertEqual(result.exportedTrackCount, 2)
        XCTAssertNotNil(result.pdfURL)
        XCTAssertNotNil(result.manifestURL)
        // Time capsules carry no transition cues, so no transitions.json.
        let transitionsFile = destination.appendingPathComponent("transitions.json")
        XCTAssertFalse(FileManager.default.fileExists(atPath: transitionsFile.path))
    }

    func testEndToEndExportNoAudioModeWritesBookletWithoutAudio() async throws {
        let temp = try makeTempDirectory("e2e-noaudio")
        defer { try? FileManager.default.removeItem(at: temp) }

        let mixtape = makeMixtape()
        let inputs = (mixtape.sideA + mixtape.sideB).map { spec in
            ArchiveTrackInput(title: spec.title, artist: spec.artist,
                              album: spec.album,
                              durationSeconds: spec.durationSeconds)
        }
        let destination = temp.appendingPathComponent(
            "NoAudio Export", isDirectory: true)

        let exporter = ArchiveExporter()
        let options = ArchiveExportOptions(
            audioMode: .noAudio,
            includePDFBooklet: true,
            includeLinerNotesText: true,
            includeTransitionsJSON: false,
            includeManifestJSON: true)
        let result = try exporter.export(
            mixtape: mixtape, tracks: inputs,
            to: destination, options: options)

        // No Audio folder, no playlist — but the booklet and manifest exist.
        let audioDirectory = destination.appendingPathComponent(
            "Audio", isDirectory: true)
        XCTAssertFalse(FileManager.default.fileExists(atPath: audioDirectory.path))
        XCTAssertNil(result.m3uURL)
        XCTAssertNotNil(result.pdfURL)
        XCTAssertNotNil(result.manifestURL)
        XCTAssertEqual(result.exportedTrackCount, 0)

        let booklet = destination.appendingPathComponent("Booklet.pdf")
        XCTAssertTrue(FileManager.default.fileExists(atPath: booklet.path))
    }

    func testEndToEndExportRefusesExistingDestination() async throws {
        let temp = try makeTempDirectory("e2e-existing")
        defer { try? FileManager.default.removeItem(at: temp) }

        let mixtape = makeMixtape()
        let inputs = (mixtape.sideA + mixtape.sideB).map { spec in
            ArchiveTrackInput(title: spec.title, artist: spec.artist,
                              durationSeconds: spec.durationSeconds)
        }
        let destination = temp.appendingPathComponent(
            "Already Here", isDirectory: true)
        try FileManager.default.createDirectory(
            at: destination, withIntermediateDirectories: true)

        let exporter = ArchiveExporter()
        XCTAssertThrowsError(try exporter.export(
            mixtape: mixtape, tracks: inputs, to: destination
        )) { error in
            guard case ArchiveExporterError.destinationExistsOrInvalid = error else {
                return XCTFail("expected destinationExistsOrInvalid, got \(error)")
            }
        }
    }
}
