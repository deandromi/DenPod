// DenPod companion — the writer for §9.9's index, byte for byte.
//
// The format is `shared/formats/index/den_index.h`'s, and this file is the
// companion half of the same contract: the device reads what this writes, so
// every offset, every width and every little-endian field below is mirrored
// from that header and from `den_index.c`'s `parse_header`/`parse_record`
// rather than re-invented here (§3.1.2: one contract, one owner).
//
// The on-disk header (512 bytes). The first 128 bytes are the v1 header;
// bytes 128…231 are Contract A's v1.1 additions and 232…511 stay zero:
//
//   0   u32 magic "DNIX"       32  u64 text offset
//   4   u16 version            40  u64 orders offset
//   6   u16 header bytes       48  u64 anchors offset
//   8   u32 page bytes         56  u64 seek index offset
//  12   u32 page shift         64  u64 seek data offset
//  16   u32 record bytes       72  u32 seek entries
//  20   u32 records            76  u32 flags
//  24   u64 records offset     80  u64 records bytes
//                              88  u64 text bytes
//                              96  u64 orders bytes
//                             104  u64 anchors bytes
//                             112  u64 seek index bytes
//                             120  u64 seek data bytes
// 128 u32 artist count        168  u64 artist_dir offset
// 132 u32 album count         176  u64 artist_dir bytes
// 136 7×u32 format counts     184  u64 album_dir offset
// 164 u32 zero                192  u64 album_dir bytes
//                             200  u64 artist_albums offset
//                             208  u64 artist_albums bytes
//                             216  u64 hash_index offset
//                             224  u64 hash_index bytes
//
// The regions start on §12.13's 4 KiB page boundaries — the same layout the
// storage lane's `index_fixture.c` writes, and the reason a 64-byte record is
// always inside one page. The 512-byte header is the first half of page zero.
//
// Four decisions this file makes, all of them §9.9's:
//
//   * **No seek tables.** `seek_entries` is 0 and both seek regions are empty.
//     §11.9's sparse tables are the audio lane's measurement to make; a writer
//     that invented entries would be claiming anchors nobody computed.
//   * **Every sort is precomputed.** Artist, album, title and path are each a
//     permutation of the records, written as `u32` little-endian positions. The
//     device never compares two names while drawing.
//   * **The A–Z anchors partition the sorted artist order.** Each anchor is
//     `first` (a position in the artist order) and `count` (how many records that
//     run holds). §9.9 says the A–Z `first` values are non-decreasing and the
//     reader refuses a table that goes backwards; the last bucket is everything
//     that is not a letter and carries no ladder letter (§6.2).
//   * **`Unknown//Unsorted` is an ordinary record** with the flag §9.9 gives it,
//     and it sorts after every anchored run. It is not a record of another shape.
//
// The text table is deduplicated and begins with a NUL at offset 0, so the
// empty string is a real offset and a missing field is never a special case.

import Foundation

// MARK: - what the caller hands the writer

/// One record of §9.9, in the terms the companion knows it.
///
/// `contentHash` is the file's SHA-256; the format stores its low eight bytes
/// little-endian (the device does not need the rest, and §9.9 fixes the width).
/// `bitrateKilobits` is in kbit/s as a person says it — 320 — and the record's
/// one byte stores it in 8 kbit/s units, which is `parse_record`'s `bitrate`.
public struct DenPodIndexTrack: Hashable, Sendable {
    public let contentHash: ContentHash
    public let path: String
    public let artist: String
    public let album: String
    public let title: String
    public let lengthBytes: UInt64
    public let durationMilliseconds: UInt64
    public let track: UInt16
    public let disc: UInt16
    public let year: UInt16
    public let format: AudioFormat
    public let bitrateKilobits: UInt16
    public let seekAnchors: [UInt64]?

    public init(contentHash: ContentHash,
                path: String,
                artist: String = "",
                album: String = "",
                title: String = "",
                lengthBytes: UInt64,
                durationMilliseconds: UInt64 = 0,
                track: UInt16 = 0,
                disc: UInt16 = 0,
                year: UInt16 = 0,
                format: AudioFormat = .unknown,
                bitrateKilobits: UInt16 = 0,
                seekAnchors: [UInt64]? = nil) {
        self.contentHash = contentHash
        // A NUL in a path is never a name; strip it here so no 0x00 can
        // survive into the index's text pool as a field terminator.
        self.path = path.replacingOccurrences(of: "\u{0}", with: "")
        self.artist = Self.trimmed(artist)
        self.album = Self.trimmed(album)
        self.title = Self.trimmed(title)
        // The record's length and duration fields are u32; a longer value is a
        // value the format cannot carry, so it is clamped here rather than
        // silently wrapped by the byte writer.
        self.lengthBytes = min(lengthBytes, UInt64(UInt32.max))
        self.durationMilliseconds = min(durationMilliseconds, UInt64(UInt32.max))
        self.track = track
        self.disc = disc
        self.year = year
        self.format = format
        self.bitrateKilobits = min(bitrateKilobits, 255 * 8)
        if let anchors = seekAnchors,
           anchors.count == DenPodIndexWriter.seekAnchorCount {
            self.seekAnchors = anchors
        } else {
            self.seekAnchors = nil
        }
    }

    private static func trimmed(_ text: String) -> String {
        // Strip any remaining NULs at this boundary: the text pool is
        // NUL-terminated, so a 0x00 inside a field would truncate it on
        // the device. ID3's multi-value separator is joined with ", " by
        // `id3Text` before a value reaches here; anything still carrying a
        // NUL (a hand-built record, an MP4 tag) loses it.
        text.replacingOccurrences(of: "\u{0}", with: "")
            .trimmingCharacters(in: .whitespacesAndNewlines)
    }

    /// §7.5's `Unknown//Unsorted`: no text at all. Whitespace-only fields were
    /// normalised to empty in the initialiser, so this is the same decision
    /// `TrackMetadata.isEmpty` makes for the file's own tags.
    public var isUnsorted: Bool {
        artist.isEmpty && album.isEmpty && title.isEmpty
    }

    /// The record's flags byte, built from the facts the writer knows.
    public var flags: UInt8 {
        var value: UInt8 = 0
        if !format.deviceDecodable {
            value |= DenPodIndexWriter.flagUnplayable
        }
        if isUnsorted {
            value |= DenPodIndexWriter.flagUnsorted
        }
        if seekAnchors?.count == DenPodIndexWriter.seekAnchorCount {
            value |= DenPodIndexWriter.flagSeekTable
        }
        return value
    }

    /// The low eight bytes of the digest, little-endian — the record's
    /// `content_hash`. The byte order is the digest's own: digest byte 0 is the
    /// least significant byte of the stored value.
    public var contentHashLow: UInt64 {
        let hex = contentHash.hex
        precondition(hex.utf8.count == 64, "ContentHash is always 32 bytes")
        // Parse only the eight digest bytes the record carries, straight from
        // the hex pairs, without allocating the full 32-byte digest.
        var value: UInt64 = 0
        var index = hex.startIndex
        for byteIndex in 0..<8 {
            let next = hex.index(index, offsetBy: 2)
            let byte = UInt8(hex[index..<next], radix: 16) ?? 0
            value |= UInt64(byte) << (8 * UInt64(byteIndex))
            index = next
        }
        return value
    }
}

// MARK: - the writer

public enum DenPodIndexWriter {

    // The format, spelled once. These are `den_index.h`'s constants, not
    // preferences; a test reads the first 128 bytes and holds them to this.
    public static let magic: UInt32 = 0x58494E44        // "DNIX"
    public static let version: UInt16 = 1
    public static let headerBytes = 512
    public static let pageBytes = 4096
    public static let pageShift = 12
    public static let recordBytes = 64
    public static let anchorCount = 27
    public static let orderCount = 4
    public static let anchorBytes = 8
    public static let seekEntryBytes = 12
    public static let seekAnchorCount = 12
    public static let seekTableBytes = seekAnchorCount * 8

    public static let flagUnplayable: UInt8 = 0x01
    public static let flagUnsorted: UInt8 = 0x02
    public static let flagSeekTable: UInt8 = 0x04

    // Index v1.1 (Contract A). The v1 regions keep their exact offsets and
    // layouts, so a legacy reader still opens the file; the v1.1 directory
    // regions are appended after `seekData`, each on its own page boundary,
    // and only readers that test `headerFlagDirs` look at them.
    /// `DEN_INDEX_HEADER_FLAG_DIRS` — the header carries the v1.1 counts at
    /// offset 128 and the `artist_dir`/`album_dir`/`artist_albums`/
    /// `hash_index` regions follow `seekData`.
    public static let headerFlagDirs: UInt32 = 0x0000_0001
    /// `DEN_INDEX_HEADER_FLAG_SEEK_TABLES` — header bit 0x04: at least one
    /// track carries a sparse seek table (§11.9), emitted when
    /// `seek_entries > 0`. This is a **header** flag, distinct from the
    /// record flag `flagSeekTable` above even though it carries the same bit
    /// value: the record byte marks one track, the header bit marks the
    /// file. The storage lane's `den_index.h` names the bit so both ends
    /// spell it the same way; files already emitted carry 0x04 here.
    public static let headerFlagSeekTables: UInt32 = 0x0000_0004
    public static let artistDirEntryBytes = 16
    public static let albumDirEntryBytes = 24
    public static let artistAlbumsEntryBytes = 8
    public static let hashIndexEntryBytes = 16
    /// `formatCounts` holds one count per `DEN_INDEX_FORMAT_*` value, 0…6.
    public static let formatKindCount = 7

    /// The name §9.9's index has at the root of the music volume. Device
    /// discovery already reads this name as evidence of a DenPod.
    public static let fileName = "denpod-index"

    public struct Summary: Equatable, Sendable {
        public let records: Int
        public let bytes: Int
        public let textBytes: Int

        public init(records: Int, bytes: Int, textBytes: Int) {
            self.records = records
            self.bytes = bytes
            self.textBytes = textBytes
        }
    }

    /// The v1.1 header fields at offsets 128…231, decoded. Present on every
    /// file this writer emits; on a legacy v1 file the counts are zero and
    /// `flags & headerFlagDirs == 0` says the regions are not there.
    public struct V11Header: Equatable, Sendable {
        public let flags: UInt32
        public let artistCount: UInt32
        public let albumCount: UInt32
        /// One count per `DEN_INDEX_FORMAT_*` value (`formatByte`), 0…6.
        public let formatCounts: [UInt32]
        public let artistDirOffset: UInt64
        public let artistDirBytes: UInt64
        public let albumDirOffset: UInt64
        public let albumDirBytes: UInt64
        public let artistAlbumsOffset: UInt64
        public let artistAlbumsBytes: UInt64
        public let hashIndexOffset: UInt64
        public let hashIndexBytes: UInt64

        public init(flags: UInt32,
                    artistCount: UInt32,
                    albumCount: UInt32,
                    formatCounts: [UInt32],
                    artistDirOffset: UInt64,
                    artistDirBytes: UInt64,
                    albumDirOffset: UInt64,
                    albumDirBytes: UInt64,
                    artistAlbumsOffset: UInt64,
                    artistAlbumsBytes: UInt64,
                    hashIndexOffset: UInt64,
                    hashIndexBytes: UInt64) {
            self.flags = flags
            self.artistCount = artistCount
            self.albumCount = albumCount
            self.formatCounts = formatCounts
            self.artistDirOffset = artistDirOffset
            self.artistDirBytes = artistDirBytes
            self.albumDirOffset = albumDirOffset
            self.albumDirBytes = albumDirBytes
            self.artistAlbumsOffset = artistAlbumsOffset
            self.artistAlbumsBytes = artistAlbumsBytes
            self.hashIndexOffset = hashIndexOffset
            self.hashIndexBytes = hashIndexBytes
        }
    }

    public enum IndexError: Error, Equatable, LocalizedError {
        case tooManyRecords
        case textTableTooLarge
        case indexTooLarge
        case notAnIndex(String)
        case inconsistentHeader(String)
        case verificationFailed(String)
        case writeFailed(String)

        public var errorDescription: String? {
            switch self {
            case .tooManyRecords:
                return "an index cannot hold more than 2^32-1 records"
            case .indexTooLarge:
                return "the index regions exceed the format's u32 offsets"
            case .textTableTooLarge:
                return "the index text table is larger than the format's u32 offsets"
            case .notAnIndex(let detail):
                return "not a DenPod index: \(detail)"
            case .inconsistentHeader(let detail):
                return "the index header is inconsistent: \(detail)"
            case .verificationFailed(let detail):
                return "the index did not read back as written: \(detail)"
            case .writeFailed(let detail):
                return "the index could not be written: \(detail)"
            }
        }
    }

    // MARK: - writing

    /// Write the index beside the volume's music, atomically.
    ///
    /// The bytes go to a temporary file in the same directory — same volume, so
    /// the replace is a rename rather than a copy — and only after the whole file
    /// exists is it moved into place. Before the move, the temporary file is
    /// read back and its size and magic are checked (`verifyWrittenIndex`):
    /// a write that cannot be read is not an index, and refusing it here —
    /// with the temporary removed — keeps the previous index intact rather
    /// than replacing it with a silent half-file.
    @discardableResult
    public static func write(_ tracks: [DenPodIndexTrack],
                             to url: URL) throws -> Summary {
        // The index lives at the mount's root, so the file's own directory is
        // the mount anchor: verification refuses a symlinked `denpod-index`
        // and any resolved escape before a byte is written (C2/CC7 class).
        try write(tracks, to: url, relativeTo: url.deletingLastPathComponent())
    }

    /// `write(_:to:)` with an explicit mount anchor, for callers that hold the
    /// volume root (e.g. `DeviceBootstrap`). The target is verified with
    /// `SafeMountPath.verifiedFileURL` — parent-chain containment plus a
    /// refusal of a symlinked final component — and the verified standardized
    /// URL is what every subsequent operation uses. Throws
    /// `SafeMountPathError` when the path is unsafe.
    @discardableResult
    public static func write(_ tracks: [DenPodIndexTrack],
                             to url: URL,
                             relativeTo mount: URL) throws -> Summary {
        let verifiedURL = try SafeMountPath.verifiedFileURL(url, relativeTo: mount)
        let data = try encode(tracks)
        let directory = verifiedURL.deletingLastPathComponent()
        let temporary = directory.appendingPathComponent(
            ".\(fileName)-\(UUID().uuidString).tmp")

        do {
            try data.write(to: temporary, options: .withoutOverwriting)
            // `fsync` the temporary before the rename into place: the device
            // boots from this file, so its bytes must be on the disk before
            // the name `denpod-index` points at them.
            let handle = try FileHandle(forWritingTo: temporary)
            do {
                try handle.synchronize()
                try handle.close()
            } catch {
                try? handle.close()
                throw error
            }
        } catch {
            try? FileManager.default.removeItem(at: temporary)
            throw IndexError.writeFailed(error.localizedDescription)
        }

        // Verify the temporary file BEFORE it replaces the index in place:
        // a write that cannot be read back must never destroy the previous
        // `/denpod-index`. On failure the temporary is removed and the old
        // index stays exactly where it was.
        do {
            try verifyWrittenIndex(at: temporary, expectedBytes: data.count)
        } catch {
            try? FileManager.default.removeItem(at: temporary)
            throw error
        }

        do {
            if FileManager.default.fileExists(atPath: verifiedURL.path) {
                _ = try FileManager.default.replaceItemAt(verifiedURL,
                                                          withItemAt: temporary)
            } else {
                try FileManager.default.moveItem(at: temporary, to: verifiedURL)
            }
        } catch {
            try? FileManager.default.removeItem(at: temporary)
            throw IndexError.writeFailed(error.localizedDescription)
        }

        return Summary(records: tracks.count,
                       bytes: data.count,
                       textBytes: textByteCount(of: data))
    }

    /// Readback verification for a just-written index file: its size must
    /// be the expected byte count and its header magic must read back.
    /// `write(_:to:)` runs this on the temporary file after `synchronize()`
    /// and before the rename into place, so a bad write is refused without
    /// touching the previous index.
    static func verifyWrittenIndex(at url: URL, expectedBytes: Int) throws {
        let attributes: [FileAttributeKey: Any]
        do {
            attributes = try FileManager.default.attributesOfItem(atPath: url.path)
        } catch {
            throw IndexError.verificationFailed(error.localizedDescription)
        }
        let size = (attributes[.size] as? NSNumber)?.intValue ?? -1
        guard size == expectedBytes else {
            throw IndexError.verificationFailed(
                "expected \(expectedBytes) bytes, found \(size)")
        }

        do {
            let handle = try FileHandle(forReadingFrom: url)
            defer { try? handle.close() }
            let header = try handle.read(upToCount: headerBytes) ?? Data()
            guard header.count == headerBytes,
                  read32(header, at: 0) == magic else {
                throw IndexError.verificationFailed("the header magic did not read back")
            }
            // Contract A: when the dirs flag is set, the v1.1 counts and
            // regions must read back as written too — sizes matching their
            // counts, every region page-aligned, in file bounds, and laid
            // out sequentially after `seekData`. A legacy file (flag clear)
            // skips this and is verified on its v1 header alone.
            let v11 = try v11HeaderFields(in: header)
            try validateV11Header(v11,
                                  reserved164: read32(header, at: 164),
                                  records: read32(header, at: 20),
                                  seekDataOffset: read64(header, at: 64),
                                  seekDataBytes: read64(header, at: 120),
                                  fileBytes: expectedBytes)
            guard (232..<headerBytes).allSatisfy({ header[$0] == 0 }) else {
                throw IndexError.verificationFailed(
                    "the v1.1 header padding did not read back as zero")
            }
        } catch let error as IndexError {
            throw error
        } catch {
            throw IndexError.verificationFailed(error.localizedDescription)
        }
    }

    /// The v1.1 header fields decoded from a whole index file, validated
    /// against the file's own size (see `validateV11Header`). A legacy file
    /// with the dirs flag clear decodes to zero counts and offsets.
    public static func decodedV11Header(from rawData: Data) throws -> V11Header {
        let data = rawData.startIndex == 0 ? rawData : Data(rawData)
        guard data.count >= headerBytes else {
            throw IndexError.notAnIndex("shorter than the 512-byte header")
        }
        let header = try v11HeaderFields(in: data)
        try validateV11Header(header,
                              reserved164: read32(data, at: 164),
                              records: read32(data, at: 20),
                              seekDataOffset: read64(data, at: 64),
                              seekDataBytes: read64(data, at: 120),
                              fileBytes: data.count)
        return header
    }

    /// The v1.1 fields at their literal header offsets, with no bounds
    /// validation beyond the bytes being there: the readback checks pair
    /// this with `validateV11Header`, which needs the file's size rather
    /// than the header slice's.
    static func v11HeaderFields(in data: Data) throws -> V11Header {
        guard data.count >= 232 else {
            throw IndexError.notAnIndex("shorter than the v1.1 header fields")
        }
        guard read32(data, at: 0) == magic else {
            throw IndexError.notAnIndex("the magic is not DNIX")
        }
        guard read16(data, at: 4) == version else {
            throw IndexError.notAnIndex("unsupported version \(read16(data, at: 4))")
        }
        return V11Header(
            flags: read32(data, at: 76),
            artistCount: read32(data, at: 128),
            albumCount: read32(data, at: 132),
            formatCounts: (0..<formatKindCount).map { read32(data, at: 136 + $0 * 4) },
            artistDirOffset: read64(data, at: 168),
            artistDirBytes: read64(data, at: 176),
            albumDirOffset: read64(data, at: 184),
            albumDirBytes: read64(data, at: 192),
            artistAlbumsOffset: read64(data, at: 200),
            artistAlbumsBytes: read64(data, at: 208),
            hashIndexOffset: read64(data, at: 216),
            hashIndexBytes: read64(data, at: 224))
    }

    /// Contract A's readback validation, applied only when the header's
    /// dirs flag is set: region sizes must match their counts, the format
    /// tally must sum to the record count, the reserved word at 164 must be
    /// zero, and the four regions must sit page-aligned, sequentially after
    /// `seekData`, inside the file. Every check is overflow-safe `UInt64`
    /// arithmetic, so a corrupt header is refused, never trapped on.
    static func validateV11Header(_ header: V11Header,
                                          reserved164: UInt32,
                                          records: UInt32,
                                          seekDataOffset: UInt64,
                                          seekDataBytes: UInt64,
                                          fileBytes: Int) throws {
        guard header.flags & headerFlagDirs != 0 else { return }
        guard reserved164 == 0 else {
            throw IndexError.inconsistentHeader(
                "v1.1 header reserved field at 164 is not zero")
        }
        guard header.artistDirBytes
                == UInt64(header.artistCount) * UInt64(artistDirEntryBytes),
              header.albumDirBytes
                == UInt64(header.albumCount) * UInt64(albumDirEntryBytes),
              header.artistAlbumsBytes
                == UInt64(header.albumCount) * UInt64(artistAlbumsEntryBytes),
              header.hashIndexBytes
                == UInt64(records) * UInt64(hashIndexEntryBytes) else {
            throw IndexError.inconsistentHeader(
                "a v1.1 region size does not match its count")
        }
        let formatTotal = header.formatCounts.reduce(UInt64(0)) {
            $0 + UInt64($1)
        }
        guard header.formatCounts.count == formatKindCount,
              formatTotal == UInt64(records) else {
            throw IndexError.inconsistentHeader(
                "the v1.1 format counts do not sum to the record count")
        }
        guard fileBytes >= 0 else {
            throw IndexError.inconsistentHeader("the file size is negative")
        }
        let regions: [(offset: UInt64, bytes: UInt64)] = [
            (header.artistDirOffset, header.artistDirBytes),
            (header.albumDirOffset, header.albumDirBytes),
            (header.artistAlbumsOffset, header.artistAlbumsBytes),
            (header.hashIndexOffset, header.hashIndexBytes),
        ]
        for region in regions {
            guard region.offset % UInt64(pageBytes) == 0 else {
                throw IndexError.inconsistentHeader(
                    "a v1.1 region is not page-aligned")
            }
            guard region.offset <= UInt64(fileBytes),
                  region.bytes <= UInt64(fileBytes) - region.offset else {
                throw IndexError.inconsistentHeader(
                    "a v1.1 region is outside the file")
            }
        }
        let (seekEnd, seekOverflow) =
            seekDataOffset.addingReportingOverflow(seekDataBytes)
        guard !seekOverflow else {
            throw IndexError.inconsistentHeader("the seek region wraps the file")
        }
        func pageAligned(_ value: UInt64) throws -> UInt64 {
            let (sum, overflow) =
                value.addingReportingOverflow(UInt64(pageBytes - 1))
            guard !overflow else {
                throw IndexError.inconsistentHeader("a v1.1 region offset wraps the file")
            }
            return sum & ~(UInt64(pageBytes) - 1)
        }
        var expected = try pageAligned(seekEnd)
        for region in regions {
            guard region.offset == expected else {
                throw IndexError.inconsistentHeader(
                    "a v1.1 region is not laid out sequentially after seekData")
            }
            expected = try pageAligned(region.offset + region.bytes)
        }
    }

    private static func textByteCount(of data: Data) -> Int {
        guard data.count >= 96 else { return 0 }
        return Int(read64(data, at: 88))
    }

}
