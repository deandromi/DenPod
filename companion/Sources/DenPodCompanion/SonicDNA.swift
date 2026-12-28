import Accelerate
import AVFoundation
import Foundation

/// The fixed on-disk size of both the `.dna` and `.sim` sidecar records.
/// Also used as the read cap so an oversized file is refused before its
/// bytes are loaded into memory.
private let sonicSidecarByteCount = 128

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

    /// A plain-language similarity: 100 means the same fingerprint, and the
    /// value falls off exponentially with distance so a small spectral
    /// difference still reads as "very similar" rather than "99%".
    public func similarityPercent(to other: Self) -> UInt8 {
        let d = distance(to: other)
        if !d.isFinite || d < 0 { return 0 }
        if d == 0 { return 100 }
        return UInt8(clamping: Int(max(1.0, min(100.0, (exp(-d * 1.1) * 100.0).rounded()))))
    }

    /// Ranked neighbours with their similarity, for the companion's
    /// "Find Similar" and the device's `.sim` sidecar alike.
    public func nearestMatches(in library: [Self],
                               limit: Int = SonicDNAMatches.maxMatches) -> [SonicDNAMatch] {
        nearest(in: library, limit: limit).map {
            SonicDNAMatch(hash: $0.hash, similarityPercent: similarityPercent(to: $0))
        }
    }

    // MARK: - plain-language descriptors

    /// The eight spectral bands, low to high, as a person names them.
    public static let bandLabels: [String] =
        ["Sub", "Bass", "Low", "Mid", "Upper", "Presence", "Brilliance", "Air"]

    public var energyLabel: String {
        switch energy {
        case 0..<64: return "Calm"
        case 64..<128: return "Moderate"
        case 128..<192: return "Energetic"
        default: return "Intense"
        }
    }

    public var dynamicsLabel: String {
        switch dynamics {
        case 0..<64: return "Compressed"
        case 64..<128: return "Balanced"
        case 128..<192: return "Dynamic"
        default: return "Wide"
        }
    }

    public var pulseLabel: String {
        switch pulse {
        case 0..<40: return "Free-flowing"
        case 40..<100: return "Gentle pulse"
        case 100..<170: return "Steady groove"
        default: return "Driving beat"
        }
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
        // Read through the canonical mount-containment helper: it refuses
        // symlink components and symlink targets, non-regular files and
        // files over the record-size cap BEFORE loading bytes. An absent or
        // unsafe path reads as nil, as before.
        guard let data = try? SafeMountPath.readVerifiedFile(
            url, relativeTo: mount, maximumBytes: sonicSidecarByteCount
        ) else { return nil }
        return decode(data, hash: hash)
    }

    public func write(to mount: URL) throws {
        let url = Self.fileURL(hash: hash, mount: mount)
        // Create the Covers directory only after verifying it stays inside
        // the mount (and re-verify after creation), then write through the
        // verified file URL. SafeMountPathError propagates when the path
        // escapes the mount or crosses a symlink.
        _ = try SafeMountPath.createVerifiedDirectory(
            url.deletingLastPathComponent(), relativeTo: mount)
        let verifiedURL = try SafeMountPath.verifiedFileURL(url,
                                                            relativeTo: mount)
        try encoded.write(to: verifiedURL, options: .atomic)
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

/// One neighbour in a `.sim` sidecar: the neighbour's fingerprint hash and
/// how similar it sounds, as a whole percentage.
public struct SonicDNAMatch: Equatable, Sendable {
    public let hash: UInt64
    public let similarityPercent: UInt8

    public init(hash: UInt64, similarityPercent: UInt8) {
        self.hash = hash
        // The `.sim` record stores whole percentages 0...100. Clamp at
        // init so the accepted value, the encoded byte and the decoded
        // read-back all agree; previously 101...255 were accepted, clamped
        // only at encode time, and the post-write read-back comparison then
        // threw after the file had already been written.
        self.similarityPercent = min(similarityPercent, 100)
    }
}

/// The 128-byte `Covers/<16-hex-lowercase>.sim` sidecar the iPod firmware
/// reads for "Find Similar" on the device. The layout is fixed:
///
///   0..3     magic "DNM1" (0x314D4E44 little-endian)
///   4..11    sourceHash (UInt64 LE)
///   12       count (UInt8, 0...12)
///   13..15   reserved, zero
///   16..111  12 × UInt64 LE neighbour hashes (0 for unused slots)
///   112..123 12 × UInt8 similarity percentages (0 for unused slots)
///   124..127 RecordCRC32C.checksum(bytes[..<124]) (UInt32 LE)
public struct SonicDNAMatches: Equatable, Sendable {
    public static let maxMatches = 12

    public let sourceHash: UInt64
    public let matches: [SonicDNAMatch]

    public init(sourceHash: UInt64, matches: [SonicDNAMatch]) {
        self.sourceHash = sourceHash
        self.matches = Array(matches.prefix(SonicDNAMatches.maxMatches))
    }

    private static let magic: UInt32 = 0x314D4E44 // "DNM1" LE

    public var encoded: Data {
        var bytes = [UInt8](repeating: 0, count: 128)
        RecordBytes.put(Self.magic, into: &bytes, at: 0)
        RecordBytes.put(sourceHash, into: &bytes, at: 4)
        bytes[12] = UInt8(matches.count)
        // 13..15 stay zero (reserved).
        for (index, match) in matches.enumerated() {
            RecordBytes.put(match.hash, into: &bytes, at: 16 + index * 8)
            bytes[112 + index] = min(match.similarityPercent, 100)
        }
        RecordBytes.put(RecordCRC32C.checksum(bytes[..<124]), into: &bytes, at: 124)
        return Data(bytes)
    }

    /// Decode a `.sim` sidecar, refusing anything that is not exactly the
    /// record this type writes: wrong length, wrong magic, wrong source hash,
    /// a count past the 12 slots, a percentage above 100, or a bad CRC-32C.
    public static func decode(_ data: Data, hash: UInt64) -> Self? {
        guard data.count == 128 else { return nil }
        let b = Array(data)
        guard RecordBytes.u32(b, at: 0) == magic,
              RecordBytes.u64(b, at: 4) == hash,
              RecordBytes.u32(b, at: 124) == RecordCRC32C.checksum(b[..<124])
        else { return nil }
        let count = Int(b[12])
        guard count <= maxMatches else { return nil }
        var matches: [SonicDNAMatch] = []
        matches.reserveCapacity(count)
        for index in 0..<count {
            let neighbourHash = RecordBytes.u64(b, at: 16 + index * 8)
            let pct = b[112 + index]
            guard pct <= 100 else { return nil }
            matches.append(SonicDNAMatch(hash: neighbourHash, similarityPercent: pct))
        }
        return Self(sourceHash: hash, matches: matches)
    }

    /// `Covers/<16-hex-lowercase>.sim` under the mounted volume.
    public static func fileURL(hash: UInt64, mount: URL) -> URL {
        DenPodCoverWriter.directory(in: mount)
            .appendingPathComponent(String(format: "%016llx.sim", hash))
    }

    /// The cached sidecar for `hash`, or nil when the file is absent, a
    /// symlink, outside the mount, the wrong size, or fails `decode`.
    public static func cached(hash: UInt64, mount: URL) -> Self? {
        let url = fileURL(hash: hash, mount: mount)
        // Same canonical containment read as `SonicDNA.cached`: symlink
        // chains, non-regular files and oversized files are refused before
        // any bytes are loaded; unsafe or absent paths read as nil.
        guard let data = try? SafeMountPath.readVerifiedFile(
            url, relativeTo: mount, maximumBytes: sonicSidecarByteCount
        ) else { return nil }
        return decode(data, hash: hash)
    }

    /// Atomic write through the canonical mount-containment helper (verified
    /// directory creation plus verified file URL) with read-back
    /// verification, matching `SonicDNA.write(to:)`.
    public func write(to mount: URL) throws {
        let url = Self.fileURL(hash: sourceHash, mount: mount)
        _ = try SafeMountPath.createVerifiedDirectory(
            url.deletingLastPathComponent(), relativeTo: mount)
        let verifiedURL = try SafeMountPath.verifiedFileURL(url,
                                                            relativeTo: mount)
        try encoded.write(to: verifiedURL, options: .atomic)
        guard Self.cached(hash: sourceHash, mount: mount) == self
        else { throw CocoaError(.fileWriteUnknown) }
    }

    /// Build the sidecar for one profile against the library: the nearest
    /// neighbours, each with its similarity percentage.
    public static func build(for profile: SonicDNA, in library: [SonicDNA],
                             limit: Int = maxMatches) -> Self {
        Self(sourceHash: profile.hash,
             matches: profile.nearestMatches(in: library, limit: limit))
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
