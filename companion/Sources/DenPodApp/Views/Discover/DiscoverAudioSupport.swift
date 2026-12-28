// DenPod companion — pure playback helpers shared by the Discover rooms.
//
// No engine, no actor: every function here is a plain value transformation so
// the detached preview renderer and `DiscoverAudioPlayerTests` can use them
// without audio hardware or the main actor.

import AVFoundation
import Foundation
import DenPodCompanion

/// One segment of a live programme: a local audio file or a spoken line.
enum DiscoverAudioSegment: Sendable {
    case audio(url: URL, title: String)
    case spoken(text: String, title: String)
}

/// One side of a Mastering Vault A/B session.
struct DiscoverABSide: Sendable {
    let url: URL?
    let edition: VaultEdition
    let durationMS: UInt32
}

/// A rendered join preview, safe to carry back from the detached reader.
struct DiscoverPreviewMix: Sendable {
    let channels: [[Float]]
    let sampleRate: Double
}

enum DiscoverAudioDSP {
    /// dB clamped to the vault's ±18 dB loudness-match range. NaN falls back
    /// to unity; ±infinity clamps to the rails like a limiter.
    static func clampedGainDB(_ gainDB: Double) -> Double {
        guard !gainDB.isNaN else { return 0 }
        return max(-MasteringVault.gainClampDB, min(MasteringVault.gainClampDB, gainDB))
    }

    /// Linear amplitude multiplier for a gain in dB: `pow(10, dB / 20)`,
    /// derived from the clamped dB so extreme values can never blow up.
    static func linearGain(forGainDB gainDB: Double) -> Float {
        let linear = pow(10.0, clampedGainDB(gainDB) / 20.0)
        guard linear.isFinite else { return 1 }
        return Float(max(0.0, linear))
    }

    /// Sample-aligned A/B switch: the same musical moment in the other
    /// edition's timeline, via the vault's own position mapping.
    static func mappedSwitchPosition(currentPositionMS: UInt32,
                                     from fromEdition: VaultEdition,
                                     to toEdition: VaultEdition) -> UInt32 {
        MasteringVault.mappedPositionMS(fromPositionMS: currentPositionMS,
                                        fromEdition: fromEdition,
                                        toEdition: toEdition)
    }

    /// One channel of a join preview: the outgoing tail (after its trim), the
    /// equal-power crossfade bridge, then the incoming head (after its trim).
    /// With no crossfade the two edges simply concatenate.
    static func mixPreview(outgoing: [Float], incoming: [Float],
                           sampleRate: Double, cue: TransitionCue,
                           tailMS: UInt32 = 6_000, headMS: UInt32 = 6_000) -> [Float] {
        guard sampleRate.isFinite, sampleRate > 0,
              !outgoing.isEmpty, !incoming.isEmpty else { return [] }
        let rate = sampleRate
        func frames(_ ms: UInt32) -> Int {
            max(0, Int((Double(ms) * rate / 1000.0).rounded()))
        }
        let outEnd = max(0, outgoing.count - frames(cue.outroTrimMS))
        let outStart = max(0, outEnd - frames(tailMS))
        let tail = Array(outgoing[outStart..<outEnd])
        let inStart = min(incoming.count, frames(cue.introTrimMS))
        let inEnd = min(incoming.count, inStart + frames(headMS))
        guard inStart < inEnd else { return tail }
        let head = Array(incoming[inStart..<inEnd])
        let crossfade = min(frames(cue.crossfadeMS), tail.count, head.count)
        guard crossfade > 0 else { return tail + head }
        let bridge = IntelligentTransitions.renderCrossfadeBridge(
            outroSamples: Array(tail.suffix(crossfade)),
            introSamples: Array(head.prefix(crossfade)),
            sampleRate: rate)
        return Array(tail.prefix(tail.count - crossfade)) + bridge
            + Array(head.suffix(head.count - crossfade))
    }
}

/// Renders a join preview off the main actor: the outgoing tail, the
/// equal-power bridge and the incoming head, mixed per channel. Returns plain
/// arrays so the result can cross the actor boundary safely.
enum DiscoverPreviewRenderer {
    static func render(outgoingURL: URL, incomingURL: URL,
                       cue: TransitionCue) async throws -> DiscoverPreviewMix {
        try await Task.detached(priority: .userInitiated) {
            let outgoing = try AVAudioFile(forReading: outgoingURL,
                                           commonFormat: .pcmFormatFloat32,
                                           interleaved: false)
            let incoming = try AVAudioFile(forReading: incomingURL,
                                           commonFormat: .pcmFormatFloat32,
                                           interleaved: false)
            let format = outgoing.processingFormat
            let sampleRate = format.sampleRate
            let channels = Int(format.channelCount)
            guard sampleRate > 0, channels > 0,
                  incoming.processingFormat.sampleRate == sampleRate,
                  Int(incoming.processingFormat.channelCount) == channels else {
                throw CocoaError(.fileReadCorruptFile)
            }
            func readEdge(_ file: AVAudioFile, fromEnd: Bool,
                          maxMS: UInt32) throws -> [[Float]] {
                let wantFrames = min(file.length,
                                     Int64((Double(maxMS) * sampleRate / 1000.0).rounded()))
                guard wantFrames > 0 else {
                    return Array(repeating: [], count: channels)
                }
                file.framePosition = fromEnd ? max(0, file.length - wantFrames) : 0
                guard let buffer = AVAudioPCMBuffer(pcmFormat: format,
                                                    frameCapacity: AVAudioFrameCount(wantFrames)) else {
                    throw CocoaError(.fileReadCorruptFile)
                }
                try file.read(into: buffer, frameCount: AVAudioFrameCount(wantFrames))
                let frames = Int(buffer.frameLength)
                guard let data = buffer.floatChannelData else {
                    throw CocoaError(.fileReadCorruptFile)
                }
                return (0..<channels).map { channel in
                    Array(UnsafeBufferPointer(start: data[channel], count: frames))
                }
            }
            let tailMS: UInt32 = 6_000
            let headMS: UInt32 = 6_000
            let outgoingChannels = try readEdge(outgoing, fromEnd: true,
                                                maxMS: tailMS + cue.outroTrimMS)
            let incomingChannels = try readEdge(incoming, fromEnd: false,
                                                maxMS: headMS + cue.introTrimMS)
            var mixed: [[Float]] = []
            for channel in 0..<channels {
                mixed.append(DiscoverAudioDSP.mixPreview(
                    outgoing: outgoingChannels[channel],
                    incoming: incomingChannels[channel],
                    sampleRate: sampleRate, cue: cue,
                    tailMS: tailMS, headMS: headMS))
            }
            return DiscoverPreviewMix(channels: mixed, sampleRate: sampleRate)
        }.value
    }
}

/// Speech callbacks arrive off the main actor; hop back before advancing.
final class DiscoverSpeechDelegate: NSObject, AVSpeechSynthesizerDelegate {
    nonisolated(unsafe) var onFinish: (@Sendable () -> Void)?

    func speechSynthesizer(_ synthesizer: AVSpeechSynthesizer,
                           didFinish utterance: AVSpeechUtterance) {
        onFinish?()
    }
}
