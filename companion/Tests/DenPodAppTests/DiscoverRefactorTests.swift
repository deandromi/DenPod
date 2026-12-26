import Foundation
import XCTest
@testable import DenPodCompanion
@testable import DenPodApp

@MainActor
final class DiscoverRefactorTests: XCTestCase {

    private func contentHash(low: UInt64) -> ContentHash {
        var bytes = [UInt8](repeating: 0, count: 32)
        for index in 0..<8 {
            bytes[index] = UInt8(truncatingIfNeeded: low >> (8 * UInt64(index)))
        }
        return ContentHash(bytes.map { String(format: "%02x", $0) }.joined())!
    }

    private func track(hash: ContentHash, path: String) -> Track {
        Track(contentHash: hash, path: path, bytes: 1_000, format: .flac,
              sampleRate: 44_100, bitDepth: 16)
    }

    private func info(_ track: Track, title: String, artist: String,
                      album: String) -> DiscoverTrackInfo {
        DiscoverTrackInfo(track: track, title: title, artist: artist,
                          album: album, durationMS: 180_000)
    }

    func testAlignmentRunnerUsesSavedVaultRecordsWhenNoAudioOrDNA() async {
        let reference = VaultEdition(id: "ref", label: "Original",
                                     contentHashHex: "a", timeOffsetMS: 0,
                                     gainAdjustmentDB: 0, dynamicsScore: 120)
        let candidate = VaultEdition(id: "cand", label: "Remaster",
                                     contentHashHex: "b", timeOffsetMS: 120,
                                     gainAdjustmentDB: 1.5, dynamicsScore: 100)
        let input = MasteringVaultAlignmentInput(
            reference: reference,
            candidate: candidate,
            referenceURL: nil,
            candidateURL: nil,
            referenceInfo: nil,
            candidateInfo: nil,
            referenceDNA: nil,
            candidateDNA: nil
        )
        let result = await MasteringVaultAlignmentRunner.align(input)
        XCTAssertEqual(result.method, .vaultRecords)
        XCTAssertEqual(result.offsetLabel, "+120 ms")
        XCTAssertEqual(result.gainLabel, "+1.50 dB")
        XCTAssertEqual(result.referenceEdition.timeOffsetMS, 0)
        XCTAssertEqual(result.candidateEdition.timeOffsetMS, 120)
    }

    func testBoxSetDraftBuilderGroupsAlbumsAndFiltersByArtist() throws {
        let hashA = contentHash(low: 1)
        let hashB = contentHash(low: 2)
        let hashC = contentHash(low: 3)
        let trackA = track(hash: hashA, path: "Music/The Rainbow.flac")
        let trackB = track(hash: hashB, path: "Music/Eden.flac")
        let trackC = track(hash: hashC, path: "Music/Everything in Its Right Place.flac")
        let infos = [
            hashA: info(trackA, title: "The Rainbow", artist: "Talk Talk",
                        album: "Spirit of Eden"),
            hashB: info(trackB, title: "Eden", artist: "Talk Talk",
                        album: "Spirit of Eden"),
            hashC: info(trackC, title: "Everything in Its Right Place",
                        artist: "Radiohead", album: "Kid A")
        ]
        let library = [trackA, trackB, trackC]

        let whole = try BoxSetDraftBuilder.makeBoxSet(
            title: "The Box", artistQuery: "", library: library, infos: infos)
        XCTAssertEqual(whole.artist, "Various Artists")
        XCTAssertEqual(whole.items.map(\.title), ["Kid A", "Spirit of Eden"])
        XCTAssertEqual(whole.items.first?.trackHashes, [hashC.hex])

        let filtered = try BoxSetDraftBuilder.makeBoxSet(
            title: "Talk Talk", artistQuery: "talk talk",
            library: library, infos: infos)
        XCTAssertEqual(filtered.artist, "talk talk")
        XCTAssertEqual(filtered.items.count, 1)
        XCTAssertEqual(filtered.items.first?.title, "Spirit of Eden")
        XCTAssertEqual(filtered.items.first?.trackHashes.count, 2)

        XCTAssertThrowsError(try BoxSetDraftBuilder.makeBoxSet(
            title: "   ", artistQuery: "", library: library, infos: infos)
        ) { error in
            XCTAssertEqual(error as? BoxSetDraftError, .emptyTitle)
        }
        XCTAssertThrowsError(try BoxSetDraftBuilder.makeBoxSet(
            title: "Empty", artistQuery: "", library: [], infos: infos)
        ) { error in
            XCTAssertEqual(error as? BoxSetDraftError, .emptyLibrary)
        }
        XCTAssertThrowsError(try BoxSetDraftBuilder.makeBoxSet(
            title: "None", artistQuery: "Nobody", library: library, infos: infos)
        ) { error in
            XCTAssertEqual(error as? BoxSetDraftError, .noMatchingTracks)
        }
    }

    func testMusicalXRayEditorAddsAndDeduplicatesCredits() throws {
        let hash = contentHash(low: 9)
        let track = track(hash: hash, path: "Music/Song.flac")
        let info = info(track, title: "Song", artist: "Artist", album: "Album")

        let added = MusicalXRayEditor.addCredit(
            records: [], hashHex: hash.hex, info: info,
            person: "  Mark Hollis ", role: .vocals, detail: " lead ")
        XCTAssertEqual(added.addedPerson, "Mark Hollis")
        XCTAssertEqual(added.records.count, 1)
        XCTAssertEqual(added.records.first?.credits.first?.person, "Mark Hollis")
        XCTAssertEqual(added.records.first?.credits.first?.detail, "lead")

        let duplicate = MusicalXRayEditor.addCredit(
            records: added.records, hashHex: hash.hex, info: info,
            person: "mark hollis", role: .vocals, detail: "lead")
        XCTAssertNil(duplicate.addedPerson)
        XCTAssertEqual(duplicate.message, "That credit is already recorded.")
        XCTAssertEqual(duplicate.records.count, 1)

        let blank = MusicalXRayEditor.addCredit(
            records: added.records, hashHex: hash.hex, info: info,
            person: "   ", role: .guitar, detail: "")
        XCTAssertNil(blank.addedPerson)
        XCTAssertEqual(blank.records.count, 1)
    }
}
