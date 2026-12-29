import XCTest
@testable import DenPodCompanion

final class MasteringVaultTests: XCTestCase {

    private func makeEnvelope(count: Int = 64) -> [Float] {
        // Each step is an explicitly typed local: the single nested
        // expression this used to be (Float(0.2 + 0.6 * abs(sin(...)) +
        // 0.15 * cos(...))) exceeds the type-checker's time budget on some
        // toolchains (macOS 26 CI). The arithmetic order is unchanged, so the
        // samples are bit-identical to the original expression.
        (0..<count).map { index in
            let position = Double(index)
            let primary: Double = 0.6 * abs(sin(position * 0.37))
            let secondary: Double = 0.15 * cos(position * 0.11)
            let sample: Double = 0.2 + primary + secondary
            return Float(sample)
        }
    }

    private func withTemporaryDirectory(_ body: (URL) throws -> Void) throws {
        let root = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodVault-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: root,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        try body(root)
    }

    // MARK: - alignEnvelopes

    func testAlignEnvelopesFindsPositiveShift() {
        let base = makeEnvelope()
        let candidate = [Float](repeating: 0, count: 3) + base +
                        [Float](repeating: 0, count: 2)
        let result = MasteringVault.alignEnvelopes(
            reference: base, candidate: candidate, hopMS: 10, maxLagSteps: 10)
        XCTAssertEqual(result.offsetMS, 30)
        XCTAssertGreaterThan(result.correlation, 0.999)
        XCTAssertLessThanOrEqual(result.correlation, 1.0)
    }

    func testAlignEnvelopesFindsNegativeShift() {
        let base = makeEnvelope()
        let reference = [Float](repeating: 0, count: 3) + base
        let result = MasteringVault.alignEnvelopes(
            reference: reference, candidate: base, hopMS: 10, maxLagSteps: 10)
        XCTAssertEqual(result.offsetMS, -30)
        XCTAssertGreaterThan(result.correlation, 0.999)
        XCTAssertGreaterThanOrEqual(result.correlation, -1.0)
    }

    func testAlignEnvelopesIsGainInvariantAndRespectsHop() {
        let base = makeEnvelope()
        let candidate = [Float](repeating: 0, count: 4) +
                        base.map { $0 * 0.25 }
        let result = MasteringVault.alignEnvelopes(
            reference: base, candidate: candidate, hopMS: 25, maxLagSteps: 8)
        XCTAssertEqual(result.offsetMS, 100)
        XCTAssertGreaterThan(result.correlation, 0.999)
    }

    func testAlignEnvelopesPartialOverlapAndNoise() {
        let base = makeEnvelope(count: 40)
        // Candidate is missing the first two steps and has two extra steps at
        // the end, so the matching overlap is 38 steps wide.
        let candidate = Array(base[2...]) + [0.3, 0.4]
        let result = MasteringVault.alignEnvelopes(
            reference: base, candidate: candidate, hopMS: 10, maxLagSteps: 10)
        XCTAssertEqual(result.offsetMS, -20)
        XCTAssertGreaterThan(result.correlation, 0.999)

        // Unrelated envelopes must still return a bounded correlation and a
        // legal offset inside the search window.
        let other = makeEnvelope(count: 40).reversed().map { $0 }
        let unrelated = MasteringVault.alignEnvelopes(
            reference: base, candidate: other, hopMS: 10, maxLagSteps: 5)
        XCTAssertEqual(unrelated.offsetMS % 10, 0)
        XCTAssertLessThanOrEqual(abs(Int(unrelated.offsetMS)), 50)
        XCTAssertTrue((-1.0...1.0).contains(unrelated.correlation))
    }

    func testAlignEnvelopesGuardsEmptyZeroEnergyAndInvalidParameters() {
        let base = makeEnvelope(count: 16)
        XCTAssertEqual(MasteringVault.alignEnvelopes(
            reference: [], candidate: base, hopMS: 10).offsetMS, 0)
        XCTAssertEqual(MasteringVault.alignEnvelopes(
            reference: base, candidate: [], hopMS: 10).correlation, 0)
        XCTAssertEqual(MasteringVault.alignEnvelopes(
            reference: base, candidate: base, hopMS: 0).offsetMS, 0)

        let zeros = [Float](repeating: 0, count: 16)
        let silent = MasteringVault.alignEnvelopes(
            reference: zeros, candidate: zeros, hopMS: 10, maxLagSteps: 4)
        XCTAssertEqual(silent.offsetMS, 0)
        XCTAssertEqual(silent.correlation, 0, accuracy: 1e-12)

        let identical = MasteringVault.alignEnvelopes(
            reference: base, candidate: base, hopMS: 10, maxLagSteps: 0)
        XCTAssertEqual(identical.offsetMS, 0)
        XCTAssertEqual(identical.correlation, 1.0, accuracy: 1e-6)
    }

    // MARK: - loudnessAdjustmentDB

    func testLoudnessAdjustmentDBMatchesLevels() {
        XCTAssertEqual(MasteringVault.loudnessAdjustmentDB(
            referenceRMS: 0.5, candidateRMS: 0.5), 0, accuracy: 1e-12)
        XCTAssertEqual(MasteringVault.loudnessAdjustmentDB(
            referenceRMS: 0.5, candidateRMS: 0.25),
                       20 * log10(2.0), accuracy: 1e-9)
        XCTAssertEqual(MasteringVault.loudnessAdjustmentDB(
            referenceRMS: 0.1, candidateRMS: 0.5),
                       20 * log10(0.2), accuracy: 1e-9)
    }

    func testLoudnessAdjustmentDBClampsAndRejectsInvalidInput() {
        XCTAssertEqual(MasteringVault.loudnessAdjustmentDB(
            referenceRMS: 100, candidateRMS: 0.0001), 18.0)
        XCTAssertEqual(MasteringVault.loudnessAdjustmentDB(
            referenceRMS: 0.0001, candidateRMS: 100), -18.0)
        XCTAssertEqual(MasteringVault.loudnessAdjustmentDB(
            referenceRMS: 0, candidateRMS: 1), 0)
        XCTAssertEqual(MasteringVault.loudnessAdjustmentDB(
            referenceRMS: 1, candidateRMS: 0), 0)
        XCTAssertEqual(MasteringVault.loudnessAdjustmentDB(
            referenceRMS: -1, candidateRMS: 1), 0)
        XCTAssertEqual(MasteringVault.loudnessAdjustmentDB(
            referenceRMS: .nan, candidateRMS: 1), 0)
        XCTAssertEqual(MasteringVault.loudnessAdjustmentDB(
            referenceRMS: .infinity, candidateRMS: 1), 0)
    }

    // MARK: - mappedPositionMS

    private func edition(id: String, hash: String, offset: Int32,
                         label: String = "Edition", year: Int? = nil,
                         gain: Double = 0, dynamics: UInt8? = nil) -> VaultEdition {
        VaultEdition(id: id, label: label, year: year, contentHashHex: hash,
                     timeOffsetMS: offset, gainAdjustmentDB: gain,
                     dynamicsScore: dynamics)
    }

    func testMappedPositionMSUsesRelativeOffsets() {
        let reference = edition(id: "ref", hash: "a", offset: 0)
        let later = edition(id: "later", hash: "b", offset: 500)
        let earlier = edition(id: "earlier", hash: "c", offset: -300)

        XCTAssertEqual(MasteringVault.mappedPositionMS(
            fromPositionMS: 10_000, fromEdition: reference, toEdition: later),
                       10_500)
        XCTAssertEqual(MasteringVault.mappedPositionMS(
            fromPositionMS: 10_500, fromEdition: later, toEdition: reference),
                       10_000)
        XCTAssertEqual(MasteringVault.mappedPositionMS(
            fromPositionMS: 10_500, fromEdition: later, toEdition: earlier),
                       9_700)
        XCTAssertEqual(MasteringVault.mappedPositionMS(
            fromPositionMS: 10_000, fromEdition: reference, toEdition: reference),
                       10_000)
    }

    func testMappedPositionMSClampsAtBothEnds() {
        let reference = edition(id: "ref", hash: "a", offset: 0)
        let later = edition(id: "later", hash: "b", offset: 500)
        let earlier = edition(id: "earlier", hash: "c", offset: -500)

        XCTAssertEqual(MasteringVault.mappedPositionMS(
            fromPositionMS: 100, fromEdition: reference, toEdition: earlier), 0)
        XCTAssertEqual(MasteringVault.mappedPositionMS(
            fromPositionMS: UInt32.max, fromEdition: reference, toEdition: later),
                       UInt32.max)
    }

    func testAlignedOffsetAndMappedPositionAgree() {
        let base = makeEnvelope()
        let candidate = [Float](repeating: 0, count: 5) + base
        let alignment = MasteringVault.alignEnvelopes(
            reference: base, candidate: candidate, hopMS: 10)
        let referenceEdition = edition(id: "ref", hash: "a",
                                       offset: 0)
        let candidateEdition = edition(id: "cand", hash: "b",
                                       offset: alignment.offsetMS)
        XCTAssertEqual(alignment.offsetMS, 50)
        XCTAssertGreaterThan(alignment.correlation, 0.999)
        XCTAssertEqual(MasteringVault.mappedPositionMS(
            fromPositionMS: 1_000, fromEdition: referenceEdition,
            toEdition: candidateEdition), 1_050)
    }

    // MARK: - Store and Codable

    private func sampleGroup(id: String = "group-1") -> VaultTrackGroup {
        VaultTrackGroup(
            id: id,
            canonicalTitle: "The Rainbow",
            artist: "Talk Talk",
            album: "Spirit of Eden",
            editions: [
                edition(id: "\(id)-ref", hash: "hash-a", offset: 0,
                        label: "1988 Original CD", year: 1988, gain: 0,
                        dynamics: 140),
                edition(id: "\(id)-remaster", hash: "hash-b", offset: 50,
                        label: "2012 Remaster", year: 2012, gain: -2.5,
                        dynamics: 110),
            ])
    }

    func testStoreDefaultBaseURLAndExplicitPath() {
        let defaultURL = MasteringVaultStore.defaultBaseURL()
        XCTAssertTrue(defaultURL.path.hasSuffix("DenPod/MasteringVault"))
        let store = MasteringVaultStore(
            baseURL: URL(fileURLWithPath: "/tmp/DenPodVaultExample"))
        XCTAssertTrue(store.fileURL.path.hasSuffix("/DenPodVaultExample/vault.json"))
    }

    func testStoreMissingFileLoadsEmptyAndSaveLoadRoundTrips() throws {
        try withTemporaryDirectory { root in
            let base = root.appendingPathComponent("nested/MasteringVault")
            let store = MasteringVaultStore(baseURL: base)
            XCTAssertEqual(try store.load(), [])

            let group = sampleGroup()
            try store.save([group])
            XCTAssertTrue(FileManager.default.fileExists(atPath: store.fileURL.path))
            XCTAssertEqual(try store.load(), [group])
            XCTAssertEqual(try store.group(id: group.id), group)
            XCTAssertEqual(try store.group(containingHashHex: "hash-b"), group)
            XCTAssertNil(try store.group(containingHashHex: "missing"))
        }
    }

    func testStoreUpsertAddEditionAndRemovePersist() throws {
        try withTemporaryDirectory { root in
            let store = MasteringVaultStore(baseURL: root)
            let first = sampleGroup(id: "g1")
            try store.upsert(first)

            var updated = first
            let replacement = edition(id: "g1-50th", hash: "hash-c",
                                      offset: 70, label: "50th Anniversary",
                                      year: 2018, gain: -3.2, dynamics: 120)
            updated = VaultTrackGroup(id: first.id,
                                      canonicalTitle: first.canonicalTitle,
                                      artist: first.artist,
                                      album: first.album,
                                      editions: first.editions + [replacement])
            try store.upsert(updated)

            let second = sampleGroup(id: "g2")
            try store.upsert(second)
            var groups = try store.load()
            XCTAssertEqual(groups.map(\.id), ["g1", "g2"])
            XCTAssertEqual(groups[0], updated)
            XCTAssertEqual(groups[0].editions.count, 3)

            let added = edition(id: "g1-extra", hash: "hash-d", offset: 10,
                                label: "Needle Drop Rip")
            let withExtra = try store.addEdition(added, toGroupID: "g1")
            XCTAssertEqual(withExtra?.editions.count, 4)
            XCTAssertNil(try store.addEdition(added, toGroupID: "missing"))

            groups = try store.removeGroup(id: "g1")
            XCTAssertEqual(groups.map(\.id), ["g2"])
            XCTAssertEqual(try store.load().map(\.id), ["g2"])
            XCTAssertNil(try store.group(id: "g1"))
        }
    }

    func testStoreRejectsCorruptJSONInsteadOfResetting() throws {
        try withTemporaryDirectory { root in
            let store = MasteringVaultStore(baseURL: root)
            try FileManager.default.createDirectory(at: root,
                                                    withIntermediateDirectories: true)
            try Data("{ not valid json".utf8).write(to: store.fileURL)
            XCTAssertThrowsError(try store.load())
            XCTAssertThrowsError(try store.upsert(sampleGroup()))
        }
    }

    func testVaultTypesCodableRoundTripWithOptionalFields() throws {
        let edition = VaultEdition(id: "e1", label: "1973 Original CD",
                                   year: nil, contentHashHex: "abc",
                                   timeOffsetMS: -42, gainAdjustmentDB: 3.5,
                                   dynamicsScore: nil)
        let decodedEdition = try JSONDecoder().decode(
            VaultEdition.self, from: try JSONEncoder().encode(edition))
        XCTAssertEqual(decodedEdition, edition)

        let group = VaultTrackGroup(id: "t1", canonicalTitle: "Song",
                                    artist: "Artist", album: "Album",
                                    editions: [edition])
        let decodedGroup = try JSONDecoder().decode(
            VaultTrackGroup.self, from: try JSONEncoder().encode(group))
        XCTAssertEqual(decodedGroup, group)
    }
}
