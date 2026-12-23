import AVFoundation
import XCTest
@testable import DenPodCompanion

final class SonicDNATests: XCTestCase {
    func testAnalysisAndRanking() throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        let url = root.appendingPathComponent("Same title.wav")
        func tone(_ frequency: Double, _ hash: UInt64) throws -> SonicDNA {
            let format = AVAudioFormat(standardFormatWithSampleRate: 16000, channels: 2)!
            let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: 96000)!
            buffer.frameLength = 96000
            for i in 0..<96000 {
                let gain = i < 16000 || i % 8000 >= 3200 ? 0.0 : 0.6
                let value = Float(gain * sin(Double(i) * 2 * .pi * frequency / 16000))
                buffer.floatChannelData![0][i] = value
                buffer.floatChannelData![1][i] = -value
            }
            do {
                let output = try AVAudioFile(forWriting: url, settings: format.settings)
                try output.write(from: buffer)
            }
            return try SonicDNA.analyse(url, hash: hash)
        }
        let low = try tone(200, 1)
        let high = try tone(4000, 2)
        let close = try tone(215, 3)
        XCTAssertEqual(low.bpm, 120)
        XCTAssertEqual(low.waveform.count, 74)
        XCTAssertTrue(low.waveform.prefix(12).allSatisfy { $0 == 0 })
        XCTAssertEqual(low.waveform.max(), 255)
        XCTAssertEqual(low.nearest(in: [high, low, close, close], limit: 3).map(\.hash), [3, 2])
        XCTAssertGreaterThan(low.distance(to: high), low.distance(to: close))
        XCTAssertEqual(low.encoded.count, 128)
        try low.write(to: root)
        XCTAssertEqual(SonicDNA.cached(hash: 1, mount: root), low)
        XCTAssertNil(SonicDNA.decode(low.encoded, hash: 2))
        var broken = low.encoded
        broken[49] ^= 1
        XCTAssertNil(SonicDNA.decode(broken, hash: 1))
        let silent = try tone(0, 4)
        XCTAssertEqual(silent.bpm, 0)
        XCTAssertTrue(silent.waveform.allSatisfy { $0 == 0 })
    }

    // MARK: - similarityPercent

    private func makeProfile(hash: UInt64, bands: [UInt8], energy: UInt8 = 100,
                             dynamics: UInt8 = 100, bpm: UInt8 = 120,
                             pulse: UInt8 = 100) -> SonicDNA {
        SonicDNA(hash: hash,
                 waveform: [UInt8](repeating: 0, count: 74),
                 bands: bands, energy: energy, dynamics: dynamics,
                 bpm: bpm, pulse: pulse)
    }

    func testSimilarityPercentIdenticalIs100() {
        let a = makeProfile(hash: 1, bands: [10, 20, 30, 40, 50, 60, 70, 80])
        XCTAssertEqual(a.similarityPercent(to: a), 100)
    }

    func testSimilarityPercentCloseIsHigh() {
        let a = makeProfile(hash: 1, bands: [10, 20, 30, 40, 50, 60, 70, 80])
        let b = makeProfile(hash: 2, bands: [30, 40, 50, 60, 70, 80, 90, 100])
        let pct = a.similarityPercent(to: b)
        XCTAssertGreaterThan(pct, 50)
        XCTAssertLessThan(pct, 100)
    }

    func testSimilarityPercentVeryCloseRoundsTo100() {
        // Nearly identical fingerprints are "100% similar" — the exponential
        // curve saturates at the top rather than showing a misleading 99%.
        let a = makeProfile(hash: 1, bands: [10, 20, 30, 40, 50, 60, 70, 80])
        let b = makeProfile(hash: 2, bands: [11, 21, 31, 41, 51, 61, 71, 81])
        XCTAssertEqual(a.similarityPercent(to: b), 100)
    }

    func testSimilarityPercentDistantIsLow() {
        let a = makeProfile(hash: 1, bands: [0, 0, 0, 0, 0, 0, 0, 0],
                            energy: 0, dynamics: 0, bpm: 0, pulse: 0)
        let b = makeProfile(hash: 2, bands: [255, 255, 255, 255, 255, 255, 255, 255],
                            energy: 255, dynamics: 255, bpm: 200, pulse: 255)
        let pct = a.similarityPercent(to: b)
        XCTAssertGreaterThanOrEqual(pct, 1)
        XCTAssertLessThan(pct, 50)
    }

    func testSimilarityPercentNeverBelowOne() {
        let a = makeProfile(hash: 1, bands: [0, 0, 0, 0, 0, 0, 0, 0],
                            energy: 0, dynamics: 0, bpm: 0, pulse: 0)
        let b = makeProfile(hash: 2, bands: [255, 255, 255, 255, 255, 255, 255, 255],
                            energy: 255, dynamics: 255, bpm: 255, pulse: 255)
        XCTAssertGreaterThanOrEqual(a.similarityPercent(to: b), 1)
    }

    // MARK: - descriptor labels

    func testBandLabels() {
        XCTAssertEqual(SonicDNA.bandLabels.count, 8)
        XCTAssertEqual(SonicDNA.bandLabels[0], "Sub")
        XCTAssertEqual(SonicDNA.bandLabels[7], "Air")
    }

    func testEnergyLabel() {
        XCTAssertEqual(makeProfile(hash: 1, bands: [], energy: 0).energyLabel, "Calm")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], energy: 63).energyLabel, "Calm")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], energy: 64).energyLabel, "Moderate")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], energy: 127).energyLabel, "Moderate")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], energy: 128).energyLabel, "Energetic")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], energy: 191).energyLabel, "Energetic")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], energy: 192).energyLabel, "Intense")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], energy: 255).energyLabel, "Intense")
    }

    func testDynamicsLabel() {
        XCTAssertEqual(makeProfile(hash: 1, bands: [], dynamics: 0).dynamicsLabel, "Compressed")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], dynamics: 64).dynamicsLabel, "Balanced")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], dynamics: 128).dynamicsLabel, "Dynamic")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], dynamics: 192).dynamicsLabel, "Wide")
    }

    func testPulseLabel() {
        XCTAssertEqual(makeProfile(hash: 1, bands: [], pulse: 0).pulseLabel, "Free-flowing")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], pulse: 39).pulseLabel, "Free-flowing")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], pulse: 40).pulseLabel, "Gentle pulse")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], pulse: 99).pulseLabel, "Gentle pulse")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], pulse: 100).pulseLabel, "Steady groove")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], pulse: 169).pulseLabel, "Steady groove")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], pulse: 170).pulseLabel, "Driving beat")
        XCTAssertEqual(makeProfile(hash: 1, bands: [], pulse: 255).pulseLabel, "Driving beat")
    }

    // MARK: - nearestMatches

    func testNearestMatchesReturnsRankedWithPercentages() {
        let source = makeProfile(hash: 1, bands: [10, 20, 30, 40, 50, 60, 70, 80])
        let close = makeProfile(hash: 2, bands: [11, 21, 31, 41, 51, 61, 71, 81])
        let far = makeProfile(hash: 3, bands: [200, 200, 200, 200, 200, 200, 200, 200])
        let matches = source.nearestMatches(in: [source, close, far], limit: 12)
        XCTAssertEqual(matches.count, 2)
        XCTAssertEqual(matches[0].hash, 2)
        XCTAssertEqual(matches[1].hash, 3)
        XCTAssertGreaterThan(matches[0].similarityPercent, matches[1].similarityPercent)
    }

    func testNearestMatchesRespectsLimit() {
        let source = makeProfile(hash: 1, bands: [10, 20, 30, 40, 50, 60, 70, 80])
        var library: [SonicDNA] = [source]
        for i in 2...20 {
            library.append(makeProfile(hash: UInt64(i), bands: [10, 20, 30, 40, 50, 60, 70, 80]))
        }
        XCTAssertEqual(source.nearestMatches(in: library, limit: 5).count, 5)
        XCTAssertEqual(source.nearestMatches(in: library, limit: 0).count, 0)
    }

    func testNearestMatchesExcludesSelf() {
        let source = makeProfile(hash: 1, bands: [10, 20, 30, 40, 50, 60, 70, 80])
        let matches = source.nearestMatches(in: [source], limit: 12)
        XCTAssertTrue(matches.isEmpty)
    }

    // MARK: - SonicDNAMatches DNM1 sidecar

    func testMatchesEncodeIs128Bytes() {
        let matches = SonicDNAMatches(sourceHash: 0x1234, matches: [
            SonicDNAMatch(hash: 0xABCD, similarityPercent: 95),
            SonicDNAMatch(hash: 0xEF01, similarityPercent: 80),
        ])
        XCTAssertEqual(matches.encoded.count, 128)
    }

    func testMatchesEncodeDecodeRoundtrip() {
        let original = SonicDNAMatches(sourceHash: 0xDEADBEEF, matches: [
            SonicDNAMatch(hash: 0x1111, similarityPercent: 100),
            SonicDNAMatch(hash: 0x2222, similarityPercent: 85),
            SonicDNAMatch(hash: 0x3333, similarityPercent: 42),
        ])
        let decoded = SonicDNAMatches.decode(original.encoded, hash: 0xDEADBEEF)
        XCTAssertEqual(decoded, original)
    }

    func testMatchesEncodeMagicBytes() {
        let matches = SonicDNAMatches(sourceHash: 1, matches: [])
        let bytes = [UInt8](matches.encoded)
        // "DNM1" little-endian: 0x44 0x4E 0x4D 0x31
        XCTAssertEqual(bytes[0], 0x44)
        XCTAssertEqual(bytes[1], 0x4E)
        XCTAssertEqual(bytes[2], 0x4D)
        XCTAssertEqual(bytes[3], 0x31)
    }

    func testMatchesEncodeLayout() {
        let matches = SonicDNAMatches(sourceHash: 0x0102030405060708, matches: [
            SonicDNAMatch(hash: 0xAABBCCDDEEFF0011, similarityPercent: 99),
        ])
        let bytes = [UInt8](matches.encoded)
        // sourceHash at offset 4, little-endian
        XCTAssertEqual(bytes[4], 0x08)
        XCTAssertEqual(bytes[5], 0x07)
        XCTAssertEqual(bytes[6], 0x06)
        XCTAssertEqual(bytes[7], 0x05)
        XCTAssertEqual(bytes[8], 0x04)
        XCTAssertEqual(bytes[9], 0x03)
        XCTAssertEqual(bytes[10], 0x02)
        XCTAssertEqual(bytes[11], 0x01)
        // count at offset 12
        XCTAssertEqual(bytes[12], 1)
        // reserved 13..15 are zero
        XCTAssertEqual(bytes[13], 0)
        XCTAssertEqual(bytes[14], 0)
        XCTAssertEqual(bytes[15], 0)
        // first neighbour hash at offset 16, little-endian
        XCTAssertEqual(bytes[16], 0x11)
        XCTAssertEqual(bytes[17], 0x00)
        XCTAssertEqual(bytes[18], 0xFF)
        XCTAssertEqual(bytes[19], 0xEE)
        // first percentage at offset 112
        XCTAssertEqual(bytes[112], 99)
        // unused slots are zero
        XCTAssertEqual(bytes[113], 0)
        XCTAssertEqual(bytes[24], 0) // second neighbour hash slot
    }

    func testMatchesDecodeRejectsWrongLength() {
        let matches = SonicDNAMatches(sourceHash: 1, matches: [])
        var data = matches.encoded
        data.append(0)
        XCTAssertNil(SonicDNAMatches.decode(data, hash: 1))
        XCTAssertNil(SonicDNAMatches.decode(Data(), hash: 1))
    }

    func testMatchesDecodeRejectsWrongMagic() {
        let matches = SonicDNAMatches(sourceHash: 1, matches: [])
        var bytes = [UInt8](matches.encoded)
        bytes[0] = 0x00
        XCTAssertNil(SonicDNAMatches.decode(Data(bytes), hash: 1))
    }

    func testMatchesDecodeRejectsWrongSourceHash() {
        let matches = SonicDNAMatches(sourceHash: 1, matches: [])
        XCTAssertNil(SonicDNAMatches.decode(matches.encoded, hash: 2))
    }

    func testMatchesDecodeRejectsBadCRC() {
        let matches = SonicDNAMatches(sourceHash: 1, matches: [
            SonicDNAMatch(hash: 42, similarityPercent: 50),
        ])
        var bytes = [UInt8](matches.encoded)
        bytes[20] ^= 0xFF // corrupt a neighbour hash byte
        XCTAssertNil(SonicDNAMatches.decode(Data(bytes), hash: 1))
    }

    func testMatchesDecodeRejectsCountAbove12() {
        let matches = SonicDNAMatches(sourceHash: 1, matches: [])
        var bytes = [UInt8](matches.encoded)
        bytes[12] = 13
        // Recompute CRC so only the count check fires.
        let crc = RecordCRC32C.checksum(bytes[..<124])
        RecordBytes.put(crc, into: &bytes, at: 124)
        XCTAssertNil(SonicDNAMatches.decode(Data(bytes), hash: 1))
    }

    func testMatchesDecodeRejectsPercentAbove100() {
        let matches = SonicDNAMatches(sourceHash: 1, matches: [
            SonicDNAMatch(hash: 42, similarityPercent: 50),
        ])
        var bytes = [UInt8](matches.encoded)
        bytes[112] = 101
        let crc = RecordCRC32C.checksum(bytes[..<124])
        RecordBytes.put(crc, into: &bytes, at: 124)
        XCTAssertNil(SonicDNAMatches.decode(Data(bytes), hash: 1))
    }

    func testMatchesDecodeEmptyMatches() {
        let matches = SonicDNAMatches(sourceHash: 99, matches: [])
        let decoded = SonicDNAMatches.decode(matches.encoded, hash: 99)
        XCTAssertEqual(decoded, matches)
        XCTAssertEqual(decoded?.matches.count, 0)
    }

    func testMatchesDecodeMaxMatches() {
        let all = (0..<12).map {
            SonicDNAMatch(hash: UInt64($0 + 1), similarityPercent: UInt8($0 * 8))
        }
        let matches = SonicDNAMatches(sourceHash: 77, matches: all)
        let decoded = SonicDNAMatches.decode(matches.encoded, hash: 77)
        XCTAssertEqual(decoded, matches)
        XCTAssertEqual(decoded?.matches.count, 12)
    }

    func testMatchesInitClampsToMaxMatches() {
        let all = (0..<20).map {
            SonicDNAMatch(hash: UInt64($0 + 1), similarityPercent: 50)
        }
        let matches = SonicDNAMatches(sourceHash: 1, matches: all)
        XCTAssertEqual(matches.matches.count, 12)
    }

    // MARK: - file write / cache roundtrip

    func testMatchesWriteAndCachedRoundtrip() throws {
        let root = FileManager.default.temporaryDirectory
            .appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        let matches = SonicDNAMatches(sourceHash: 0xCAFE, matches: [
            SonicDNAMatch(hash: 0x1234, similarityPercent: 88),
            SonicDNAMatch(hash: 0x5678, similarityPercent: 72),
        ])
        try matches.write(to: root)

        let cached = SonicDNAMatches.cached(hash: 0xCAFE, mount: root)
        XCTAssertEqual(cached, matches)

        // Wrong hash returns nil.
        XCTAssertNil(SonicDNAMatches.cached(hash: 0x9999, mount: root))
    }

    func testMatchesFileURL() {
        let mount = URL(fileURLWithPath: "/Volumes/DenPod")
        let url = SonicDNAMatches.fileURL(hash: 0xABCD, mount: mount)
        XCTAssertEqual(url.lastPathComponent, "000000000000abcd.sim")
        XCTAssertEqual(url.deletingLastPathComponent().lastPathComponent, "Covers")
    }

    func testMatchesBuild() {
        let source = makeProfile(hash: 1, bands: [10, 20, 30, 40, 50, 60, 70, 80])
        let close = makeProfile(hash: 2, bands: [11, 21, 31, 41, 51, 61, 71, 81])
        let far = makeProfile(hash: 3, bands: [200, 200, 200, 200, 200, 200, 200, 200])
        let built = SonicDNAMatches.build(for: source, in: [source, close, far])
        XCTAssertEqual(built.sourceHash, 1)
        XCTAssertEqual(built.matches.count, 2)
        XCTAssertEqual(built.matches[0].hash, 2)
        XCTAssertEqual(built.matches[1].hash, 3)
    }

    func testMatchesBuildRespectsLimit() {
        let source = makeProfile(hash: 1, bands: [10, 20, 30, 40, 50, 60, 70, 80])
        var library: [SonicDNA] = [source]
        for i in 2...20 {
            library.append(makeProfile(hash: UInt64(i),
                                       bands: [10, 20, 30, 40, 50, 60, 70, 80]))
        }
        let built = SonicDNAMatches.build(for: source, in: library, limit: 3)
        XCTAssertEqual(built.matches.count, 3)
    }
}
