// DenPod companion app tests — TagEditorSheet and ArchaeologyFixPlanner wiring.
//
// These tests exercise the UI-facing seams: the sheet model's load → edit →
// save round-trip on real temp FLAC/WAV fixtures, and the archaeology fix
// execution flow from plan to applied repair. Every fixture is a real minimal
// container built byte-by-byte, and audio-integrity assertions re-read the
// file with `TagEditor.readTags` — the same public API the sheet uses.

import Foundation
import XCTest
@testable import DenPodApp
@testable import DenPodCompanion

@MainActor
final class TagEditorUIWiringTests: XCTestCase {

    private var tempDir: URL!

    override func setUpWithError() throws {
        tempDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("TagEditorUIWiringTests-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: tempDir,
                                                withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        try? FileManager.default.removeItem(at: tempDir)
    }

    // MARK: - byte builders

    private func be16(_ v: Int) -> [UInt8] { [UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
    private func be24(_ v: Int) -> [UInt8] {
        [UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)]
    }
    private func be32(_ v: Int) -> [UInt8] {
        [UInt8((v >> 24) & 0xFF), UInt8((v >> 16) & 0xFF),
         UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)]
    }
    private func be64(_ v: UInt64) -> [UInt8] {
        be32(Int((v >> 32) & 0xFFFF_FFFF)) + be32(Int(v & 0xFFFF_FFFF))
    }
    private func le16(_ v: Int) -> [UInt8] { [UInt8(v & 0xFF), UInt8((v >> 8) & 0xFF)] }
    private func le32(_ v: Int) -> [UInt8] {
        [UInt8(v & 0xFF), UInt8((v >> 8) & 0xFF),
         UInt8((v >> 16) & 0xFF), UInt8((v >> 24) & 0xFF)]
    }
    private func ascii(_ s: String) -> [UInt8] { Array(s.utf8) }

    private func audioBytes(_ count: Int, seed: Int = 11) -> Data {
        Data((0..<count).map { UInt8(truncatingIfNeeded: $0 &* 37 &+ seed) })
    }

    private func jpegBytes(_ seed: Int = 21) -> Data {
        var d = Data([0xFF, 0xD8, 0xFF, 0xE0])
        d.append(audioBytes(60, seed: seed))
        d.append(Data([0xFF, 0xD9]))
        return d
    }

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func write(_ data: Data, _ name: String) throws -> URL {
        let url = tempDir.appendingPathComponent(name)
        try data.write(to: url)
        return url
    }

    // MARK: - FLAC fixture

    private func flacBlock(type: UInt8, payload: Data, isLast: Bool) -> Data {
        var block = Data([type | (isLast ? 0x80 : 0x00)])
        block.append(contentsOf: be24(payload.count))
        block.append(payload)
        return block
    }

    private func makeFLAC(comments: [(String, String)]? = nil,
                          cover: Data? = nil,
                          audio: Data? = nil) -> Data {
        let comments = comments ?? [("TITLE", "Old Title"), ("ARTIST", "Old Artist"),
                                    ("ALBUM", "Old Album"), ("TRACKNUMBER", "1/10"),
                                    ("DISCNUMBER", "1/2"), ("DATE", "2020")]
        var data = Data(ascii("fLaC"))
        var streaminfo = Data()
        streaminfo.append(contentsOf: be16(4096))
        streaminfo.append(contentsOf: be16(4096))
        streaminfo.append(contentsOf: be24(0))
        streaminfo.append(contentsOf: be24(0))
        let packed: UInt64 = (UInt64(44100) << 44) | (UInt64(1) << 41)
            | (UInt64(15) << 36) | UInt64(1000)
        streaminfo.append(contentsOf: be64(packed))
        streaminfo.append(contentsOf: Data(repeating: 0, count: 16))
        data.append(flacBlock(type: 0, payload: streaminfo, isLast: false))

        var vorbis = Data()
        let vendor = Array("DenPodTests".utf8)
        vorbis.append(contentsOf: le32(vendor.count))
        vorbis.append(contentsOf: vendor)
        vorbis.append(contentsOf: le32(comments.count))
        for (key, value) in comments {
            let entry = Array("\(key)=\(value)".utf8)
            vorbis.append(contentsOf: le32(entry.count))
            vorbis.append(contentsOf: entry)
        }
        data.append(flacBlock(type: 4, payload: vorbis, isLast: cover == nil))

        if let cover {
            var picture = Data()
            picture.append(contentsOf: be32(3))
            let mimeBytes = Array("image/jpeg".utf8)
            picture.append(contentsOf: be32(mimeBytes.count))
            picture.append(contentsOf: mimeBytes)
            picture.append(contentsOf: be32(0))
            picture.append(contentsOf: be32(0))
            picture.append(contentsOf: be32(0))
            picture.append(contentsOf: be32(0))
            picture.append(contentsOf: be32(0))
            picture.append(contentsOf: be32(cover.count))
            picture.append(cover)
            data.append(flacBlock(type: 6, payload: picture, isLast: true))
        }
        data.append(audio ?? audioBytes(512, seed: 7))
        return data
    }

    // MARK: - WAV fixture

    private func riffChunk(_ id: String, _ payload: Data) -> Data {
        var chunk = Data(ascii(id))
        chunk.append(contentsOf: le32(payload.count))
        chunk.append(payload)
        if payload.count % 2 == 1 { chunk.append(0x00) }
        return chunk
    }

    private func makeWAV(info: [(String, String)] = [("INAM", "Old Title"),
                                                     ("IART", "Old Artist"),
                                                     ("ITRK", "1")],
                         audio: Data? = nil) -> Data {
        var body = Data(ascii("WAVE"))
        var fmt = Data()
        fmt.append(contentsOf: le16(1))
        fmt.append(contentsOf: le16(2))
        fmt.append(contentsOf: le32(44100))
        fmt.append(contentsOf: le32(176400))
        fmt.append(contentsOf: le16(4))
        fmt.append(contentsOf: le16(16))
        body.append(riffChunk("fmt ", fmt))
        var listPayload = Data(ascii("INFO"))
        for (id, value) in info {
            listPayload.append(riffChunk(id, Data(value.utf8) + Data([0x00])))
        }
        body.append(riffChunk("LIST", listPayload))
        body.append(riffChunk("data", audio ?? audioBytes(400, seed: 9)))
        return Data(ascii("RIFF")) + Data(le32(body.count)) + body
    }

    // MARK: - Track helper

    private func makeTrack(hashValue: Int, path: String,
                           format: AudioFormat = .flac) -> Track {
        Track(contentHash: hash(hashValue),
              path: path,
              bytes: 1024,
              format: format,
              sampleRate: 44_100,
              bitDepth: 16)
    }

    // MARK: - Sheet model: load → edit → save round-trip on FLAC

    func testSheetModelLoadPopulatesFieldsFromFLAC() async throws {
        let flacData = makeFLAC()
        let url = try write(flacData, "load-test.flac")
        let track = makeTrack(hashValue: 1, path: "Music/load-test.flac")

        let model = TagEditorSheetModel(track: track, fileURL: url)
        XCTAssertEqual(model.phase, .idle)

        await model.load()

        guard case .loaded = model.phase else {
            return XCTFail("expected .loaded, got \(model.phase)")
        }
        XCTAssertEqual(model.title, "Old Title")
        XCTAssertEqual(model.artist, "Old Artist")
        XCTAssertEqual(model.album, "Old Album")
        XCTAssertEqual(model.trackNumberText, "1")
        XCTAssertEqual(model.trackTotalText, "10")
        XCTAssertEqual(model.discNumberText, "1")
        XCTAssertEqual(model.discTotalText, "2")
        XCTAssertEqual(model.yearText, "2020")
        XCTAssertEqual(model.formatLabel, "FLAC")
    }

    func testSheetModelSaveRoundTripOnFLAC() async throws {
        let originalAudio = audioBytes(512, seed: 7)
        let flacData = makeFLAC(audio: originalAudio)
        let url = try write(flacData, "save-test.flac")
        let track = makeTrack(hashValue: 2, path: "Music/save-test.flac")

        let model = TagEditorSheetModel(track: track, fileURL: url)
        await model.load()
        guard case .loaded = model.phase else {
            return XCTFail("expected .loaded, got \(model.phase)")
        }

        // Edit several fields.
        model.title = "New Title"
        model.artist = "New Artist"
        model.yearText = "2024"
        model.trackNumberText = "3"
        model.genre = "Jazz"

        // Add a credit.
        model.newCreditPerson = "Jane Doe"
        model.newCreditRole = .guitar
        model.addCredit()
        XCTAssertEqual(model.credits.count, 1)
        XCTAssertEqual(model.credits[0].person, "Jane Doe")
        XCTAssertEqual(model.credits[0].role, .guitar)

        await model.save()

        guard case .saved(let message) = model.phase else {
            return XCTFail("expected .saved, got \(model.phase)")
        }
        XCTAssertTrue(message.contains("Audio bytes verified identical"),
                      "confirmation should mention audio verification: \(message)")

        // Read back through the public API and verify every edit landed.
        let snapshot = try TagEditor.readTags(from: url)
        XCTAssertEqual(snapshot.title, "New Title")
        XCTAssertEqual(snapshot.artist, "New Artist")
        XCTAssertEqual(snapshot.album, "Old Album")     // untouched
        XCTAssertEqual(snapshot.year, 2024)
        XCTAssertEqual(snapshot.trackNumber, 3)
        XCTAssertEqual(snapshot.trackTotal, 10)           // untouched
        XCTAssertEqual(snapshot.genre, "Jazz")
        XCTAssertEqual(snapshot.credits.count, 1)
        XCTAssertEqual(snapshot.credits[0].person, "Jane Doe")
        XCTAssertEqual(snapshot.credits[0].role, .guitar)

        // Verify the audio payload survived byte-for-byte.
        let writtenData = try Data(contentsOf: url)
        let audioRange = flacAudioRange(writtenData)
        XCTAssertEqual(Data(writtenData[audioRange]), originalAudio,
                       "audio payload must be byte-for-byte identical")
    }

    func testSheetModelSaveRoundTripOnWAV() async throws {
        let originalAudio = audioBytes(400, seed: 9)
        let wavData = makeWAV(audio: originalAudio)
        let url = try write(wavData, "save-test.wav")
        let track = makeTrack(hashValue: 3, path: "Music/save-test.wav", format: .wav)

        let model = TagEditorSheetModel(track: track, fileURL: url)
        await model.load()
        guard case .loaded = model.phase else {
            return XCTFail("expected .loaded, got \(model.phase)")
        }
        XCTAssertEqual(model.title, "Old Title")
        XCTAssertEqual(model.artist, "Old Artist")

        model.title = "WAV Renamed"
        model.comment = "A test comment"

        await model.save()

        guard case .saved = model.phase else {
            return XCTFail("expected .saved, got \(model.phase)")
        }

        let snapshot = try TagEditor.readTags(from: url)
        XCTAssertEqual(snapshot.title, "WAV Renamed")
        XCTAssertEqual(snapshot.comment, "A test comment")
        XCTAssertEqual(snapshot.artist, "Old Artist")   // untouched
    }

    func testSheetModelClearFieldOnSave() async throws {
        let flacData = makeFLAC()
        let url = try write(flacData, "clear-test.flac")
        let track = makeTrack(hashValue: 4, path: "Music/clear-test.flac")

        let model = TagEditorSheetModel(track: track, fileURL: url)
        await model.load()
        guard case .loaded = model.phase else {
            return XCTFail("expected .loaded, got \(model.phase)")
        }
        XCTAssertEqual(model.title, "Old Title")

        // Clear the title by emptying the field.
        model.title = ""
        await model.save()

        guard case .saved = model.phase else {
            return XCTFail("expected .saved, got \(model.phase)")
        }

        let snapshot = try TagEditor.readTags(from: url)
        XCTAssertNil(snapshot.title, "cleared title should read back as absent")
        XCTAssertEqual(snapshot.artist, "Old Artist")   // untouched
    }

    func testSheetModelCoverRemoveOnSave() async throws {
        let cover = jpegBytes()
        let flacData = makeFLAC(cover: cover)
        let url = try write(flacData, "cover-test.flac")
        let track = makeTrack(hashValue: 5, path: "Music/cover-test.flac")

        let model = TagEditorSheetModel(track: track, fileURL: url)
        await model.load()
        guard case .loaded = model.phase else {
            return XCTFail("expected .loaded, got \(model.phase)")
        }
        XCTAssertNotNil(model.coverImageData, "fixture should carry a cover")

        model.removeCover()
        XCTAssertTrue(model.coverRemoved)
        XCTAssertNil(model.coverImageData)

        await model.save()

        guard case .saved = model.phase else {
            return XCTFail("expected .saved, got \(model.phase)")
        }

        let snapshot = try TagEditor.readTags(from: url)
        XCTAssertNil(snapshot.coverImageData, "cover should be removed")
    }

    func testSheetModelCreditAddAndRemove() async throws {
        let flacData = makeFLAC()
        let url = try write(flacData, "credits-test.flac")
        let track = makeTrack(hashValue: 6, path: "Music/credits-test.flac")

        let model = TagEditorSheetModel(track: track, fileURL: url)
        await model.load()
        guard case .loaded = model.phase else {
            return XCTFail("expected .loaded, got \(model.phase)")
        }
        XCTAssertTrue(model.credits.isEmpty)

        // Add two credits.
        model.newCreditPerson = "John Smith"
        model.newCreditRole = .drums
        model.addCredit()
        model.newCreditPerson = "Jane Doe"
        model.newCreditRole = .bass
        model.newCreditDetail = "upright"
        model.addCredit()

        XCTAssertEqual(model.credits.count, 2)
        XCTAssertEqual(model.credits[0].person, "John Smith")
        XCTAssertEqual(model.credits[1].detail, "upright")

        // Remove the first.
        model.removeCredit(at: 0)
        XCTAssertEqual(model.credits.count, 1)
        XCTAssertEqual(model.credits[0].person, "Jane Doe")

        // Save and verify round-trip.
        await model.save()
        guard case .saved = model.phase else {
            return XCTFail("expected .saved, got \(model.phase)")
        }

        let snapshot = try TagEditor.readTags(from: url)
        XCTAssertEqual(snapshot.credits.count, 1)
        XCTAssertEqual(snapshot.credits[0].person, "Jane Doe")
        XCTAssertEqual(snapshot.credits[0].role, .bass)
        XCTAssertEqual(snapshot.credits[0].detail, "upright")
    }

    func testSheetModelSaveWithoutChangesIsNoOp() async throws {
        let flacData = makeFLAC()
        let url = try write(flacData, "noop-test.flac")
        let originalData = try Data(contentsOf: url)
        let track = makeTrack(hashValue: 7, path: "Music/noop-test.flac")

        let model = TagEditorSheetModel(track: track, fileURL: url)
        await model.load()
        guard case .loaded = model.phase else {
            return XCTFail("expected .loaded, got \(model.phase)")
        }

        // Save without editing anything.
        await model.save()
        guard case .saved = model.phase else {
            return XCTFail("expected .saved, got \(model.phase)")
        }

        // The file should be byte-for-byte identical (empty patch = no-op).
        let writtenData = try Data(contentsOf: url)
        XCTAssertEqual(writtenData, originalData,
                       "saving without changes should not alter the file")
    }

    func testSheetModelLoadFailureOnCorruptFile() async throws {
        let url = try write(Data("not audio at all".utf8), "corrupt.flac")
        let track = makeTrack(hashValue: 8, path: "Music/corrupt.flac")

        let model = TagEditorSheetModel(track: track, fileURL: url)
        await model.load()

        guard case .failed(let message) = model.phase else {
            return XCTFail("expected .failed, got \(model.phase)")
        }
        XCTAssertFalse(message.isEmpty)
        XCTAssertNil(model.snapshot)
    }

    func testSheetViewInstantiatesOnMainActor() {
        let track = makeTrack(hashValue: 9, path: "Music/view-test.flac")
        let url = tempDir.appendingPathComponent("view-test.flac")
        let model = TagEditorSheetModel(track: track, fileURL: url)
        let sheet = TagEditorSheet(model: model)
        XCTAssertNotNil(sheet)
        XCTAssertNotNil(model.id)
    }

    func testSheetModelBatchSaveAppliesToMultipleTracks() async throws {
        // Create three FLAC files in the same album.
        let url1 = try write(makeFLAC(comments: [("TITLE", "T1"), ("ALBUM", "Alb")]),
                             "batch-1.flac")
        let url2 = try write(makeFLAC(comments: [("TITLE", "T2"), ("ALBUM", "Alb")]),
                             "batch-2.flac")
        let url3 = try write(makeFLAC(comments: [("TITLE", "T3"), ("ALBUM", "Alb")]),
                             "batch-3.flac")

        let track1 = makeTrack(hashValue: 10, path: "Music/batch-1.flac")
        let track2 = makeTrack(hashValue: 11, path: "Music/batch-2.flac")
        let track3 = makeTrack(hashValue: 12, path: "Music/batch-3.flac")

        var saved = false
        let model = TagEditorSheetModel(
            track: track1,
            fileURL: url1,
            batchTracks: [track2, track3],
            batchFileURLs: [track2.contentHash: url2, track3.contentHash: url3],
            onSaved: { saved = true })

        await model.load()
        guard case .loaded = model.phase else {
            return XCTFail("expected .loaded, got \(model.phase)")
        }

        model.genre = "Rock"
        await model.save()

        guard case .saved(let message) = model.phase else {
            return XCTFail("expected .saved, got \(model.phase)")
        }
        XCTAssertTrue(saved, "onSaved callback should fire")
        XCTAssertTrue(message.contains("2 of 2"),
                      "batch confirmation should mention both tracks: \(message)")

        // All three files should now carry the genre.
        for url in [url1, url2, url3] {
            let snap = try TagEditor.readTags(from: url)
            XCTAssertEqual(snap.genre, "Rock", "genre should be applied to \(url.lastPathComponent)")
        }
    }

    // MARK: - Archaeology fix execution flow

    func testArchaeologyFixPlannerProducesCoverPropagation() throws {
        // Two tracks in the same album: one has a cover, one doesn't.
        let cover = jpegBytes()
        let donorURL = try write(makeFLAC(comments: [("ALBUM", "Alb"), ("ARTIST", "Art")],
                                          cover: cover),
                                 "fix-donor.flac")
        let targetURL = try write(makeFLAC(comments: [("ALBUM", "Alb"), ("ARTIST", "Art")]),
                                  "fix-target.flac")

        let donorHash = hash(20)
        let targetHash = hash(21)
        let coverHash = ContentHash.of(data: cover)

        let inputs = [
            ArchaeologyTrackInput(
                contentHash: donorHash,
                path: "Music/fix-donor.flac",
                artist: "Art",
                album: "Alb",
                coverHash: coverHash,
                fileURL: donorURL),
            ArchaeologyTrackInput(
                contentHash: targetHash,
                path: "Music/fix-target.flac",
                artist: "Art",
                album: "Alb",
                coverHash: nil,
                fileURL: targetURL),
        ]

        let finding = ArchaeologyFinding(
            id: "cover-finding",
            category: .mismatchedCovers,
            severity: .warning,
            title: "Mismatched covers",
            explanation: "One track has no cover.",
            affectedPaths: ["Music/fix-donor.flac", "Music/fix-target.flac"],
            affectedHashes: [donorHash, targetHash])
        let report = ArchaeologyReport(scannedTrackCount: 2, findings: [finding])

        let actions = ArchaeologyFixPlanner.plan(report: report, tracks: inputs)
        XCTAssertEqual(actions.count, 1, "one cover propagation expected")

        guard case .propagateCover(let targetPath, let targetURLAction,
                                   let donorPath, _, _, _) = actions[0] else {
            return XCTFail("expected .propagateCover, got \(actions[0])")
        }
        XCTAssertEqual(targetPath, "Music/fix-target.flac")
        XCTAssertEqual(donorPath, "Music/fix-donor.flac")
        XCTAssertEqual(targetURLAction, targetURL)

        // Execute the action and verify the cover landed on the target.
        let result = try TagEditor.apply(actions[0])
        XCTAssertTrue(result.verifiedReadback)

        let targetSnapshot = try TagEditor.readTags(from: targetURL)
        XCTAssertEqual(targetSnapshot.coverImageData, cover,
                       "cover should be propagated to the target")
    }

    func testArchaeologyFixPlannerProducesDiscNumberingFix() throws {
        let url1 = try write(makeFLAC(comments: [("ALBUM", "Alb"), ("ARTIST", "Art"),
                                                  ("DISCNUMBER", "1/1")]),
                             "disc-1.flac")
        let url2 = try write(makeFLAC(comments: [("ALBUM", "Alb"), ("ARTIST", "Art"),
                                                  ("DISCNUMBER", "2/1")]),
                             "disc-2.flac")

        let inputs = [
            ArchaeologyTrackInput(
                contentHash: hash(30),
                path: "Music/disc-1.flac",
                artist: "Art",
                album: "Alb",
                discNumber: 1,
                discTotal: 1,
                fileURL: url1),
            ArchaeologyTrackInput(
                contentHash: hash(31),
                path: "Music/disc-2.flac",
                artist: "Art",
                album: "Alb",
                discNumber: 2,
                discTotal: 1,
                fileURL: url2),
        ]

        let finding = ArchaeologyFinding(
            id: "disc-finding",
            category: .inconsistentDiscNumbering,
            severity: .warning,
            title: "Inconsistent disc numbering",
            explanation: "Disc totals disagree.",
            affectedPaths: ["Music/disc-1.flac", "Music/disc-2.flac"],
            affectedHashes: [hash(30), hash(31)])
        let report = ArchaeologyReport(scannedTrackCount: 2, findings: [finding])

        let actions = ArchaeologyFixPlanner.plan(report: report, tracks: inputs)
        XCTAssertFalse(actions.isEmpty, "disc normalisation actions expected")

        // Every action should be a disc numbering fix.
        for action in actions {
            guard case .normalizeDiscNumbering = action else {
                return XCTFail("expected .normalizeDiscNumbering, got \(action)")
            }
        }

        // Execute all actions.
        for action in actions {
            _ = try TagEditor.apply(action)
        }

        // Both files should now declare disc total 2 (the highest present disc).
        for url in [url1, url2] {
            let snap = try TagEditor.readTags(from: url)
            XCTAssertEqual(snap.discTotal, 2,
                           "disc total should be normalised to 2 for \(url.lastPathComponent)")
        }
    }

    func testArchaeologyFixExecutionReportsExactCounts() async throws {
        // One valid target and one action that will fail (missing donor cover).
        let cover = jpegBytes()
        let donorURL = try write(makeFLAC(comments: [("ALBUM", "Alb")], cover: cover),
                                 "exec-donor.flac")
        let targetURL = try write(makeFLAC(comments: [("ALBUM", "Alb")]),
                                  "exec-target.flac")
        // A file that is not a valid container — applying any action fails.
        let badURL = try write(Data("garbage".utf8), "exec-bad.flac")

        let coverHash = ContentHash.of(data: cover)
        let actions: [ArchaeologyFixAction] = [
            .propagateCover(targetPath: "Music/exec-target.flac",
                            targetURL: targetURL,
                            donorPath: "Music/exec-donor.flac",
                            donorURL: donorURL,
                            album: "Alb",
                            findingID: "f1"),
            .propagateCover(targetPath: "Music/exec-bad.flac",
                            targetURL: badURL,
                            donorPath: "Music/exec-donor.flac",
                            donorURL: donorURL,
                            album: "Alb",
                            findingID: "f1"),
        ]

        let (succeeded, failed) = await Task.detached(priority: .userInitiated) {
            () -> (Int, Int) in
            var ok = 0
            var fail = 0
            for action in actions {
                do {
                    _ = try TagEditor.apply(action)
                    ok += 1
                } catch {
                    fail += 1
                }
            }
            return (ok, fail)
        }.value

        XCTAssertEqual(succeeded, 1, "the valid target should succeed")
        XCTAssertEqual(failed, 1, "the corrupt file should fail")

        // The successful target should carry the cover.
        let snap = try TagEditor.readTags(from: targetURL)
        XCTAssertEqual(snap.coverImageData, cover)
    }

    // MARK: - helpers

    /// The audio range of a FLAC file: everything after the last metadata block.
    private func flacAudioRange(_ data: Data) -> Range<Int> {
        var cursor = 4
        while true {
            let header = data[cursor]
            let isLast = header & 0x80 != 0
            let length = Int(data[cursor + 1]) << 16 | Int(data[cursor + 2]) << 8
                | Int(data[cursor + 3])
            cursor += 4 + length
            if isLast { return cursor..<data.count }
        }
    }
}
