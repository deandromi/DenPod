// DenPod companion — Roadmap #3: a two-axis mood compass for SonicDNA.
//
// The compass is deliberately acoustic and deterministic: valence and arousal
// are derived from fingerprint fields, never from titles, genres or history.
// Positive arousal is energetic/up, positive valence is upbeat/right; the
// sidecar at `.denpod/mood-compass.bin` stores the mapped coordinates in a
// compact CRC-protected table.

import Foundation

/// One point on the mood compass. Both axes are in -100...100.
public struct MoodCoordinate: Equatable, Hashable, Sendable {
    /// Negative = Melancholy (left), positive = Upbeat (right).
    public let valence: Int8
    /// Negative = Calm (down), positive = Energetic (up).
    public let arousal: Int8

    public init(valence: Int8, arousal: Int8) {
        self.valence = min(100, max(-100, valence))
        self.arousal = min(100, max(-100, arousal))
    }

    /// Plain-language name for the quadrant, or the single axis name when one
    /// coordinate is zero, and "Balanced" at the origin.
    public var quadrantLabel: String {
        if valence == 0 && arousal == 0 { return "Balanced" }
        let vertical: String? = arousal > 0 ? "Energetic"
            : (arousal < 0 ? "Calm" : nil)
        let horizontal: String? = valence > 0 ? "Upbeat"
            : (valence < 0 ? "Melancholy" : nil)
        switch (vertical, horizontal) {
        case (let vertical?, let horizontal?):
            return "\(vertical) & \(horizontal)"
        case (let vertical?, nil):
            return vertical
        case (nil, let horizontal?):
            return horizontal
        default:
            return "Balanced"
        }
    }

    /// Map a compass angle to a coordinate. 0° is Up (Energetic), 90° is Right
    /// (Upbeat), 180° is Down (Calm), 270° is Left (Melancholy). `radius` is
    /// clamped to 0...1, so the result stays inside the -100...100 box.
    public static func from(angleDegrees: Double, radius: Double = 1.0) -> MoodCoordinate {
        guard angleDegrees.isFinite, radius.isFinite else { return MoodCoordinate(valence: 0, arousal: 0) }
        let clampedRadius = min(1.0, max(0.0, radius))
        let radians = angleDegrees * .pi / 180.0
        let rawValence = sin(radians) * 100.0 * clampedRadius
        let rawArousal = cos(radians) * 100.0 * clampedRadius
        return MoodCoordinate(valence: Int8(clamping: rounded(rawValence)),
                              arousal: Int8(clamping: rounded(rawArousal)))
    }

    private static func rounded(_ value: Double) -> Int {
        guard value.isFinite else { return 0 }
        return Int(max(-100.0, min(100.0, value.rounded())))
    }
}

/// One track's mood coordinate in a collection or table.
public struct MoodEntry: Equatable, Sendable {
    public let hash: UInt64
    public let coordinate: MoodCoordinate

    public init(hash: UInt64, coordinate: MoodCoordinate) {
        self.hash = hash
        self.coordinate = coordinate
    }
}

public enum MoodCompass {
    /// Deterministic acoustic mapping from `SonicDNA` to the compass.
    ///
    /// Arousal is driven by energy, pulse and tempo. Valence compares the high
    /// spectral bands (4...7) with the low bands (0...2), nudged by pulse and
    /// tempo, and pulled down by wide dynamics: dark, slow, wide tracks lean
    /// melancholy; bright, groovy, higher-tempo tracks lean upbeat.
    public static func map(_ dna: SonicDNA) -> MoodCoordinate {
        let energy = Double(dna.energy) / 255.0
        let pulse = Double(dna.pulse) / 255.0
        let dynamics = Double(dna.dynamics) / 255.0
        let energyBipolar = energy * 2.0 - 1.0
        let pulseBipolar = pulse * 2.0 - 1.0
        let dynamicsBipolar = dynamics * 2.0 - 1.0
        let tempoBipolar: Double
        if dna.bpm > 0 {
            tempoBipolar = min(1.0, max(-1.0, (Double(dna.bpm) - 90.0) / 90.0))
        } else {
            tempoBipolar = 0.0
        }

        let arousalRaw = 0.50 * energyBipolar
            + 0.25 * pulseBipolar
            + 0.25 * tempoBipolar

        var bands = [UInt8](repeating: 0, count: 8)
        for index in 0..<min(8, dna.bands.count) {
            bands[index] = dna.bands[index]
        }
        let high = Double(bands[4]) + Double(bands[5])
            + Double(bands[6]) + Double(bands[7])
        let low = Double(bands[0]) + Double(bands[1]) + Double(bands[2])
        let total = high + low
        let brightness = total > 0 ? (high - low) / total : 0.0

        let valenceRaw = 0.40 * brightness
            + 0.25 * pulseBipolar
            + 0.20 * tempoBipolar
            - 0.15 * dynamicsBipolar

        return MoodCoordinate(valence: axisValue(valenceRaw),
                              arousal: axisValue(arousalRaw))
    }

    /// Nearest entries by Euclidean distance in `(valence, arousal)` space,
    /// ties broken by ascending hash.
    public static func nearest(to target: MoodCoordinate,
                               in entries: [MoodEntry],
                               limit: Int = 20) -> [MoodEntry] {
        guard limit > 0 else { return [] }
        var seen: Set<UInt64> = []
        let unique = entries.filter { seen.insert($0.hash).inserted }
        let scored = unique.map { entry -> (entry: MoodEntry, distanceSquared: Int) in
            let dv = Int(entry.coordinate.valence) - Int(target.valence)
            let da = Int(entry.coordinate.arousal) - Int(target.arousal)
            return (entry, dv * dv + da * da)
        }
        return scored.sorted { lhs, rhs in
            if lhs.distanceSquared == rhs.distanceSquared {
                return lhs.entry.hash < rhs.entry.hash
            }
            return lhs.distanceSquared < rhs.distanceSquared
        }.prefix(limit).map(\.entry)
    }

    private static func axisValue(_ raw: Double) -> Int8 {
        guard raw.isFinite else { return 0 }
        let clamped = min(1.0, max(-1.0, raw))
        return Int8(clamping: Int((clamped * 100.0).rounded()))
    }
}

/// The compact mood sidecar at `.denpod/mood-compass.bin`.
///
/// Layout, all little-endian:
///
///   0..3     magic "DNMC" (0x434D4E44)
///   4..7     version UInt32 = 1
///   8..11    count UInt32
///   12..     count × 12-byte entries:
///              hash UInt64, valence Int8, arousal Int8, reserved UInt16 = 0
///   last 4   CRC-32C of every preceding byte (RecordCRC32C.checksum)
public struct MoodCompassTable: Equatable, Sendable {
    public static let magic: UInt32 = 0x434D_4E44 // "DNMC" little-endian
    public static let version: UInt32 = 1
    public static let directoryName = ".denpod"
    public static let fileName = "mood-compass.bin"

    /// The most `load(from:)` will read before refusing the file: 8 MB is
    /// room for ~700,000 twelve-byte entries, far past any library a device
    /// holds, and a file over the cap is refused before its bytes are loaded
    /// into memory.
    public static let maximumFileBytes = 8 * 1024 * 1024

    private static let headerSize = 12
    private static let entrySize = 12
    private static let trailerSize = 4

    public let entries: [MoodEntry]

    public init(entries: [MoodEntry]) {
        self.entries = entries
    }

    public var encoded: Data {
        var bytes = [UInt8](repeating: 0, count: Self.headerSize)
        RecordBytes.put(Self.magic, into: &bytes, at: 0)
        RecordBytes.put(Self.version, into: &bytes, at: 4)
        RecordBytes.put(UInt32(entries.count), into: &bytes, at: 8)
        bytes.reserveCapacity(Self.headerSize + entries.count * Self.entrySize + Self.trailerSize)
        for entry in entries {
            let base = bytes.count
            bytes.append(contentsOf: [UInt8](repeating: 0, count: Self.entrySize))
            RecordBytes.put(entry.hash, into: &bytes, at: base)
            bytes[base + 8] = UInt8(bitPattern: entry.coordinate.valence)
            bytes[base + 9] = UInt8(bitPattern: entry.coordinate.arousal)
            // bytes[base + 10 ..< base + 12] stay zero (reserved).
        }
        let checksum = RecordCRC32C.checksum(bytes)
        let trailer = bytes.count
        bytes.append(contentsOf: [UInt8](repeating: 0, count: Self.trailerSize))
        RecordBytes.put(checksum, into: &bytes, at: trailer)
        return Data(bytes)
    }

    public static func decode(_ data: Data) -> Self? {
        guard data.count >= headerSize + trailerSize else { return nil }
        let bytes = Array(data)
        guard RecordBytes.u32(bytes, at: 0) == magic,
              RecordBytes.u32(bytes, at: 4) == version else { return nil }
        let count = Int(RecordBytes.u32(bytes, at: 8))
        let expected = headerSize + count * entrySize + trailerSize
        guard bytes.count == expected else { return nil }
        let checksumOffset = bytes.count - trailerSize
        guard RecordBytes.u32(bytes, at: checksumOffset)
                == RecordCRC32C.checksum(bytes[..<checksumOffset]) else { return nil }

        var entries: [MoodEntry] = []
        entries.reserveCapacity(count)
        for index in 0..<count {
            let base = headerSize + index * entrySize
            let hash = RecordBytes.u64(bytes, at: base)
            let valence = Int8(bitPattern: bytes[base + 8])
            let arousal = Int8(bitPattern: bytes[base + 9])
            let reserved = RecordBytes.u16(bytes, at: base + 10)
            guard (-100...100).contains(Int(valence)),
                  (-100...100).contains(Int(arousal)),
                  reserved == 0 else { return nil }
            entries.append(MoodEntry(hash: hash,
                                     coordinate: MoodCoordinate(valence: valence,
                                                                arousal: arousal)))
        }
        return Self(entries: entries)
    }

    /// `<container>/.denpod/mood-compass.bin`; a URL already naming the file or
    /// the `.denpod` directory is accepted as-is.
    public static func fileURL(in container: URL) -> URL {
        if container.lastPathComponent == fileName { return container }
        if container.lastPathComponent == directoryName {
            return container.appendingPathComponent(fileName)
        }
        return container
            .appendingPathComponent(directoryName, isDirectory: true)
            .appendingPathComponent(fileName)
    }

    /// The mount a `container` URL is anchored at for containment checks: the
    /// container itself when it names the volume root, otherwise the directory
    /// that holds the `.denpod` marker (or the file's own directory when the
    /// URL names a file outside `.denpod`). `fileURL(in:)` accepts all three
    /// spellings, so the anchor is derived the same way here.
    private static func mountAnchor(for container: URL) -> URL {
        if container.lastPathComponent == fileName {
            let parent = container.deletingLastPathComponent()
            return parent.lastPathComponent == directoryName
                ? parent.deletingLastPathComponent()
                : parent
        }
        if container.lastPathComponent == directoryName {
            return container.deletingLastPathComponent()
        }
        return container
    }

    /// Load the table, refusing any path that is not safely contained in the
    /// mount: a `.denpod` parent-directory symlink, a symlinked
    /// `mood-compass.bin`, a non-regular file, or a file over
    /// `maximumFileBytes` all load as nil rather than being followed (C2).
    public static func load(from container: URL) -> Self? {
        let mount = mountAnchor(for: container)
        let url = fileURL(in: container)
        guard let data = try? SafeMountPath.readVerifiedFile(
                url, relativeTo: mount, maximumBytes: maximumFileBytes)
        else { return nil }
        return decode(data)
    }

    /// Write the table through verified paths only: the `.denpod` directory is
    /// created with `SafeMountPath.createVerifiedDirectory` (which refuses a
    /// symlinked `.denpod` before AND after creation) and the target is
    /// verified with `SafeMountPath.verifiedFileURL`, so a parent-directory
    /// symlink escapes the mount nowhere (C2). Throws `SafeMountPathError` when
    /// the path is unsafe.
    public func write(to container: URL) throws {
        let mount = Self.mountAnchor(for: container)
        let url = Self.fileURL(in: container)
        _ = try SafeMountPath.createVerifiedDirectory(
            url.deletingLastPathComponent(), relativeTo: mount)
        let verifiedURL = try SafeMountPath.verifiedFileURL(url, relativeTo: mount)
        try encoded.write(to: verifiedURL, options: .atomic)
        guard Self.load(from: container) == self else {
            throw CocoaError(.fileWriteUnknown)
        }
    }
}
