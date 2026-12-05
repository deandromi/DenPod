// DenPod companion — the simulator's speaker, on CoreAudio.
//
// The simulator's C library owns a stereo ring of signed 16-bit frames, filled
// by the firmware's own decoder through the fake I2S. This file is the drain:
// `AVAudioSourceNode` asks for frames on CoreAudio's real-time thread, the
// provider pulls them from that ring, and the result is converted to the
// float32 non-interleaved shape `AVAudioEngine` wants.
//
// Two rates matter: §11.5's 44.1 and 48 kHz. The engine is connected at 44.1
// and the render block uses a ratio when the library says the stream is 48, so
// a 48 kHz demo is not played 8.8% slow. The conversion is nearest-sample
// (zero hold); the audio lane's resampler is the one with the band-limited
// arithmetic, and this path is the Mac's monitoring output, not the device's
// signal chain.
//
// Nothing here decides a §5 visual or a §4 screen, and no sample is invented:
// an empty ring is silence, and a missing output device leaves `isActive`
// false rather than stopping the UI.

import AudioToolbox
import AVFoundation
import Foundation

/// The simulator's audio output. Safe to start, stop and mute from the main
/// thread; the render block only reads the two guarded flags and the immutable
/// provider.
public final class SimAudioOutput: @unchecked Sendable {

    /// Pull up to `maxFrames` interleaved stereo `Int16` pairs. The three
    /// trailing pointers are the library's own sample rate, knob and codec mute
    /// at the same instant as the samples.
    public typealias PCMProvider = @Sendable (
        UnsafeMutablePointer<Int16>,
        UInt32,
        UnsafeMutablePointer<UInt32>,
        UnsafeMutablePointer<UInt8>,
        UnsafeMutablePointer<UInt8>
    ) -> UInt32

    public static let outputSampleRate: Double = 44_100

    private let provider: PCMProvider
    private let engine = AVAudioEngine()
    private let controlLock = NSLock()

    /// The largest render the source node is prepared to answer. CoreAudio's
    /// slices are far smaller; the bound keeps a pathological device from
    /// making the render block allocate.
    private static let scratchFrames = 8_192
    private let scratch: UnsafeMutablePointer<Int16>

    private var sourceNode: AVAudioSourceNode?
    private var _userMuted = false
    private var _isActive = false
    private var _lastError: String?

    /// The rate the last pull reported. Only the render thread touches it; it
    /// sizes the next pull so the ring is drained at playback speed rather than
    /// in one large gulp.
    private var lastSourceRate: Double = 44_100

    public init(provider: @escaping PCMProvider) {
        self.provider = provider
        self.scratch = UnsafeMutablePointer<Int16>.allocate(
            capacity: Self.scratchFrames * 2)
        self.scratch.initialize(repeating: 0,
                                count: Self.scratchFrames * 2)
    }

    deinit {
        engine.stop()
        scratch.deinitialize(count: Self.scratchFrames * 2)
        scratch.deallocate()
    }

    // MARK: state

    /// True only while the engine is actually running. A machine with no output
    /// device answers false, and the simulator keeps drawing.
    public var isActive: Bool {
        controlLock.withLock { _isActive }
    }

    public var lastError: String? {
        controlLock.withLock { _lastError }
    }

    /// The speaker's mute. It multiplies the firmware's own codec mute; either
    /// one silences the output while the ring keeps draining.
    public var userMuted: Bool {
        get { controlLock.withLock { _userMuted } }
        set { controlLock.withLock { _userMuted = newValue } }
    }

    // MARK: lifecycle

    /// Open the default output device and start pulling. Errors are reported in
    /// `lastError`; they never throw into SwiftUI.
    public func start() {
        if sourceNode != nil { return }

        guard let format = AVAudioFormat(
            standardFormatWithSampleRate: Self.outputSampleRate,
            channels: 2) else {
            controlLock.withLock {
                _lastError = "AVAudioFormat refused 44.1 kHz stereo"
                _isActive = false
            }
            return
        }

        let node = AVAudioSourceNode(format: format) { [weak self] _, _,
            frameCount, audioBufferList -> OSStatus in
            guard let self else { return noErr }
            return self.render(frameCount: frameCount,
                               audioBufferList: audioBufferList)
        }

        engine.attach(node)
        engine.connect(node, to: engine.mainMixerNode, format: format)
        engine.mainMixerNode.outputVolume = 1
        engine.prepare()

        do {
            try engine.start()
            sourceNode = node
            controlLock.withLock {
                _isActive = true
                _lastError = nil
            }
        } catch {
            engine.detach(node)
            controlLock.withLock {
                _isActive = false
                _lastError = error.localizedDescription
            }
        }
    }

    public func stop() {
        engine.stop()
        if let node = sourceNode {
            engine.detach(node)
            sourceNode = nil
        }
        controlLock.withLock { _isActive = false }
    }

    // MARK: the render block

    private func render(frameCount: AVAudioFrameCount,
                        audioBufferList: UnsafeMutablePointer<AudioBufferList>) -> OSStatus {
        let buffers = UnsafeMutableAudioBufferListPointer(audioBufferList)
        let userMuted = controlLock.withLock { _userMuted }

        var sampleRate: UInt32 = UInt32(Self.outputSampleRate)
        var volume: UInt8 = 0
        var codecMuted: UInt8 = 1

        // The source rate is only known for certain after the pull writes it.
        // Size the request with the rate the previous render saw; 48 kHz is
        // the highest rate §11.5 plays, so two spare frames cover the rounding.
        let requested = min(
            Self.scratchFrames,
            max(1, Int((Double(frameCount)
                        * (lastSourceRate / Self.outputSampleRate)).rounded(.up))
                + (lastSourceRate == Self.outputSampleRate ? 0 : 1)))
        let pulled = provider(scratch, UInt32(requested), &sampleRate,
                              &volume, &codecMuted)
        if sampleRate != 0 {
            lastSourceRate = Double(sampleRate)
        }

        let gain: Float = (userMuted || codecMuted != 0 || volume == 0)
            ? 0 : Float(volume) / 255.0
        let sourceRate = sampleRate == 0
            ? Self.outputSampleRate : Double(sampleRate)
        let ratio = sourceRate / Self.outputSampleRate
        let usable = Int(min(pulled, UInt32(requested)))

        guard buffers.count > 0,
              let leftBase = buffers[0].mData?.assumingMemoryBound(to: Float.self)
        else {
            return noErr
        }
        let rightBase = buffers.count > 1
            ? buffers[1].mData?.assumingMemoryBound(to: Float.self)
            : nil

        if usable == 0 || gain == 0 {
            for frame in 0..<Int(frameCount) {
                leftBase[frame] = 0
                rightBase?[frame] = 0
            }
            return noErr
        }

        for frame in 0..<Int(frameCount) {
            let sourceFrame: Int
            if sourceRate == Self.outputSampleRate {
                sourceFrame = min(frame, usable - 1)
            } else {
                sourceFrame = min(Int(Double(frame) * ratio), usable - 1)
            }
            let left = Float(scratch[sourceFrame * 2]) / 32_768.0 * gain
            let right = Float(scratch[sourceFrame * 2 + 1]) / 32_768.0 * gain
            leftBase[frame] = left
            rightBase?[frame] = right
        }
        return noErr
    }
}
