// DenPod companion — the six formats that play, and the six that do not (§11.3).
//
// The list is not a preference: §11.3 settles it, and the reason each refused
// format is refused lives there. What this file adds is the one distinction the
// sync needs — a file the device can decode and a file it cannot — plus the two
// limits of §11.5 and §11.6 that turn a decodable file into one that still has to
// be rewritten before it will play.
//
// A file is playable when all three hold, and each failing one names a different
// transformation, which is why they are separate properties rather than one
// boolean. §11.3 says "cannot play" is written into the index at sync, so the
// device never attempts a file it cannot decode.

/// A container the device either decodes or does not.
public enum AudioFormat: String, CaseIterable, Sendable {
    // §11.3's six.
    case flac, alac, wav, aiff, mp3, aacLC

    // §11.3's refused, converted at sync.
    case vorbis, opus, heAAC, wma, ape, dsd

    /// A container this build has never heard of. Refused like the others, and
    /// named apart because "we do not know this" and "we decided against this"
    /// are different sentences in a report to a person.
    case unknown

    /// §11.3's table: the six with a decoder.
    public var deviceDecodable: Bool {
        switch self {
        case .flac, .alac, .wav, .aiff, .mp3, .aacLC:
            return true
        case .vorbis, .opus, .heAAC, .wma, .ape, .dsd, .unknown:
            return false
        }
    }

    /// Does the format keep the samples it was given?
    ///
    /// This is not the same question as `deviceDecodable`, and the difference is
    /// what §7.7's "it is never lossy" turns on. FLAC, ALAC, WAV and AIFF are
    /// lossless by construction. APE (Monkey's Audio) and DSD are the two refused
    /// formats that also preserve the source's samples: APE compresses them
    /// exactly, and DSD is an uncompressed 1-bit encoding rather than a lossy
    /// codec. The rest discard information by design.
    ///
    /// `.wma` is the one container that cannot answer: WMA Standard and WMA
    /// Lossless share the extension and this vocabulary has one case for both.
    /// It is treated as lossy, which is the common case, and reported as an open
    /// question — a lossless WMA would become AAC-LC, and the person would lose
    /// what they kept. `.unknown` is not claimed lossless for the same reason:
    /// the device could not decode it and this build cannot tell what it is.
    public var isLossless: Bool {
        switch self {
        case .flac, .alac, .wav, .aiff, .ape, .dsd:
            return true
        case .mp3, .aacLC, .vorbis, .opus, .heAAC, .wma, .unknown:
            return false
        }
    }

    /// The name §7.7's conversion list would use in front of a person.
    public var name: String {
        switch self {
        case .flac: return "FLAC"
        case .alac: return "ALAC"
        case .wav: return "WAV"
        case .aiff: return "AIFF"
        case .mp3: return "MP3"
        case .aacLC: return "AAC-LC"
        case .heAAC: return "HE-AAC"
        case .vorbis: return "Vorbis"
        case .opus: return "Opus"
        case .wma: return "WMA"
        case .ape: return "APE"
        case .dsd: return "DSD"
        case .unknown: return "an unknown format"
        }
    }
}

/// §11.5 and §11.6, as numbers rather than prose.
public enum DeviceLimits {
    /// "44.1 and 48 kHz play natively, and 32 kHz plays through the 48 kHz
    /// codec mode with the 8 MHz master clock. Everything above 48 kHz is
    /// converted to 48 kHz by the companion." Only those three exact rates
    /// play natively; any other rate — including an unsupported rate between
    /// 32 and 48 kHz such as 33, 37.8 or 40 kHz — is normalised to
    /// `highestPlayableHz` at sync (48 kHz preserves the source's full
    /// bandwidth).
    public static let highestPlayableHz: UInt32 = 48_000

    /// The lowest of §11.5's three native rates. This is not a lower bound of
    /// a range: use `isNativePlayableRate(_:)` rather than comparing against
    /// this number, because the firmware has no clock mode for rates between
    /// 32 and 48 kHz.
    public static let lowestNativePlayableHz: UInt32 = 32_000

    /// The exact rates the firmware plays without resampling (§11.5).
    public static let nativePlayableRates: Set<UInt32> = [
        lowestNativePlayableHz, 44_100, highestPlayableHz,
    ]

    /// Whether `hertz` is one of §11.5's three native rates. A range check
    /// over 32–48 kHz would wrongly treat 33, 37.8 and 40 kHz as playable
    /// when the firmware only has clock modes for exactly these three.
    public static func isNativePlayableRate(_ hertz: UInt32) -> Bool {
        nativePlayableRates.contains(hertz)
    }

    /// "16-bit ... A 24-bit file is converted to 16-bit at sync."
    public static let deepestPlayableBits: UInt16 = 16
}

/// What has to happen to a track before the device can play it, in the terms
/// §7.7 uses: it either copies, is reduced in quality while keeping its format,
/// or is converted to a format the device decodes.
public enum Transformation: Equatable, Sendable {
    /// Nothing: the file goes across as it is.
    case none

    /// The same container with fewer bits or a lower rate. §7.7: "ALAC to ALAC
    /// may be downsampled ... but it is never lossy."
    case reduce(rate: UInt32?, depth: UInt16?)

    /// A different container, because the device has no decoder for this one
    /// (§11.3). Which container is §7.7's rule — lossless stays lossless — and is
    /// the transcoder's to apply, not a value the plan carries.
    case convert

    public var isIdentity: Bool { self == .none }
}
