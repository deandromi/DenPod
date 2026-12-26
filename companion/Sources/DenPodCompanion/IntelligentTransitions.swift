// DenPod companion — Roadmap #8: intelligent transitions.
//
// Three small, offline decisions that let the Mac prepare seamless joins
// without touching the device's real-time budget:
//
//   * `analyseEdges` measures the first and last eight seconds of a track:
//     leading/trailing silence below -45 dBFS, edge RMS energy, and the
//     fingerprint's tempo/pulse when a `SonicDNA` is supplied.
//   * `planTransition` picks a style from those edge facts. Gapless is
//     preserved when both edges are active and clean, beat-matched crossfades
//     are used for compatible grooves, soft crossfades for gentle edges, and
//     long dead air is trimmed.
//   * `renderCrossfadeBridge` pre-renders an equal-power (`cos`/`sin`) overlap
//     from an outro tail and an intro head so the sync can carry a finished
//     bridge instead of asking the device to compute one.
//
// The audio path is deliberately sequential and uses Accelerate's vDSP for
// every sum-of-squares; no FFT or decode is repeated here beyond reading the
// two edge windows.

import Accelerate
import AVFoundation
import Foundation

/// The edge of one track, reduced to the facts a transition planner needs.
public struct TrackEdgeProfile: Equatable, Codable, Sendable {
    public let hash: UInt64
    public let leadingSilenceMS: UInt32
    public let trailingSilenceMS: UInt32
    public let introEnergy: UInt8
    public let outroEnergy: UInt8
    public let bpm: UInt8
    public let pulse: UInt8
    public let durationMS: UInt32

    public init(hash: UInt64,
                leadingSilenceMS: UInt32 = 0,
                trailingSilenceMS: UInt32 = 0,
                introEnergy: UInt8 = 0,
                outroEnergy: UInt8 = 0,
                bpm: UInt8 = 0,
                pulse: UInt8 = 0,
                durationMS: UInt32 = 0) {
        self.hash = hash
        self.leadingSilenceMS = leadingSilenceMS
        self.trailingSilenceMS = trailingSilenceMS
        self.introEnergy = introEnergy
        self.outroEnergy = outroEnergy
        self.bpm = bpm
        self.pulse = pulse
        self.durationMS = durationMS
    }
}

/// How the bridge between two tracks should be built.
public enum TransitionStyle: String, Codable, Equatable, Sendable {
    case gaplessPreserve
    case trimSilence
    case softCrossfade
    case beatMatchedCrossfade
}

/// The plan for joining `fromHash` into `toHash`.
public struct TransitionCue: Equatable, Codable, Sendable {
    public let fromHash: UInt64
    public let toHash: UInt64
    public let style: TransitionStyle
    /// Milliseconds to trim from the end of the outgoing track.
    public let outroTrimMS: UInt32
    /// Milliseconds to trim from the start of the incoming track.
    public let introTrimMS: UInt32
    /// Length of the equal-power crossfade; zero for gapless and hard trims.
    public let crossfadeMS: UInt32
    public let reason: String

    public init(fromHash: UInt64, toHash: UInt64, style: TransitionStyle,
                outroTrimMS: UInt32 = 0, introTrimMS: UInt32 = 0,
                crossfadeMS: UInt32 = 0, reason: String = "") {
        self.fromHash = fromHash
        self.toHash = toHash
        self.style = style
        self.outroTrimMS = outroTrimMS
        self.introTrimMS = introTrimMS
        self.crossfadeMS = crossfadeMS
        self.reason = reason
    }
}

public enum IntelligentTransitions {
    /// How much of each end is inspected by `analyseEdges`.
    public static let edgeWindowSeconds: Double = 8.0
    /// Anything whose RMS is below -45 dBFS counts as silence.
    public static let silenceThresholdDBFS: Double = -45.0

    /// Planning thresholds, documented so a caller can reason about the cue.
    public static let nearZeroSilenceMS: UInt32 = 250
    public static let longDeadAirMS: UInt32 = 750
    public static let activeEnergyFloor: UInt8 = 32
    public static let strongPulseFloor: UInt8 = 96
    public static let bpmTolerancePercent: Double = 0.06

    private static let silenceLinearThreshold =
        pow(10.0, silenceThresholdDBFS / 20.0)

    // MARK: - Edge analysis

    /// Read only the first and last eight seconds of `url`, measuring silence
    /// and RMS energy with vDSP. Tempo and pulse come from `dna` when present.
    public static func analyseEdges(url: URL, hash: UInt64,
                                    dna: SonicDNA? = nil) throws -> TrackEdgeProfile {
        let file = try AVAudioFile(forReading: url,
                                   commonFormat: .pcmFormatFloat32,
                                   interleaved: false)
        let format = file.processingFormat
        let length = file.length
        let sampleRate = format.sampleRate
        let channels = Int(format.channelCount)

        guard length > 0, channels > 0, sampleRate > 0 else {
            throw CocoaError(.fileReadCorruptFile)
        }

        let windowFrames = max(1, min(length,
            Int64((edgeWindowSeconds * sampleRate).rounded())))
        let intro = try readRegion(file: file, startFrame: 0,
                                   frameCount: Int(windowFrames),
                                   channels: channels)
        let outroStart = max(0, length - windowFrames)
        let outro = try readRegion(file: file, startFrame: outroStart,
                                   frameCount: Int(windowFrames),
                                   channels: channels)

        let leadingFrames = leadingSilenceFrames(channels: intro,
                                                 sampleRate: sampleRate)
        let trailingFrames = trailingSilenceFrames(channels: outro,
                                                   sampleRate: sampleRate)

        let leadingMS = milliseconds(frames: leadingFrames,
                                     sampleRate: sampleRate)
        let trailingMS = milliseconds(frames: trailingFrames,
                                      sampleRate: sampleRate)
        let introEnergy = energyByte(rms: regionRMS(intro))
        let outroEnergy = energyByte(rms: regionRMS(outro))
        let durationMS = UInt32(clamping: Int(
            (Double(length) / sampleRate * 1000.0).rounded()))

        return TrackEdgeProfile(
            hash: hash,
            leadingSilenceMS: leadingMS,
            trailingSilenceMS: trailingMS,
            introEnergy: introEnergy,
            outroEnergy: outroEnergy,
            bpm: dna?.bpm ?? 0,
            pulse: dna?.pulse ?? 0,
            durationMS: durationMS)
    }

    private static func readRegion(file: AVAudioFile, startFrame: Int64,
                                   frameCount: Int,
                                   channels: Int) throws -> [[Float]] {
        guard frameCount > 0 else {
            return Array(repeating: [], count: channels)
        }
        let format = file.processingFormat
        let chunkFrames = min(frameCount, 16_384)
        guard let buffer = AVAudioPCMBuffer(
            pcmFormat: format,
            frameCapacity: AVAudioFrameCount(chunkFrames)) else {
            throw CocoaError(.fileReadCorruptFile)
        }

        file.framePosition = startFrame
        var result = [[Float]](repeating: [], count: channels)
        for channel in 0..<channels {
            result[channel].reserveCapacity(frameCount)
        }

        var remaining = frameCount
        while remaining > 0 {
            let want = min(remaining, chunkFrames)
            try file.read(into: buffer, frameCount: AVAudioFrameCount(want))
            let got = Int(buffer.frameLength)
            if got <= 0 { break }
            guard let data = buffer.floatChannelData else {
                throw CocoaError(.fileReadCorruptFile)
            }
            for channel in 0..<channels {
                result[channel].append(contentsOf:
                    UnsafeBufferPointer(start: data[channel], count: got))
            }
            remaining -= got
        }
        return result
    }

    private static func leadingSilenceFrames(channels: [[Float]],
                                              sampleRate: Double) -> Int {
        guard let first = channels.first, !first.isEmpty else { return 0 }
        let total = first.count
        let hop = max(1, Int((sampleRate / 1000.0).rounded()))
        var offset = 0
        while offset < total {
            let count = min(hop, total - offset)
            if !chunkIsSilent(channels: channels, start: offset, count: count) {
                break
            }
            offset += count
        }
        return offset
    }

    private static func trailingSilenceFrames(channels: [[Float]],
                                               sampleRate: Double) -> Int {
        guard let first = channels.first, !first.isEmpty else { return 0 }
        let total = first.count
        let hop = max(1, Int((sampleRate / 1000.0).rounded()))
        var offset = total
        while offset > 0 {
            let start = max(0, offset - hop)
            let count = offset - start
            if !chunkIsSilent(channels: channels, start: start, count: count) {
                break
            }
            offset = start
        }
        return total - offset
    }

    private static func chunkIsSilent(channels: [[Float]], start: Int,
                                       count: Int) -> Bool {
        guard count > 0 else { return true }
        var sum = 0.0
        var counted = 0
        for channel in channels where channel.count >= start + count {
            var value: Float = 0
            channel.withUnsafeBufferPointer { pointer in
                guard let base = pointer.baseAddress else { return }
                vDSP_svesq(base + start, 1, &value, vDSP_Length(count))
            }
            sum += Double(value)
            counted += count
        }
        guard counted > 0, sum.isFinite, sum >= 0 else { return true }
        let rms = (sum / Double(counted)).squareRoot()
        return rms < silenceLinearThreshold
    }

    private static func regionRMS(_ channels: [[Float]]) -> Double {
        var sum = 0.0
        var sampleCount = 0
        for channel in channels {
            let count = channel.count
            guard count > 0 else { continue }
            var value: Float = 0
            vDSP_svesq(channel, 1, &value, vDSP_Length(count))
            sum += Double(value)
            sampleCount += count
        }
        guard sampleCount > 0, sum.isFinite, sum > 0 else { return 0 }
        return (sum / Double(sampleCount)).squareRoot()
    }

    private static func milliseconds(frames: Int, sampleRate: Double) -> UInt32 {
        guard frames > 0, sampleRate > 0 else { return 0 }
        return UInt32(clamping: Int(
            (Double(frames) / sampleRate * 1000.0).rounded()))
    }

    /// Same mapping as `SonicDNA.energy`: -60 dBFS maps to 0, 0 dBFS to 255.
    private static func energyByte(rms: Double) -> UInt8 {
        guard rms.isFinite, rms > 0 else { return 0 }
        let normalized = min(1.0, max(0.0, 1.0 + log10(rms) / 3.0))
        return UInt8((normalized * 255.0).rounded())
    }

    // MARK: - Planning

    /// Pick the transition style from the two edge profiles.
    public static func planTransition(from a: TrackEdgeProfile,
                                      to b: TrackEdgeProfile) -> TransitionCue {
        let longDeadAir = a.trailingSilenceMS >= longDeadAirMS ||
                          b.leadingSilenceMS >= longDeadAirMS
        if longDeadAir {
            let outroTrim = safeTrim(silenceMS: a.trailingSilenceMS,
                                     durationMS: a.durationMS)
            let introTrim = safeTrim(silenceMS: b.leadingSilenceMS,
                                     durationMS: b.durationMS)
            let longest = max(a.trailingSilenceMS, b.leadingSilenceMS)
            return TransitionCue(
                fromHash: a.hash, toHash: b.hash, style: .trimSilence,
                outroTrimMS: outroTrim, introTrimMS: introTrim,
                crossfadeMS: 0,
                reason: "long dead air (\(longest) ms) is trimmed before joining")
        }

        let outroReady = a.outroEnergy >= activeEnergyFloor &&
                         a.trailingSilenceMS <= nearZeroSilenceMS
        let introReady = b.introEnergy >= activeEnergyFloor &&
                         b.leadingSilenceMS <= nearZeroSilenceMS
        if outroReady && introReady {
            return TransitionCue(
                fromHash: a.hash, toHash: b.hash, style: .gaplessPreserve,
                outroTrimMS: 0, introTrimMS: 0, crossfadeMS: 0,
                reason: "both edges are active with near-zero silence; gapless boundary preserved")
        }

        let outroTrim = safeTrim(silenceMS: a.trailingSilenceMS,
                                 durationMS: a.durationMS)
        let introTrim = safeTrim(silenceMS: b.leadingSilenceMS,
                                 durationMS: b.durationMS)

        let strongPulse = a.pulse >= strongPulseFloor &&
                          b.pulse >= strongPulseFloor
        if strongPulse && compatibleBPM(a.bpm, b.bpm) {
            let averageBPM = (Double(a.bpm) + Double(b.bpm)) / 2.0
            let barMS = Int((4.0 * 60_000.0 / averageBPM).rounded())
            let desired = min(4_000, max(500, barMS))
            let crossfade = clampedCrossfade(desired, a: a, b: b,
                                             outroTrimMS: outroTrim,
                                             introTrimMS: introTrim)
            return TransitionCue(
                fromHash: a.hash, toHash: b.hash,
                style: .beatMatchedCrossfade,
                outroTrimMS: outroTrim, introTrimMS: introTrim,
                crossfadeMS: crossfade,
                reason: "both edges carry strong pulse and \(a.bpm)/\(b.bpm) BPM are within 6%; beat-matched crossfade")
        }

        let crossfade = clampedCrossfade(1_200, a: a, b: b,
                                         outroTrimMS: outroTrim,
                                         introTrimMS: introTrim)
        return TransitionCue(
            fromHash: a.hash, toHash: b.hash, style: .softCrossfade,
            outroTrimMS: outroTrim, introTrimMS: introTrim,
            crossfadeMS: crossfade,
            reason: "gentle outro/intro overlap uses a soft equal-power crossfade")
    }

    private static func compatibleBPM(_ a: UInt8, _ b: UInt8) -> Bool {
        guard a > 0, b > 0 else { return false }
        let higher = max(Double(a), Double(b))
        guard higher > 0 else { return false }
        return abs(Double(a) - Double(b)) / higher <= bpmTolerancePercent
    }

    private static func safeTrim(silenceMS: UInt32,
                                 durationMS: UInt32) -> UInt32 {
        guard durationMS > 0 else { return silenceMS }
        return min(silenceMS, durationMS / 2)
    }

    private static func clampedCrossfade(_ desired: Int,
                                         a: TrackEdgeProfile,
                                         b: TrackEdgeProfile,
                                         outroTrimMS: UInt32,
                                         introTrimMS: UInt32) -> UInt32 {
        let wanted = max(0, desired)
        var available = Int.max
        if a.durationMS > 0 {
            available = min(available,
                            max(0, Int(a.durationMS) - Int(outroTrimMS)))
        }
        if b.durationMS > 0 {
            available = min(available,
                            max(0, Int(b.durationMS) - Int(introTrimMS)))
        }
        if available == Int.max {
            return UInt32(clamping: wanted)
        }
        return UInt32(clamping: max(0, min(wanted, available)))
    }

    // MARK: - Bridge rendering

    /// Equal-power crossfade of the overlap between `outroSamples` and
    /// `introSamples`. The returned buffer is the overlap only: its length is
    /// the shorter input's length. Both inputs are streams of sample frames;
    /// mono and interleaved stereo work with the three-argument call because
    /// the same gain curve is applied to every sample, or pass `channelCount:
    /// 2` for an interleaved stereo stream so both channels advance together.
    public static func renderCrossfadeBridge(outroSamples: [Float],
                                             introSamples: [Float],
                                             sampleRate: Double) -> [Float] {
        renderCrossfadeBridge(outroSamples: outroSamples,
                              introSamples: introSamples,
                              sampleRate: sampleRate,
                              channelCount: 1)
    }

    /// Channel-aware overload for interleaved streams. `channelCount` must be
    /// at least 1; a trailing partial frame is ignored.
    public static func renderCrossfadeBridge(outroSamples: [Float],
                                             introSamples: [Float],
                                             sampleRate: Double,
                                             channelCount: Int) -> [Float] {
        let channels = max(1, channelCount)
        let outroFrames = outroSamples.count / channels
        let introFrames = introSamples.count / channels
        let frames = min(outroFrames, introFrames)
        guard frames > 0 else { return [] }

        let safeRate = sampleRate.isFinite && sampleRate > 0 ? sampleRate : 1
        let span = Double(frames - 1)
        let duration = span / safeRate
        var output = [Float](repeating: 0, count: frames * channels)

        for frame in 0..<frames {
            let t: Double
            if frames == 1 {
                t = 0.5
            } else if duration > 0 {
                t = min(1.0, max(0.0, (Double(frame) / safeRate) / duration))
            } else {
                t = Double(frame) / span
            }
            let angle = t * Double.pi / 2.0
            let outroGain = Float(cos(angle))
            let introGain = Float(sin(angle))
            let base = frame * channels
            for channel in 0..<channels {
                let index = base + channel
                output[index] = outroSamples[index] * outroGain +
                                introSamples[index] * introGain
            }
        }
        return output
    }
}
