import AVFoundation
import XCTest
@testable import DenPodCompanion

final class IntelligentTransitionsTests: XCTestCase {

    private func makeDNA(hash: UInt64, bpm: UInt8, pulse: UInt8,
                         energy: UInt8 = 160) -> SonicDNA {
        SonicDNA(hash: hash,
                 waveform: [UInt8](repeating: 128, count: 74),
                 bands: [UInt8](repeating: 100, count: 8),
                 energy: energy, dynamics: 110, bpm: bpm, pulse: pulse)
    }

    private func writeAudio(at url: URL, sampleRate: Double = 16_000,
                            channels: Int = 2, frames: Int,
                            sample: (Int, Int, Double) -> Float) throws {
        guard let format = AVAudioFormat(standardFormatWithSampleRate: sampleRate,
                                         channels: AVAudioChannelCount(channels)),
              let buffer = AVAudioPCMBuffer(pcmFormat: format,
                                            frameCapacity: AVAudioFrameCount(frames))
        else {
            XCTFail("Could not allocate audio format/buffer")
            return
        }
        buffer.frameLength = AVAudioFrameCount(frames)
        guard let data = buffer.floatChannelData else {
            XCTFail("Missing float channel data")
            return
        }
        for channel in 0..<channels {
            for frame in 0..<frames {
                data[channel][frame] = sample(frame, channel, sampleRate)
            }
        }
        do {
            let file = try AVAudioFile(forWriting: url, settings: format.settings)
            try file.write(from: buffer)
        }
    }

    private func withTemporaryDirectory(_ body: (URL) throws -> Void) throws {
        let root = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodTransitions-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: root,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        try body(root)
    }

    // MARK: - analyseEdges

    func testAnalyseEdgesMeasuresSilenceEnergyAndDNA() throws {
        try withTemporaryDirectory { root in
            let url = root.appendingPathComponent("edges.wav")
            let sampleRate = 16_000.0
            let totalFrames = 160_000 // 10 s
            let toneStart = 16_000 // 1 s
            let toneEnd = 144_000  // 9 s
            let tone = 2.0 * Double.pi * 440.0

            try writeAudio(at: url, sampleRate: sampleRate,
                           channels: 2, frames: totalFrames) { frame, channel, rate in
                guard frame >= toneStart, frame < toneEnd else { return 0 }
                let value = 0.5 * sin(tone * Double(frame) / rate)
                return Float(channel == 0 ? value : -value)
            }

            let dna = makeDNA(hash: 42, bpm: 120, pulse: 210)
            let profile = try IntelligentTransitions.analyseEdges(
                url: url, hash: 42, dna: dna)

            XCTAssertEqual(profile.hash, 42)
            XCTAssertEqual(profile.durationMS, 10_000)
            XCTAssertEqual(profile.leadingSilenceMS, 1_000)
            XCTAssertEqual(profile.trailingSilenceMS, 1_000)
            XCTAssertGreaterThan(profile.introEnergy, 150)
            XCTAssertGreaterThan(profile.outroEnergy, 150)
            XCTAssertEqual(profile.introEnergy, profile.outroEnergy)
            XCTAssertEqual(profile.bpm, 120)
            XCTAssertEqual(profile.pulse, 210)
        }
    }

    func testAnalyseEdgesTreatsBelowMinus45DBFSAsSilence() throws {
        try withTemporaryDirectory { root in
            let url = root.appendingPathComponent("quiet-edges.wav")
            let sampleRate = 16_000.0
            let totalFrames = 96_000 // 6 s
            let quiet = 0.001 // -60 dBFS peak, RMS below -45 dBFS
            let frequency = 2.0 * Double.pi * 300.0

            try writeAudio(at: url, sampleRate: sampleRate,
                           channels: 1, frames: totalFrames) { frame, _, rate in
                let amplitude = (frame < 16_000 || frame >= 80_000) ? quiet : 0.5
                return Float(amplitude * sin(frequency * Double(frame) / rate))
            }

            let profile = try IntelligentTransitions.analyseEdges(url: url, hash: 7)
            XCTAssertEqual(profile.hash, 7)
            XCTAssertEqual(profile.leadingSilenceMS, 1_000)
            XCTAssertEqual(profile.trailingSilenceMS, 1_000)
            XCTAssertGreaterThan(profile.introEnergy, 100)
            XCTAssertGreaterThan(profile.outroEnergy, 100)
            XCTAssertEqual(profile.bpm, 0)
            XCTAssertEqual(profile.pulse, 0)
        }
    }

    func testAnalyseEdgesMonoActiveTrackHasNearZeroSilence() throws {
        try withTemporaryDirectory { root in
            let url = root.appendingPathComponent("active-mono.wav")
            let frequency = 2.0 * Double.pi * 220.0
            try writeAudio(at: url, sampleRate: 16_000, channels: 1,
                           frames: 32_000) { frame, _, rate in
                Float(0.4 * sin(frequency * Double(frame) / rate))
            }

            let profile = try IntelligentTransitions.analyseEdges(url: url, hash: 9)
            XCTAssertEqual(profile.durationMS, 2_000)
            XCTAssertLessThanOrEqual(profile.leadingSilenceMS, 2)
            XCTAssertLessThanOrEqual(profile.trailingSilenceMS, 2)
            XCTAssertGreaterThan(profile.introEnergy, 100)
            XCTAssertGreaterThan(profile.outroEnergy, 100)
        }
    }

    func testAnalyseEdgesAllSilentAndInvalidFile() throws {
        try withTemporaryDirectory { root in
            let silentURL = root.appendingPathComponent("silent.wav")
            try writeAudio(at: silentURL, frames: 32_000) { _, _, _ in 0 }
            let silent = try IntelligentTransitions.analyseEdges(url: silentURL,
                                                                 hash: 3)
            XCTAssertEqual(silent.introEnergy, 0)
            XCTAssertEqual(silent.outroEnergy, 0)
            XCTAssertEqual(silent.leadingSilenceMS, 2_000)
            XCTAssertEqual(silent.trailingSilenceMS, 2_000)

            let badURL = root.appendingPathComponent("not-audio.wav")
            try Data("not an audio file".utf8).write(to: badURL)
            XCTAssertThrowsError(try IntelligentTransitions.analyseEdges(
                url: badURL, hash: 4))
        }
    }

    // MARK: - planTransition

    private func profile(hash: UInt64 = 1,
                         leading: UInt32 = 0,
                         trailing: UInt32 = 0,
                         introEnergy: UInt8 = 200,
                         outroEnergy: UInt8 = 200,
                         bpm: UInt8 = 120,
                         pulse: UInt8 = 120,
                         duration: UInt32 = 200_000) -> TrackEdgeProfile {
        TrackEdgeProfile(hash: hash,
                         leadingSilenceMS: leading,
                         trailingSilenceMS: trailing,
                         introEnergy: introEnergy,
                         outroEnergy: outroEnergy,
                         bpm: bpm,
                         pulse: pulse,
                         durationMS: duration)
    }

    func testPlanGaplessPreserveWhenBothEdgesCleanAndActive() {
        let a = profile(hash: 1, trailing: 100, outroEnergy: 200, bpm: 90, pulse: 10)
        let b = profile(hash: 2, leading: 0, introEnergy: 200, bpm: 140, pulse: 0)
        let cue = IntelligentTransitions.planTransition(from: a, to: b)

        XCTAssertEqual(cue.fromHash, 1)
        XCTAssertEqual(cue.toHash, 2)
        XCTAssertEqual(cue.style, .gaplessPreserve)
        XCTAssertEqual(cue.outroTrimMS, 0)
        XCTAssertEqual(cue.introTrimMS, 0)
        XCTAssertEqual(cue.crossfadeMS, 0)
        XCTAssertFalse(cue.reason.isEmpty)
        XCTAssertTrue(cue.reason.contains("gapless"))
    }

    func testPlanTrimSilenceWhenLongDeadAirSeparatesTracks() {
        let a = profile(hash: 1, trailing: 2_000, bpm: 120, pulse: 150)
        let b = profile(hash: 2, leading: 500, bpm: 120, pulse: 150)
        let cue = IntelligentTransitions.planTransition(from: a, to: b)

        XCTAssertEqual(cue.style, .trimSilence)
        XCTAssertEqual(cue.outroTrimMS, 2_000)
        XCTAssertEqual(cue.introTrimMS, 500)
        XCTAssertEqual(cue.crossfadeMS, 0)
        XCTAssertTrue(cue.reason.contains("dead air"))

        // 750 ms is the documented boundary; just below falls through to the
        // gentle crossfade rather than a hard trim.
        let below = profile(hash: 3, trailing: 749, pulse: 0)
        let gentle = profile(hash: 4, leading: 100, introEnergy: 120,
                             outroEnergy: 120, pulse: 0)
        let belowCue = IntelligentTransitions.planTransition(from: below,
                                                              to: gentle)
        XCTAssertEqual(belowCue.style, .softCrossfade)
    }

    func testPlanBeatMatchedCrossfadeForCompatibleStrongPulse() {
        let a = profile(hash: 1, trailing: 300, outroEnergy: 200,
                        bpm: 120, pulse: 150)
        let b = profile(hash: 2, leading: 0, introEnergy: 200,
                        bpm: 127, pulse: 150)
        let cue = IntelligentTransitions.planTransition(from: a, to: b)

        XCTAssertEqual(cue.style, .beatMatchedCrossfade)
        XCTAssertEqual(cue.outroTrimMS, 300)
        XCTAssertEqual(cue.introTrimMS, 0)
        XCTAssertGreaterThan(cue.crossfadeMS, 0)
        XCTAssertTrue(cue.reason.contains("beat-matched"))
    }

    func testPlanBeatMatchedRequiresTempoWithinSixPercentAndStrongPulse() {
        let a = profile(hash: 1, trailing: 300, bpm: 120, pulse: 150)
        // 8 / 128 = 6.25%, outside the 6% window.
        let tooFar = profile(hash: 2, leading: 0, bpm: 128, pulse: 150)
        let tempoCue = IntelligentTransitions.planTransition(from: a, to: tooFar)
        XCTAssertEqual(tempoCue.style, .softCrossfade)

        // Same tempo but one side's pulse is below the strong-pulse floor.
        let weakPulse = profile(hash: 3, leading: 0, bpm: 120, pulse: 95)
        let pulseCue = IntelligentTransitions.planTransition(from: a,
                                                              to: weakPulse)
        XCTAssertEqual(pulseCue.style, .softCrossfade)

        // 7 / 127 = 5.51%, inside the window.
        let close = profile(hash: 4, leading: 0, bpm: 127, pulse: 150)
        XCTAssertEqual(IntelligentTransitions.planTransition(from: a, to: close).style,
                       .beatMatchedCrossfade)
    }

    func testPlanSoftCrossfadeForGentleOverlapAndShortTrackClamp() {
        let a = profile(hash: 1, trailing: 300, outroEnergy: 180, pulse: 20)
        let b = profile(hash: 2, leading: 100, introEnergy: 180, pulse: 20)
        let cue = IntelligentTransitions.planTransition(from: a, to: b)

        XCTAssertEqual(cue.style, .softCrossfade)
        XCTAssertEqual(cue.outroTrimMS, 300)
        XCTAssertEqual(cue.introTrimMS, 100)
        XCTAssertEqual(cue.crossfadeMS, 1_200)
        XCTAssertTrue(cue.reason.contains("soft"))

        // A very short track caps both the trim (at half its duration) and the
        // crossfade (at what remains after trimming).
        let short = profile(hash: 3, trailing: 300, outroEnergy: 180,
                            pulse: 20, duration: 500)
        let shortCue = IntelligentTransitions.planTransition(from: short, to: b)
        XCTAssertEqual(shortCue.style, .softCrossfade)
        XCTAssertEqual(shortCue.outroTrimMS, 250)
        XCTAssertLessThanOrEqual(shortCue.crossfadeMS, 250)
    }

    func testTransitionCueAndProfileCodableRoundTrip() throws {
        let cue = IntelligentTransitions.planTransition(
            from: profile(hash: 11, trailing: 300),
            to: profile(hash: 22, leading: 0))
        let data = try JSONEncoder().encode(cue)
        let decoded = try JSONDecoder().decode(TransitionCue.self, from: data)
        XCTAssertEqual(decoded, cue)

        let edge = TrackEdgeProfile(hash: 33, leadingSilenceMS: 10,
                                    trailingSilenceMS: 20, introEnergy: 100,
                                    outroEnergy: 110, bpm: 120, pulse: 130,
                                    durationMS: 200_000)
        let edgeData = try JSONEncoder().encode(edge)
        XCTAssertEqual(try JSONDecoder().decode(TrackEdgeProfile.self,
                                                from: edgeData), edge)
    }

    // MARK: - renderCrossfadeBridge

    func testRenderCrossfadeBridgeEqualPowerMono() {
        let count = 101
        let frame = 50
        let expected = Float(cos(Double.pi / 4.0))

        let fadeOut = IntelligentTransitions.renderCrossfadeBridge(
            outroSamples: [Float](repeating: 1, count: count),
            introSamples: [Float](repeating: 0, count: count),
            sampleRate: 44_100)
        XCTAssertEqual(fadeOut.count, count)
        XCTAssertEqual(fadeOut[0], 1, accuracy: 1e-5)
        XCTAssertEqual(fadeOut[frame], expected, accuracy: 1e-5)
        XCTAssertEqual(fadeOut[count - 1], 0, accuracy: 1e-5)

        let fadeIn = IntelligentTransitions.renderCrossfadeBridge(
            outroSamples: [Float](repeating: 0, count: count),
            introSamples: [Float](repeating: 1, count: count),
            sampleRate: 44_100)
        XCTAssertEqual(fadeIn[0], 0, accuracy: 1e-5)
        XCTAssertEqual(fadeIn[frame], Float(sin(Double.pi / 4.0)), accuracy: 1e-5)
        XCTAssertEqual(fadeIn[count - 1], 1, accuracy: 1e-5)

        // Constant signals on both sides sum to sqrt(2) at the centre: the
        // equal-power curves keep cos² + sin² = 1 at every point.
        let both = IntelligentTransitions.renderCrossfadeBridge(
            outroSamples: [Float](repeating: 1, count: count),
            introSamples: [Float](repeating: 1, count: count),
            sampleRate: 44_100)
        XCTAssertEqual(both[frame], Float(2.0.squareRoot()), accuracy: 1e-5)
        for index in 0..<count {
            let t = Double(index) / Double(count - 1)
            let angle = t * Double.pi / 2.0
            XCTAssertEqual(Double(both[index]),
                           cos(angle) + sin(angle), accuracy: 1e-5)
        }
    }

    func testRenderCrossfadeBridgeTruncatesToShorterInput() {
        let outro: [Float] = [1, 1, 1, 1, 1, 1, 1, 1, 1, 1]
        let intro: [Float] = [2, 2, 2, 2, 2]
        let bridge = IntelligentTransitions.renderCrossfadeBridge(
            outroSamples: outro, introSamples: intro, sampleRate: 16_000)
        XCTAssertEqual(bridge.count, 5)
        XCTAssertEqual(bridge[0], 1, accuracy: 1e-5)
        XCTAssertEqual(bridge[4], 2, accuracy: 1e-5)
        XCTAssertEqual(bridge[2], Float(cos(Double.pi / 4.0) + 2.0 * sin(Double.pi / 4.0)),
                       accuracy: 1e-5)

        XCTAssertEqual(IntelligentTransitions.renderCrossfadeBridge(
            outroSamples: [], introSamples: intro, sampleRate: 16_000), [])
        XCTAssertEqual(IntelligentTransitions.renderCrossfadeBridge(
            outroSamples: outro, introSamples: [], sampleRate: 16_000), [])
    }

    func testRenderCrossfadeBridgeInterleavedStereoKeepsChannelsAligned() {
        let frames = 101
        var outro = [Float](repeating: 0, count: frames * 2)
        var intro = [Float](repeating: 0, count: frames * 2)
        for frame in 0..<frames {
            outro[frame * 2] = 1.0       // left fades from 1
            outro[frame * 2 + 1] = 0.5   // right fades from 0.5
            intro[frame * 2] = 0.0       // left fades to 0
            intro[frame * 2 + 1] = 1.0   // right fades to 1
        }

        let bridge = IntelligentTransitions.renderCrossfadeBridge(
            outroSamples: outro, introSamples: intro,
            sampleRate: 44_100, channelCount: 2)
        XCTAssertEqual(bridge.count, frames * 2)

        let middle = 50
        let c = Float(cos(Double.pi / 4.0))
        let s = Float(sin(Double.pi / 4.0))
        XCTAssertEqual(bridge[0], 1, accuracy: 1e-5)
        XCTAssertEqual(bridge[1], 0.5, accuracy: 1e-5)
        XCTAssertEqual(bridge[middle * 2], c, accuracy: 1e-5)
        XCTAssertEqual(bridge[middle * 2 + 1], 0.5 * c + s, accuracy: 1e-5)
        XCTAssertEqual(bridge[(frames - 1) * 2], 0, accuracy: 1e-5)
        XCTAssertEqual(bridge[(frames - 1) * 2 + 1], 1, accuracy: 1e-5)
    }
}
