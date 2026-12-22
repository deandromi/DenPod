// DenPod companion — the two libraries, as the sync sees them.
//
// §7.3 is the rule this file exists for: the device and the app are one library,
// not two that synchronise. So the model is deliberately lopsided. The Mac side
// is the library, and it is the truth about what exists. The device side is a
// snapshot of what the device already holds, and it is only ever consulted to
// answer "does this need to go across", never to answer "does this track exist".
//
// `DeviceEntry.sourceHash` is the one field that is not in §9.9's list of what a
// record carries, and it is here for a reason worth stating: a track the device
// holds as a converted or downsampled file has a different hash from the file on
// the Mac. Without a record of which source produced it, every 24-bit file would
// be re-transferred at every sync — the bug §7.7's "a renamed file is not a new
// transfer" is the neighbour of. The companion writes it; the device reads the
// other fields and can ignore this one. Reported to the integrator as a
// requirement the index format has to meet.

import Foundation

/// One track in the Mac's library, as the planner needs it.
public struct Track: Hashable, Sendable {
    /// SHA-256 of the file's bytes: the identity of the track (§7.7).
    public let contentHash: ContentHash

    /// Path inside the music volume, `/`-separated, no leading slash.
    public let path: String

    /// The file's size on the Mac, which is what a plain copy costs.
    public let bytes: UInt64

    public let format: AudioFormat
    public let sampleRate: UInt32
    public let bitDepth: UInt16

    /// Which of §7.6's kinds this is. Music unless the caller says otherwise;
    /// podcasts and audiobooks are planned by the same arithmetic.
    public let kind: LibraryKind

    public init(contentHash: ContentHash, path: String, bytes: UInt64,
                format: AudioFormat, sampleRate: UInt32, bitDepth: UInt16,
                kind: LibraryKind = .music) {
        self.contentHash = contentHash
        self.path = path
        self.bytes = bytes
        self.format = format
        self.sampleRate = sampleRate
        self.bitDepth = bitDepth
        self.kind = kind
    }

    /// What the device needs done to this file before it will play, if anything.
    public var transformation: Transformation {
        guard format.deviceDecodable else {
            // A container with no decoder is re-encoded to the format §7.7 would
            // pick; the choice of target is the transcoder's, not this module's,
            // so the value here says only "a different container".
            return .convert
        }
        if format == .mp3,
           !DeviceLimits.isNativePlayableRate(sampleRate) {
            // An MP3 below the native rates (MPEG-2/2.5 at 8–24 kHz, the usual
            // podcast speech file) cannot play as it is (§11.5), and it cannot
            // be *reduced* either: a reduction keeps the source container
            // (§7.7), and the companion has no MP3 encoder — `afconvert` lists
            // MPG3 as a readable format only and refuses the encode. So this
            // is a conversion, not a reduction: lossy to AAC-LC at 48 kHz,
            // the transcoder's settled target for a lossy source. Native-rate
            // MP3 (32, 44.1, 48 kHz) still copies unchanged below.
            return .convert
        }
        // §11.5: only 32, 44.1 and 48 kHz play natively (32 kHz runs the
        // codec at 48 kHz with an 8 MHz MCLK). Every other rate — above
        // 48 kHz, below 32 kHz, or an unsupported rate inside that band such
        // as 33, 37.8 or 40 kHz — is normalised to 48 kHz, which preserves
        // the source's full bandwidth. Only those three exact rates copy as
        // they are.
        let rate: UInt32? = DeviceLimits.isNativePlayableRate(sampleRate)
            ? nil : DeviceLimits.highestPlayableHz
        let depth: UInt16? = bitDepth > DeviceLimits.deepestPlayableBits
            ? DeviceLimits.deepestPlayableBits : nil
        if rate == nil && depth == nil { return .none }
        return .reduce(rate: rate, depth: depth)
    }

    /// Does §7.7's blanket "convert everything to AAC 320" switch apply here?
    ///
    /// It is the audio the device can already play: the switch exists to spend
    /// the bytes differently, and a file that is already being converted has
    /// nothing left to change. Games and settings are not audio and go across as
    /// they are.
    public var blanketConversionApplies: Bool {
        kind != .games && kind != .settings && format.deviceDecodable
    }
}

/// One file the device already holds.
public struct DeviceEntry: Hashable, Sendable {
    /// The hash of the library file this device file came from (see the note at
    /// the top of this file). Equal to the device file's own hash when nothing
    /// was transformed.
    public let sourceHash: ContentHash

    /// Path inside the music volume of the file as it sits on the device.
    public let path: String

    /// The size it occupies on the device, after any transformation.
    public let bytes: UInt64

    /// Which kind the file on the device is, so a removal is counted in the
    /// corner under the right heading (§7.6).
    public let kind: LibraryKind

    /// The delivered codec and bitrate from the device index, when known.
    /// Unknown is not evidence that a requested transformation already happened.
    public let format: AudioFormat?
    public let bitrateKilobits: UInt16?

    public init(sourceHash: ContentHash, path: String, bytes: UInt64,
                kind: LibraryKind = .music, format: AudioFormat? = nil,
                bitrateKilobits: UInt16? = nil) {
        self.sourceHash = sourceHash
        self.path = path
        self.bytes = bytes
        self.kind = kind
        self.format = format
        self.bitrateKilobits = bitrateKilobits
    }
}

/// One `.lrc` the device already holds.
///
/// A lyric sidecar is not a track and must never be planned as one: the
/// planner's duplicate and removal arithmetic is over audio content, and a
/// `.lrc` in that list would be removed as an unlisted track or counted as a
/// song. So the snapshot carries them separately, with the same three facts a
/// removal needs — its path, the hash of its bytes (which is the supply's
/// identity when the normalised bytes match), and its kind for §7.6's count.
public struct LyricsDeviceEntry: Hashable, Sendable {
    /// SHA-256 of the `.lrc` bytes as they sit on the device.
    public let sourceHash: ContentHash

    /// Path inside the music volume, `/`-separated, no leading slash.
    public let path: String

    /// The size it occupies on the device.
    public let bytes: UInt64

    /// Which of §7.6's kinds its track belongs to, so a removal is counted
    /// under the right heading.
    public let kind: LibraryKind

    public init(sourceHash: ContentHash, path: String, bytes: UInt64,
                kind: LibraryKind = .music) {
        self.sourceHash = sourceHash
        self.path = path
        self.bytes = bytes
        self.kind = kind
    }
}

/// What the device holds right now, and how much room is left on its music
/// volume. §7.6's count and §7.7's "this is 14 GB too much" both come from here
/// plus the library.
public struct DeviceSnapshot: Sendable {
    public let entries: [DeviceEntry]

    /// The lyric sidecars on the device, kept apart from `entries` for the
    /// reason `LyricsDeviceEntry` states. Empty for a snapshot built before
    /// lyrics were read, which the planner reads as "none there" — the same
    /// answer a volume with no `.lrc` gives.
    public let lyricsEntries: [LyricsDeviceEntry]

    /// Free bytes on the music volume. The caller reads this from the mounted
    /// volume; this module never asks the disk anything.
    public let freeBytes: UInt64

    /// Whether the volume was read cleanly: enumerator creation and every
    /// directory read succeeded. False means `entries` may be an incomplete
    /// picture of the volume (a failed read looks exactly like an empty
    /// device), so an empty write must not be trusted over a non-empty
    /// index. Defaults to true for snapshots built by hand in tests.
    public let readWasClean: Bool

    public init(entries: [DeviceEntry], freeBytes: UInt64,
                lyricsEntries: [LyricsDeviceEntry] = [],
                readWasClean: Bool = true) {
        self.entries = entries
        self.lyricsEntries = lyricsEntries
        self.freeBytes = freeBytes
        self.readWasClean = readWasClean
    }
}
