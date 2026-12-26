import AVFoundation
import Foundation
import XCTest
@testable import DenPodCompanion
@testable import DenPodApp

final class AudioCraftTests: XCTestCase {

    private func profile(hash: UInt64,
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

    private func writeAudio(at url: URL,
                            sampleRate: Double = 16_000,
                            frames: Int,
                            amplitude: Float = 0.5) throws {
        guard let format = AVAudioFormat(standardFormatWithSampleRate: sampleRate,
                                         channels: 1),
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
        let frequency = 2.0 * Double.pi * 440.0
        for frame in 0..<frames {
            data[0][frame] = Float(Double(amplitude) *
                                   sin(frequency * Double(frame) / sampleRate))
        }
        let file = try AVAudioFile(forWriting: url, settings: format.settings)
        try file.write(from: buffer)
    }

    func testDiscoverHubExposesAudioCraftSuite() {
        XCTAssertTrue(DiscoverSection.allCases.contains(.audioCraft))
        XCTAssertEqual(DiscoverSection.audioCraft.title, "Audio Craft")
        XCTAssertEqual(AudioCraftMode.allCases.map(\.title),
                       ["Mastering Vault", "Transitions"])
    }

    func testStyleBadgeNamesAndTimingSummary() {
        let from = profile(hash: 1, trailing: 300, bpm: 120, pulse: 150)
        let to = profile(hash: 2, leading: 100, bpm: 124, pulse: 150)

        XCTAssertEqual(TransitionStyle.gaplessPreserve.audioCraftBadgeName, "Gapless")
        XCTAssertEqual(TransitionStyle.trimSilence.audioCraftBadgeName, "Trim Silence")
        XCTAssertEqual(TransitionStyle.softCrossfade.audioCraftBadgeName, "Soft Crossfade")
        XCTAssertEqual(TransitionStyle.beatMatchedCrossfade.audioCraftBadgeName,
                       "Beat-Matched Crossfade")

        let cue = TransitionCue(fromHash: 1, toHash: 2,
                                style: .beatMatchedCrossfade,
                                outroTrimMS: 300, introTrimMS: 100,
                                crossfadeMS: 1_200, reason: "test")
        XCTAssertEqual(AudioCraftFormat.transitionTimingSummary(for: cue),
                       "Overlap 1.200 s · Gap 0.000 s · Trim 0.300 s tail / 0.100 s head")
        XCTAssertTrue(AudioCraftFormat.styleExplanation(for: cue,
                                                        from: from, to: to)
            .contains("120 and 124 BPM"))

        let trimCue = IntelligentTransitions.planTransition(
            from: profile(hash: 3, trailing: 2_000),
            to: profile(hash: 4, leading: 500)
        )
        XCTAssertTrue(AudioCraftFormat.styleExplanation(
            for: trimCue,
            from: profile(hash: 3, trailing: 2_000),
            to: profile(hash: 4, leading: 500)
        ).contains("dead air"))
    }

    func testExportDocumentSummarisesCues() throws {
        let from = profile(hash: 11, trailing: 300)
        let to = profile(hash: 22, leading: 0)
        let cue = IntelligentTransitions.planTransition(from: from, to: to)
        let transition = AudioCraftPlannedTransition(
            id: 0,
            cue: cue,
            fromTitle: "First Track",
            toTitle: "Second Track",
            fromProfile: from,
            toProfile: to,
            fromSource: .localAudio,
            toSource: .cachedDNA
        )

        let document = AudioCraftFormat.exportDocument(for: [transition])
        XCTAssertEqual(document.cueCount, 1)
        XCTAssertEqual(document.totalOverlapSeconds,
                       Double(cue.crossfadeMS) / 1000.0, accuracy: 1e-9)
        XCTAssertEqual(document.cues.first?.styleName,
                       cue.style.audioCraftBadgeName)
        XCTAssertEqual(document.cues.first?.fromTitle, "First Track")
        XCTAssertEqual(document.cues.first?.fromEdgeSource, "Local audio")
        XCTAssertEqual(document.cues.first?.toEdgeSource, "Cached Sonic DNA")

        let data = try AudioCraftFormat.exportJSONData(for: [transition])
        let decoded = try JSONDecoder().decode(AudioCraftCueSummaryDocument.self,
                                               from: data)
        XCTAssertEqual(decoded, document)
    }

    func testFormattingAndMappingHelpers() {
        XCTAssertEqual(AudioCraftFormat.signedMilliseconds(50), "+50 ms")
        XCTAssertEqual(AudioCraftFormat.signedMilliseconds(-30), "-30 ms")
        XCTAssertEqual(AudioCraftFormat.signedMilliseconds(0), "0 ms")
        XCTAssertEqual(AudioCraftFormat.signedDecibels(2.345), "+2.35 dB")
        XCTAssertEqual(AudioCraftFormat.signedDecibels(-0.001), "+0.00 dB")
        XCTAssertEqual(AudioCraftFormat.preciseClock(milliseconds: 83_300), "1:23.300")
        XCTAssertEqual(AudioCraftFormat.preciseClock(milliseconds: 3_723_004),
                       "1:02:03.004")
        XCTAssertEqual(AudioCraftFormat.estimatedRMS(energyByte: 255), 1.0,
                       accuracy: 1e-9)
        XCTAssertEqual(AudioCraftFormat.estimatedRMS(energyByte: 0), 0.001,
                       accuracy: 1e-12)

        let reference = VaultEdition(id: "ref", label: "Original",
                                     contentHashHex: "a", timeOffsetMS: 120,
                                     gainAdjustmentDB: 1.5)
        let candidate = VaultEdition(id: "cand", label: "Remaster",
                                     contentHashHex: "b", timeOffsetMS: 170,
                                     gainAdjustmentDB: -1.0)
        let result = AudioCraftAlignmentResult.make(
            method: .localAudio,
            reference: reference,
            candidate: candidate,
            offsetMS: 50,
            correlation: 0.99,
            gainAdjustmentDB: -2.5,
            referenceDynamics: 140,
            candidateDynamics: 110,
            referenceEnergy: 200,
            candidateEnergy: 180,
            referenceDurationMS: 200_000,
            candidateDurationMS: 200_050,
            detail: "test"
        )
        XCTAssertEqual(result.offsetLabel, "+50 ms")
        XCTAssertEqual(result.gainLabel, "-2.50 dB")
        XCTAssertEqual(result.referenceEdition.timeOffsetMS, 0)
        XCTAssertEqual(result.candidateEdition.timeOffsetMS, 50)
        XCTAssertEqual(MasteringVault.mappedPositionMS(
            fromPositionMS: 10_000,
            fromEdition: result.referenceEdition,
            toEdition: result.candidateEdition), 10_050)
        XCTAssertEqual(MasteringVault.mappedPositionMS(
            fromPositionMS: 10_050,
            fromEdition: result.candidateEdition,
            toEdition: result.referenceEdition), 10_000)
    }

    func testEnvelopeReaderMeasuresLocalAudio() throws {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodAudioCraft-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("tone.wav")
        try writeAudio(at: url, sampleRate: 16_000, frames: 16_000, amplitude: 0.5)

        let envelope = try AudioCraftEnvelopeReader.read(url: url, hopMS: 50)
        XCTAssertEqual(envelope.durationMS, 1_000)
        XCTAssertEqual(envelope.envelope.count, 20)
        XCTAssertGreaterThan(envelope.rms, 0.30)
        XCTAssertLessThan(envelope.rms, 0.40)
        XCTAssertTrue(envelope.envelope.allSatisfy { $0 > 0.30 })
    }
}
