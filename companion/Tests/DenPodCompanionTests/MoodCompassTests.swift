import XCTest
@testable import DenPodCompanion

final class MoodCompassTests: XCTestCase {
    private func dna(hash: UInt64 = 1,
                     bands: [UInt8] = [32, 32, 32, 32, 32, 32, 32, 32],
                     energy: UInt8 = 100,
                     dynamics: UInt8 = 100,
                     bpm: UInt8 = 120,
                     pulse: UInt8 = 100) -> SonicDNA {
        SonicDNA(hash: hash,
                 waveform: [UInt8](repeating: 0, count: 74),
                 bands: bands,
                 energy: energy,
                 dynamics: dynamics,
                 bpm: bpm,
                 pulse: pulse)
    }

    // MARK: - coordinates and directions

    func testCompassCardinalDirections() {
        let up = MoodCoordinate.from(angleDegrees: 0)
        XCTAssertEqual(up.valence, 0)
        XCTAssertEqual(up.arousal, 100)

        let right = MoodCoordinate.from(angleDegrees: 90)
        XCTAssertEqual(right.valence, 100)
        XCTAssertEqual(right.arousal, 0)

        let down = MoodCoordinate.from(angleDegrees: 180)
        XCTAssertEqual(down.valence, 0)
        XCTAssertEqual(down.arousal, -100)

        let left = MoodCoordinate.from(angleDegrees: 270)
        XCTAssertEqual(left.valence, -100)
        XCTAssertEqual(left.arousal, 0)
    }

    func testCompass315DegreesIsEnergeticAndMelancholy() {
        let coordinate = MoodCoordinate.from(angleDegrees: 315)
        XCTAssertEqual(coordinate.valence, -71)
        XCTAssertEqual(coordinate.arousal, 71)
        XCTAssertEqual(coordinate.quadrantLabel, "Energetic & Melancholy")
    }

    func testQuadrantLabelsAndRadiusScaling() {
        XCTAssertEqual(MoodCoordinate.from(angleDegrees: 45).quadrantLabel, "Energetic & Upbeat")
        XCTAssertEqual(MoodCoordinate.from(angleDegrees: 135).quadrantLabel, "Calm & Upbeat")
        XCTAssertEqual(MoodCoordinate.from(angleDegrees: 225).quadrantLabel, "Calm & Melancholy")
        XCTAssertEqual(MoodCoordinate.from(angleDegrees: 315).quadrantLabel, "Energetic & Melancholy")
        XCTAssertEqual(MoodCoordinate(valence: 0, arousal: 0).quadrantLabel, "Balanced")

        let half = MoodCoordinate.from(angleDegrees: 90, radius: 0.5)
        XCTAssertEqual(half.valence, 50)
        XCTAssertEqual(half.arousal, 0)
        let outside = MoodCoordinate(valence: 120, arousal: -120)
        XCTAssertEqual(outside.valence, 100)
        XCTAssertEqual(outside.arousal, -100)
        let zeroRadius = MoodCoordinate.from(angleDegrees: 315, radius: 0)
        XCTAssertEqual(zeroRadius, MoodCoordinate(valence: 0, arousal: 0))
    }

    // MARK: - acoustic mapping

    func testMapIsDeterministicAndClamped() {
        let profile = dna(bands: [10, 20, 30, 40, 50, 60, 70, 80],
                          energy: 150, dynamics: 90, bpm: 128, pulse: 160)
        let first = MoodCompass.map(profile)
        let second = MoodCompass.map(profile)
        XCTAssertEqual(first, second)
        XCTAssertTrue((-100...100).contains(Int(first.valence)))
        XCTAssertTrue((-100...100).contains(Int(first.arousal)))
    }

    func testBrightEnergeticTrackMapsUpAndUpbeat() {
        let bright = dna(bands: [0, 0, 0, 0, 255, 255, 255, 255],
                         energy: 255, dynamics: 0, bpm: 190, pulse: 255)
        let coordinate = MoodCompass.map(bright)
        XCTAssertGreaterThan(coordinate.arousal, 0)
        XCTAssertGreaterThan(coordinate.valence, 0)
        XCTAssertEqual(coordinate.quadrantLabel, "Energetic & Upbeat")
    }

    func testDarkSlowWideTrackLeansCalmAndMelancholy() {
        let dark = dna(bands: [255, 255, 255, 0, 0, 0, 0, 0],
                       energy: 0, dynamics: 255, bpm: 50, pulse: 0)
        let coordinate = MoodCompass.map(dark)
        XCTAssertLessThan(coordinate.arousal, 0)
        XCTAssertLessThan(coordinate.valence, 0)
        XCTAssertEqual(coordinate.quadrantLabel, "Calm & Melancholy")
    }

    // MARK: - nearest ranking

    func testNearestRanksByEuclideanDistanceWithHashTieBreak() {
        let target = MoodCoordinate(valence: 0, arousal: 0)
        let entries = [
            MoodEntry(hash: 9, coordinate: MoodCoordinate(valence: 10, arousal: 0)),
            MoodEntry(hash: 2, coordinate: MoodCoordinate(valence: -10, arousal: 0)),
            MoodEntry(hash: 7, coordinate: MoodCoordinate(valence: 30, arousal: 0)),
            MoodEntry(hash: 1, coordinate: MoodCoordinate(valence: 0, arousal: 50)),
            MoodEntry(hash: 5, coordinate: MoodCoordinate(valence: 10, arousal: 0)),
        ]
        let ranked = MoodCompass.nearest(to: target, in: entries, limit: 4)
        XCTAssertEqual(ranked.map(\.hash), [2, 5, 9, 7])
        XCTAssertEqual(MoodCompass.nearest(to: target, in: entries, limit: 0), [])
        XCTAssertEqual(MoodCompass.nearest(to: target, in: entries, limit: -1), [])

        // Duplicate hashes are considered once.
        let duplicated = entries + [MoodEntry(hash: 2, coordinate: MoodCoordinate(valence: 0, arousal: 0))]
        XCTAssertEqual(MoodCompass.nearest(to: target, in: duplicated, limit: 3).map(\.hash),
                       [2, 5, 9])
        // Default limit is 20.
        let many = (1...30).map {
            MoodEntry(hash: UInt64($0), coordinate: MoodCoordinate(valence: Int8($0), arousal: 0))
        }
        XCTAssertEqual(MoodCompass.nearest(to: target, in: many).count, 20)
    }

    // MARK: - DNMC sidecar

    func testTableEncodeDecodeRoundTripAndLayout() throws {
        let entries = [
            MoodEntry(hash: 0x0102_0304_0506_0708,
                      coordinate: MoodCoordinate(valence: -71, arousal: 71)),
            MoodEntry(hash: 0xFFFF_FFFF_FFFF_FFFF,
                      coordinate: MoodCoordinate(valence: 100, arousal: -100)),
            MoodEntry(hash: 42, coordinate: MoodCoordinate(valence: 0, arousal: 0)),
        ]
        let table = MoodCompassTable(entries: entries)
        let data = table.encoded
        XCTAssertEqual(data.count, 12 + entries.count * 12 + 4)

        let bytes = Array(data)
        XCTAssertEqual(Array(bytes[0..<4]), Array("DNMC".utf8))
        XCTAssertEqual(RecordBytes.u32(bytes, at: 0), 0x434D_4E44)
        XCTAssertEqual(RecordBytes.u32(bytes, at: 4), 1)
        XCTAssertEqual(RecordBytes.u32(bytes, at: 8), UInt32(entries.count))

        let firstBase = 12
        XCTAssertEqual(RecordBytes.u64(bytes, at: firstBase), 0x0102_0304_0506_0708)
        XCTAssertEqual(Int8(bitPattern: bytes[firstBase + 8]), -71)
        XCTAssertEqual(Int8(bitPattern: bytes[firstBase + 9]), 71)
        XCTAssertEqual(RecordBytes.u16(bytes, at: firstBase + 10), 0)

        let checksumOffset = bytes.count - 4
        XCTAssertEqual(RecordBytes.u32(bytes, at: checksumOffset),
                       RecordCRC32C.checksum(bytes[..<checksumOffset]))
        XCTAssertEqual(MoodCompassTable.decode(data), table)
    }

    func testTableDecodeRefusesCorruptOrInvalidRecords() {
        let table = MoodCompassTable(entries: [
            MoodEntry(hash: 7, coordinate: MoodCoordinate(valence: 25, arousal: -40)),
        ])
        let valid = table.encoded

        XCTAssertNil(MoodCompassTable.decode(Data()))
        XCTAssertNil(MoodCompassTable.decode(valid.prefix(valid.count - 1)))
        var extended = valid
        extended.append(0)
        XCTAssertNil(MoodCompassTable.decode(extended))

        var badMagic = valid
        badMagic[0] ^= 0xFF
        XCTAssertNil(MoodCompassTable.decode(badMagic))

        var badVersion = valid
        badVersion[4] = 2
        XCTAssertNil(MoodCompassTable.decode(badVersion))

        var badCRC = valid
        badCRC[14] ^= 0x01
        XCTAssertNil(MoodCompassTable.decode(badCRC))

        var badReserved = Array(valid)
        badReserved[22] = 1
        let reservedFixed = reseal(badReserved)
        XCTAssertNil(MoodCompassTable.decode(Data(reservedFixed)))

        var badValence = Array(valid)
        badValence[20] = UInt8(bitPattern: Int8(101))
        XCTAssertNil(MoodCompassTable.decode(Data(reseal(badValence))))

        var badCount = Array(valid)
        RecordBytes.put(UInt32(2), into: &badCount, at: 8)
        XCTAssertNil(MoodCompassTable.decode(Data(reseal(badCount))))
    }

    func testTableAtomicWriteAndLoadAtDenPodPath() throws {
        let root = FileManager.default.temporaryDirectory
            .appendingPathComponent("mood-compass-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        let expectedURL = root.appendingPathComponent(".denpod/mood-compass.bin")
        XCTAssertEqual(MoodCompassTable.fileURL(in: root), expectedURL)
        XCTAssertNil(MoodCompassTable.load(from: root))

        let table = MoodCompassTable(entries: [
            MoodEntry(hash: 11, coordinate: MoodCoordinate(valence: 40, arousal: 60)),
            MoodEntry(hash: 12, coordinate: MoodCoordinate(valence: -40, arousal: -60)),
        ])
        try table.write(to: root)
        XCTAssertTrue(FileManager.default.fileExists(atPath: expectedURL.path))
        XCTAssertEqual(MoodCompassTable.load(from: root), table)
        XCTAssertEqual(try Data(contentsOf: expectedURL), table.encoded)

        let replacement = MoodCompassTable(entries: [
            MoodEntry(hash: 99, coordinate: MoodCoordinate(valence: 0, arousal: 0)),
        ])
        try replacement.write(to: root)
        XCTAssertEqual(MoodCompassTable.load(from: root), replacement)
        XCTAssertEqual(try Data(contentsOf: expectedURL), replacement.encoded)

        // Corrupt bytes on disk load as nil rather than a wrong table.
        var corrupt = try Data(contentsOf: expectedURL)
        corrupt[0] ^= 0xFF
        try corrupt.write(to: expectedURL, options: .atomic)
        XCTAssertNil(MoodCompassTable.load(from: root))
    }

    private func reseal(_ bytes: [UInt8]) -> [UInt8] {
        var output = bytes
        let checksumOffset = output.count - 4
        RecordBytes.put(RecordCRC32C.checksum(output[..<checksumOffset]),
                        into: &output, at: checksumOffset)
        return output
    }
}
