// DenPod companion — Audio Craft's pure formatting, export and measurement.
//
// Nothing in this file opens a file or asks for a device unless a person
// presses a button in one of the two workshop views. The envelope reader and
// the exported cue document live here so both views and the tests share one
// contract.

import Accelerate
import AVFoundation
import Foundation
import DenPodCompanion

extension TransitionStyle {
    var audioCraftBadgeName: String {
        switch self {
        case .gaplessPreserve: return "Gapless"
        case .trimSilence: return "Trim Silence"
        case .softCrossfade: return "Soft Crossfade"
        case .beatMatchedCrossfade: return "Beat-Matched Crossfade"
        }
    }
}

// MARK: - Shared formatting and pure planning helpers

enum AudioCraftFormat {
    static func signedMilliseconds(_ milliseconds: Int32) -> String {
        let value = Int(milliseconds)
        if value == 0 { return "0 ms" }
        return String(format: "%+d ms", value)
    }

    static func signedDecibels(_ decibels: Double) -> String {
        let safe = decibels.isFinite ? decibels : 0
        let normalized = abs(safe) < 0.005 ? 0 : safe
        return String(format: "%+.2f dB", normalized)
    }

    static func seconds(_ milliseconds: UInt32) -> String {
        String(format: "%.3f s", Double(milliseconds) / 1000.0)
    }

    /// Exact overlap, boundary gap and trims for a planned cue, in seconds.
    static func transitionTimingSummary(for cue: TransitionCue) -> String {
        let overlap = String(format: "%.3f s", Double(cue.crossfadeMS) / 1000.0)
        let gap = String(format: "%.3f s", 0.0)
        return "Overlap \(overlap) · Gap \(gap) · Trim \(seconds(cue.outroTrimMS)) tail / \(seconds(cue.introTrimMS)) head"
    }

    static func preciseClock(milliseconds: UInt64) -> String {
        let total = Int(milliseconds)
        let hours = total / 3_600_000
        let minutes = (total % 3_600_000) / 60_000
        let secs = (total % 60_000) / 1000
        let millis = total % 1000
        if hours > 0 {
            return String(format: "%d:%02d:%02d.%03d", hours, minutes, secs, millis)
        }
        return String(format: "%d:%02d.%03d", minutes, secs, millis)
    }

    /// Inverse of `SonicDNA`'s energy byte: -60 dBFS maps to 0, 0 dBFS to 255.
    static func estimatedRMS(energyByte: UInt8) -> Double {
        let fraction = Double(energyByte) / 255.0
        return pow(10.0, 3.0 * (fraction - 1.0))
    }

    static func styleExplanation(for cue: TransitionCue,
                                 from: TrackEdgeProfile,
                                 to: TrackEdgeProfile) -> String {
        switch cue.style {
        case .gaplessPreserve:
            return "Both edges are active with near-zero silence, so the tracks join cleanly with no fade, overlap or gap."
        case .trimSilence:
            return "Long dead air at the boundary is trimmed before the join — \(from.trailingSilenceMS) ms from the outgoing tail and \(to.leadingSilenceMS) ms from the incoming head."
        case .beatMatchedCrossfade:
            return "Both edges carry a strong pulse and the tempos (\(from.bpm) and \(to.bpm) BPM) are within 6%, so the crossfade locks to the beat."
        case .softCrossfade:
            return "A gentle fade-out tail and intro overlap use an equal-power soft crossfade to keep the join continuous."
        }
    }

    static func exportDocument(for transitions: [AudioCraftPlannedTransition])
        -> AudioCraftCueSummaryDocument {
        let cues = transitions.map { transition -> AudioCraftCueSummary in
            let cue = transition.cue
            return AudioCraftCueSummary(
                index: transition.id + 1,
                fromTitle: transition.fromTitle,
                toTitle: transition.toTitle,
                style: cue.style.rawValue,
                styleName: cue.style.audioCraftBadgeName,
                reason: cue.reason,
                explanation: styleExplanation(for: cue,
                                             from: transition.fromProfile,
                                             to: transition.toProfile),
                overlapSeconds: Double(cue.crossfadeMS) / 1000.0,
                gapSeconds: 0,
                outroTrimSeconds: Double(cue.outroTrimMS) / 1000.0,
                introTrimSeconds: Double(cue.introTrimMS) / 1000.0,
                fromBPM: transition.fromProfile.bpm,
                toBPM: transition.toProfile.bpm,
                fromEdgeSource: transition.fromSource.title,
                toEdgeSource: transition.toSource.title
            )
        }
        return AudioCraftCueSummaryDocument(
            cueCount: cues.count,
            totalOverlapSeconds: cues.reduce(0) { $0 + $1.overlapSeconds },
            cues: cues
        )
    }

    static func exportJSONData(for transitions: [AudioCraftPlannedTransition]) throws -> Data {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        return try encoder.encode(exportDocument(for: transitions))
    }
}

// MARK: - Export types

struct AudioCraftCueSummary: Codable, Equatable, Sendable {
    let index: Int
    let fromTitle: String
    let toTitle: String
    let style: String
    let styleName: String
    let reason: String
    let explanation: String
    let overlapSeconds: Double
    let gapSeconds: Double
    let outroTrimSeconds: Double
    let introTrimSeconds: Double
    let fromBPM: UInt8
    let toBPM: UInt8
    let fromEdgeSource: String
    let toEdgeSource: String
}

struct AudioCraftCueSummaryDocument: Codable, Equatable, Sendable {
    let cueCount: Int
    let totalOverlapSeconds: Double
    let cues: [AudioCraftCueSummary]
}

enum AudioCraftEdgeSource: String, Equatable, Sendable {
    case localAudio
    case cachedDNA
    case metadata

    var title: String {
        switch self {
        case .localAudio: return "Local audio"
        case .cachedDNA: return "Cached Sonic DNA"
        case .metadata: return "Metadata only"
        }
    }
}

struct AudioCraftPlannedTransition: Identifiable, Equatable, Sendable {
    let id: Int
    let cue: TransitionCue
    let fromTitle: String
    let toTitle: String
    let fromProfile: TrackEdgeProfile
    let toProfile: TrackEdgeProfile
    let fromSource: AudioCraftEdgeSource
    let toSource: AudioCraftEdgeSource
}

// MARK: - Local audio envelope reading

struct AudioCraftEnvelope: Equatable, Sendable {
    let envelope: [Float]
    let rms: Double
    let durationMS: UInt32
}

struct AudioCraftLocalAlignment: Sendable {
    let offsetMS: Int32
    let correlation: Double
    let gainAdjustmentDB: Double
    let referenceDurationMS: UInt32
    let candidateDurationMS: UInt32
}

enum AudioCraftEnvelopeReader {
    static let defaultHopMS = 50

    /// Read a local audio file once into RMS envelope steps plus its overall
    /// RMS, using vDSP for every sum of squares.
    static func read(url: URL, hopMS: Int = defaultHopMS) throws -> AudioCraftEnvelope {
        let file = try AVAudioFile(forReading: url,
                                   commonFormat: .pcmFormatFloat32,
                                   interleaved: false)
        let format = file.processingFormat
        let sampleRate = format.sampleRate
        let channels = Int(format.channelCount)
        let length = file.length
        guard length > 0, channels > 0, sampleRate > 0,
              let buffer = AVAudioPCMBuffer(pcmFormat: format,
                                            frameCapacity: 32_768) else {
            throw CocoaError(.fileReadCorruptFile)
        }

        let safeHopMS = max(1, hopMS)
        let hopFrames = max(1, Int((sampleRate * Double(safeHopMS) / 1000.0).rounded()))
        var envelope: [Float] = []
        envelope.reserveCapacity(Int(length / Int64(hopFrames)) + 1)
        var hopSum = 0.0
        var hopSamples = 0
        var hopFilled = 0
        var totalSum = 0.0
        var totalSamples: Int64 = 0
        var remaining = length

        while remaining > 0 {
            let want = AVAudioFrameCount(min(Int64(buffer.frameCapacity), remaining))
            try file.read(into: buffer, frameCount: want)
            let frames = Int(buffer.frameLength)
            if frames == 0 { break }
            guard let data = buffer.floatChannelData else {
                throw CocoaError(.fileReadCorruptFile)
            }
            var offset = 0
            while offset < frames {
                let take = min(frames - offset, hopFrames - hopFilled)
                guard take > 0 else { break }
                var chunkSum = 0.0
                for channel in 0..<channels {
                    var value: Float = 0
                    vDSP_svesq(data[channel].advanced(by: offset), 1, &value,
                               vDSP_Length(take))
                    guard value.isFinite else {
                        throw CocoaError(.fileReadCorruptFile)
                    }
                    chunkSum += Double(value)
                }
                hopSum += chunkSum
                totalSum += chunkSum
                hopSamples += take * channels
                totalSamples += Int64(take * channels)
                hopFilled += take
                offset += take
                if hopFilled == hopFrames {
                    let rms = hopSamples > 0
                        ? (hopSum / Double(hopSamples)).squareRoot() : 0
                    envelope.append(Float(rms))
                    hopSum = 0
                    hopSamples = 0
                    hopFilled = 0
                }
            }
            remaining -= Int64(frames)
        }

        if hopFilled > 0, hopSamples > 0 {
            let rms = (hopSum / Double(hopSamples)).squareRoot()
            envelope.append(Float(rms))
        }
        let overall = totalSamples > 0
            ? (totalSum / Double(totalSamples)).squareRoot() : 0
        guard overall.isFinite else { throw CocoaError(.fileReadCorruptFile) }
        let durationMS = UInt32(clamping: Int(
            (Double(length) / sampleRate * 1000.0).rounded()))
        return AudioCraftEnvelope(envelope: envelope,
                                  rms: overall,
                                  durationMS: durationMS)
    }
}

// MARK: - Mastering Vault alignment result

enum AudioCraftAlignmentMethod: String, Equatable, Sendable {
    case localAudio
    case sonicDNA
    case vaultRecords

    var title: String {
        switch self {
        case .localAudio: return "Local audio · envelope alignment"
        case .sonicDNA: return "Sonic DNA · energy & dynamics"
        case .vaultRecords: return "Vault records · saved metadata"
        }
    }

    /// Plain-language title shown above a comparison result.
    var plainTitle: String {
        switch self {
        case .localAudio: return "Measured from your local audio files"
        case .sonicDNA: return "Estimated from cached Sonic DNA"
        case .vaultRecords: return "Using saved vault records"
        }
    }
}

struct AudioCraftAlignmentResult: Equatable, Sendable {
    let method: AudioCraftAlignmentMethod
    let offsetMS: Int32
    let correlation: Double?
    let gainAdjustmentDB: Double
    /// Effective editions for `MasteringVault.mappedPositionMS`: the reference
    /// sits at 0 ms and the candidate at `offsetMS`.
    let referenceEdition: VaultEdition
    let candidateEdition: VaultEdition
    let referenceDynamics: UInt8?
    let candidateDynamics: UInt8?
    let referenceEnergy: UInt8?
    let candidateEnergy: UInt8?
    let referenceDurationMS: UInt32
    let candidateDurationMS: UInt32
    let detail: String

    var offsetLabel: String { AudioCraftFormat.signedMilliseconds(offsetMS) }
    var gainLabel: String { AudioCraftFormat.signedDecibels(gainAdjustmentDB) }

    static func make(method: AudioCraftAlignmentMethod,
                     reference: VaultEdition,
                     candidate: VaultEdition,
                     offsetMS: Int32,
                     correlation: Double?,
                     gainAdjustmentDB: Double,
                     referenceDynamics: UInt8?,
                     candidateDynamics: UInt8?,
                     referenceEnergy: UInt8?,
                     candidateEnergy: UInt8?,
                     referenceDurationMS: UInt32,
                     candidateDurationMS: UInt32,
                     detail: String) -> AudioCraftAlignmentResult {
        let normalizedReference = VaultEdition(
            id: reference.id,
            label: reference.label,
            year: reference.year,
            contentHashHex: reference.contentHashHex,
            timeOffsetMS: 0,
            gainAdjustmentDB: 0,
            dynamicsScore: reference.dynamicsScore
        )
        let normalizedCandidate = VaultEdition(
            id: candidate.id,
            label: candidate.label,
            year: candidate.year,
            contentHashHex: candidate.contentHashHex,
            timeOffsetMS: offsetMS,
            gainAdjustmentDB: gainAdjustmentDB,
            dynamicsScore: candidate.dynamicsScore
        )
        return AudioCraftAlignmentResult(
            method: method,
            offsetMS: offsetMS,
            correlation: correlation,
            gainAdjustmentDB: gainAdjustmentDB,
            referenceEdition: normalizedReference,
            candidateEdition: normalizedCandidate,
            referenceDynamics: referenceDynamics,
            candidateDynamics: candidateDynamics,
            referenceEnergy: referenceEnergy,
            candidateEnergy: candidateEnergy,
            referenceDurationMS: referenceDurationMS,
            candidateDurationMS: candidateDurationMS,
            detail: detail
        )
    }
}
