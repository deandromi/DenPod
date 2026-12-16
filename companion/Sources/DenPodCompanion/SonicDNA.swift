import Accelerate
import AVFoundation
import Foundation

/// A fixed-size offline descriptor. No names, genre labels or artwork enter the analysis.
public struct SonicDNA: Equatable, Sendable {
    public let hash: UInt64
    public let waveform: [UInt8]
    public let bands: [UInt8]
    public let energy: UInt8
    public let dynamics: UInt8
    public let bpm: UInt8       // zero means insufficient pulse evidence
    public let pulse: UInt8

    /// Lower is closer. Compare spectral shape independently of overall gain.
    public func distance(to other: Self) -> Double {
        var score = 0.0
        for (lhs, rhs) in zip(bands, other.bands) {
            let delta = (Double(lhs) - Double(rhs)) / 255
            score += delta * delta
        }
        score += abs(Double(energy) - Double(other.energy)) / 1020
        score += abs(Double(dynamics) - Double(other.dynamics)) / 510
        score += abs(Double(pulse) - Double(other.pulse)) / 510
        if bpm > 0 && other.bpm > 0 {
            let octaves = abs(log2(Double(bpm) / Double(other.bpm)))
            score += min(octaves, abs(1 - octaves) + 0.12) * Double(min(pulse, other.pulse)) / 255
        }
        return score
    }

    public func nearest(in library: [Self], limit: Int) -> [Self] {
        guard limit > 0 else { return [] }
        var seen = Set([hash])
        let scored = library.filter { seen.insert($0.hash).inserted }
            .map { (profile: $0, score: distance(to: $0)) }
        return scored.sorted { a, b in
            a.score == b.score ? a.profile.hash < b.profile.hash : a.score < b.score
        }.prefix(limit).map(\.profile)
    }

    private static let magic: UInt32 = 0x31534E44 // DNS1
    public var encoded: Data {
        var bytes = [UInt8](repeating: 0, count: 128)
        RecordBytes.put(Self.magic, into: &bytes, at: 0)
        RecordBytes.put(hash, into: &bytes, at: 4)
        bytes[12..<86] = waveform[...]
        bytes[86..<94] = bands[...]
        bytes[94] = energy
        bytes[95] = dynamics
        bytes[96] = bpm
        bytes[97] = pulse
        RecordBytes.put(RecordCRC32C.checksum(bytes[..<124]), into: &bytes, at: 124)
        return Data(bytes)
    }

    public static func decode(_ data: Data, hash: UInt64) -> Self? {
        guard data.count == 128 else { return nil }
        let b = Array(data)
        guard RecordBytes.u32(b, at: 0) == magic, RecordBytes.u64(b, at: 4) == hash,
              RecordBytes.u32(b, at: 124) == RecordCRC32C.checksum(b[..<124]) else { return nil }
        return Self(hash: hash, waveform: Array(b[12..<86]), bands: Array(b[86..<94]),
                    energy: b[94], dynamics: b[95], bpm: b[96], pulse: b[97])
    }

    public static func fileURL(hash: UInt64, mount: URL) -> URL {
        DenPodCoverWriter.directory(in: mount).appendingPathComponent(String(format: "%016llx.dna", hash))
    }

    public static func cached(hash: UInt64, mount: URL) -> Self? {
        let url = fileURL(hash: hash, mount: mount)
        guard let values = try? url.resourceValues(forKeys: [.fileSizeKey, .isSymbolicLinkKey]),
              values.fileSize == 128, values.isSymbolicLink != true,
              let data = try? Data(contentsOf: url) else { return nil }
        return decode(data, hash: hash)
    }

    public func write(to mount: URL) throws {
        let url = Self.fileURL(hash: hash, mount: mount)
        let directory = url.deletingLastPathComponent()
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        guard directory.resolvingSymlinksInPath().deletingLastPathComponent().path ==
              mount.resolvingSymlinksInPath().path else { throw CocoaError(.fileWriteNoPermission) }
        try encoded.write(to: url, options: .atomic)
        guard Self.cached(hash: hash, mount: mount) == self else { throw CocoaError(.fileWriteUnknown) }
    }

    private static func byte(_ value: Double) -> UInt8 {
        guard value.isFinite else { return 0 }
        return UInt8((max(0, min(1, value)) * 255).rounded())
    }

    /// One sequential decode. RMS covers every channel and every frame. Sample
    /// spectral shape with a Hann-windowed FFT per channel per block. Positive
    /// energy changes feed a bounded autocorrelation at approximately 100 Hz.
    public static func analyse(_ url: URL, hash: UInt64,
                               cancelled: @Sendable () -> Bool = { false }) throws -> Self {
        let file = try AVAudioFile(forReading: url, commonFormat: .pcmFormatFloat32, interleaved: false)
        let format = file.processingFormat
        let length = file.length
        let channels = Int(format.channelCount)
        let hop = max(1, Int((format.sampleRate / 100).rounded()))
        guard length > 0, channels > 0,
              let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: 8192),
              let samples = buffer.floatChannelData,
              let plan = vDSP_create_fftsetup(11, FFTRadix(kFFTRadix2)) else {
            throw CocoaError(.fileReadCorruptFile)
        }
        defer { vDSP_destroy_fftsetup(plan) }
        var spectrum = [Double](repeating: 0, count: 8)
        let bandIndex = (0..<1024).map { i in
            let hz = Double(i) * format.sampleRate / 2048
            return [80, 160, 320, 640, 1280, 2560, 5120].filter { Double($0) <= hz }.count
        }
        var window = [Float](repeating: 0, count: 2048)
        var real = window, imag = window, power = window
        vDSP_hann_window(&window, 2048, Int32(vDSP_HANN_NORM))
        var squares = [Double](repeating: 0, count: 74)
        var counts = [Int](repeating: 0, count: 74)
        var rhythm = Rhythm()
        var position: Int64 = 0
        var hopSum = 0.0
        var hopFrames = 0
        while position < length {
            try Task.checkCancellation()
            if cancelled() { throw CancellationError() }
            try file.read(into: buffer, frameCount: AVAudioFrameCount(min(8192, length - position)))
            let frames = Int(buffer.frameLength)
            if frames == 0 { break }
            for channel in 0..<channels {
                let n = min(frames, 2048)
                real.withUnsafeMutableBufferPointer { r in
                    imag.withUnsafeMutableBufferPointer { im in
                        vDSP_vclr(r.baseAddress!, 1, 2048)
                        vDSP_vclr(im.baseAddress!, 1, 2048)
                        vDSP_vmul(samples[channel], 1, window, 1, r.baseAddress!, 1, vDSP_Length(n))
                        var split = DSPSplitComplex(realp: r.baseAddress!, imagp: im.baseAddress!)
                        vDSP_fft_zip(plan, &split, 1, 11, FFTDirection(FFT_FORWARD))
                        vDSP_zvmags(&split, 1, &power, 1, 1024)
                    }
                }
                for i in 1..<1024 { spectrum[bandIndex[i]] += Double(power[i]) }
            }
            var offset = 0
            while offset < frames {
                let bin = Int(position * 74 / length)
                let end = (Int64(bin + 1) * length + 73) / 74
                let n = min(frames - offset, hop - hopFrames, Int(end - position))
                var sum = 0.0
                for c in 0..<channels {
                    var value: Float = 0
                    vDSP_svesq(samples[c] + offset, 1, &value, vDSP_Length(n))
                    sum += Double(value)
                }
                guard sum.isFinite else { throw CocoaError(.fileReadCorruptFile) }
                squares[bin] += sum
                counts[bin] += n * channels
                hopSum += sum
                hopFrames += n
                if hopFrames == hop {
                    rhythm.add(sqrt(hopSum / Double(hop * channels)))
                    hopFrames = 0
                    hopSum = 0
                }
                position += Int64(n)
                offset += n
            }
        }
        guard position > 0 else { throw CocoaError(.fileReadCorruptFile) }
        let rms = zip(squares, counts).map { sqrt($0 / Double(max(1, $1))) }
        let maximum = max(rms.max() ?? 0, 1e-10)
        let total = max(spectrum.reduce(0,+), 1e-20)
        let level = sqrt(squares.reduce(0,+) / Double(position) / Double(channels))
        let beat = rhythm.result(rate: format.sampleRate / Double(hop))
        return Self(hash: hash, waveform: rms.map { byte($0 / maximum) },
                    bands: spectrum.map { byte(sqrt($0 / total)) },
                    energy: byte(1 + log10(max(level, 1e-8)) / 3),
                    dynamics: byte((maximum - level) / maximum), bpm: beat.0, pulse: beat.1)
    }
}

private struct Rhythm {
    private var previous = 0.0
    private var recent = [Double](repeating: 0, count: 128)
    private var correlations = [Double](repeating: 0, count: 101)
    private var count = 0
    private var norm = 0.0

    mutating func add(_ level: Double) {
        let onset = max(0, level - previous - 0.002)
        previous = level
        recent[count & 127] = onset
        norm += onset * onset
        if onset > 0 {
            for lag in 33...100 { correlations[lag] += onset * recent[(count - lag) & 127] }
        }
        count += 1
    }

    func result(rate: Double) -> (UInt8, UInt8) {
        guard count >= 300, norm > 0, let lag = (33...100).max(by: {
            correlations[$0] < correlations[$1]
        }) else { return (0, 0) }
        let strength = min(1, correlations[lag] / norm)
        guard strength > 0.15 else { return (0, 0) }
        return (UInt8(clamping: Int((60 * rate / Double(lag)).rounded())), UInt8(strength * 255))
    }
}
