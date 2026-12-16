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
}
