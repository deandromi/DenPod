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
        let digest = DenPodIndexWriter.hexBytes(contentHash.hex)
        precondition(digest.count == 32, "ContentHash is always 32 bytes")
        var value: UInt64 = 0
        for index in 0..<8 {
            value |= UInt64(digest[index]) << (8 * UInt64(index))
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

    // MARK: - encoding

    /// The whole file, as bytes. Nothing is written here; `write(_:to:)` is the
    /// one place a file appears.
    public static func encode(_ tracks: [DenPodIndexTrack]) throws -> Data {
        guard tracks.count <= Int(UInt32.max) else { throw IndexError.tooManyRecords }
        let records = tracks.count

        // Grouping ids. Artist identity is the display name with a leading
        // article ignored and case folded, which is §4.9's sort rule and also
        // what makes "The Beatles" and "Beatles" one artist. Album identity is
        // (artist, album name, year): §4.9's multi-disc album is one album, and
        // two artists' same-titled albums stay apart.
        var artistIDs: [String: UInt32] = [:]
        var albumIDs: [AlbumIdentity: UInt32] = [:]
        var nextArtistID: UInt32 = 0
        var nextAlbumID: UInt32 = 0

        var working: [Working] = []
        working.reserveCapacity(records)

        for track in tracks {
            let artistSort = artistSortKey(track.artist)
            let artistGroupKey = track.isUnsorted ? "\u{0}unsorted:\(artistSort)" : artistSort
            let artistID: UInt32
            if let found = artistIDs[artistGroupKey] {
                artistID = found
            } else {
                guard nextArtistID != UInt32.max else { throw IndexError.tooManyRecords }
                artistID = nextArtistID
                nextArtistID += 1
                artistIDs[artistGroupKey] = artistID
            }

            let albumKey = albumSortKey(track.album)
            let nfdPath = track.path.decomposedStringWithCanonicalMapping
            let identity = AlbumIdentity(artistID: artistID,
                                         album: albumKey,
                                         year: track.year)
            let albumID: UInt32
            if let found = albumIDs[identity] {
                albumID = found
            } else {
                guard nextAlbumID != UInt32.max else { throw IndexError.tooManyRecords }
                albumID = nextAlbumID
                nextAlbumID += 1
                albumIDs[identity] = albumID
            }

            working.append(Working(
                track: track,
                artistID: artistID,
                albumID: albumID,
                artistSort: Array(artistSort.utf8),
                artistText: Array(track.artist.utf8),
                albumSort: Array(albumKey.utf8),
                albumText: Array(track.album.utf8),
                titleSort: Array(titleSortKey(track.title).utf8),
                titleText: Array(track.title.utf8),
                path: nfdPath,
                pathSort: Array(canonicalSortKey(nfdPath).utf8),
                pathText: Array(nfdPath.utf8),
                bucket: bucket(for: track, artistSort: artistSort)))
        }

        // The four orders, as record numbers.
        let artistOrder = artistOrder(working)
        let albumOrder = albumOrder(working)
        let titleOrder = titleOrder(working)
        let pathOrder = pathOrder(working)
        let anchors = anchors(working)

        // The v1.1 directories, grouped exactly as the device groups them
        // (`den_model_library.c`): artists are the contiguous runs of one
        // `artist_id` in the artist order, albums the contiguous runs of one
        // `album_id` in the album order. The counts are the run counts, never
        // a distinct-name count taken before sorting.
        var artistDir: [(first: Int, tracks: Int, artistID: UInt32,
                         firstRecord: Int)] = []
        var position = 0
        while position < artistOrder.count {
            let artistID = working[artistOrder[position]].artistID
            var end = position + 1
            while end < artistOrder.count,
                  working[artistOrder[end]].artistID == artistID {
                end += 1
            }
            artistDir.append((first: position, tracks: end - position,
                              artistID: artistID,
                              firstRecord: artistOrder[position]))
            position = end
        }

        var albumDir: [(first: Int, tracks: Int, albumID: UInt32,
                        artistID: UInt32, firstRecord: Int)] = []
        position = 0
        while position < albumOrder.count {
            let albumID = working[albumOrder[position]].albumID
            var end = position + 1
            while end < albumOrder.count,
                  working[albumOrder[end]].albumID == albumID {
                end += 1
            }
            let firstRecord = albumOrder[position]
            albumDir.append((first: position, tracks: end - position,
                             albumID: albumID,
                             artistID: working[firstRecord].artistID,
                             firstRecord: firstRecord))
            position = end
        }
        let artistCount = artistDir.count
        let albumCount = albumDir.count

        // One tally per format byte (`DEN_INDEX_FORMAT_*`, 0…6): the same
        // tally `den_model_library_counts` makes in file order.
        var formatCounts = [UInt32](repeating: 0, count: formatKindCount)
        for entry in working {
            formatCounts[Int(formatByte(entry.track.format))] += 1
        }

        // `artist_albums`: every album under its artist, sorted by
        // (artistID, albumIndex), where albumIndex is the album's position
        // in `album_dir` — so an artist's albums are one contiguous segment.
        let artistAlbums: [(artistID: UInt32, albumIndex: Int)] = albumDir
            .enumerated()
            .map { (artistID: $0.element.artistID, albumIndex: $0.offset) }
            .sorted {
                if $0.artistID != $1.artistID {
                    return $0.artistID < $1.artistID
                }
                return $0.albumIndex < $1.albumIndex
            }

        // `hash_index`: every record by content hash, ties by record number,
        // so a hash lookup is a binary search over a sorted table.
        let hashIndex: [(contentHash: UInt64, record: Int)] = working
            .enumerated()
            .map { (contentHash: $0.element.track.contentHashLow,
                    record: $0.offset) }
            .sorted {
                if $0.contentHash != $1.contentHash {
                    return $0.contentHash < $1.contentHash
                }
                return $0.record < $1.record
            }

        // The text table: offset 0 is the empty string, so "" is always a real
        // offset and never a special case.
        var text: [UInt8] = [0]
        var textOffsets: [String: UInt32] = ["": 0]

        func textOffset(_ value: String) throws -> UInt32 {
            if let found = textOffsets[value] { return found }
            guard text.count <= Int(UInt32.max) else {
                throw IndexError.textTableTooLarge
            }
            let offset = UInt32(text.count)
            text.append(contentsOf: value.utf8)
            text.append(0)
            textOffsets[value] = offset
            return offset
        }

        // The record bytes, 64 each, written field by field at `parse_record`'s
        // offsets. Every byte the format does not define stays zero.
        var recordBytesArea = [UInt8](repeating: 0,
                                      count: records * recordBytes)
        for (number, entry) in working.enumerated() {
            let at = number * recordBytes
            let track = entry.track

            put64(&recordBytesArea, at + 0, track.contentHashLow)
            // The path text is the NFD spelling (`Working.path`), matching
            // the bytes HFS+ holds on the volume; display text stays as-is.
            put32(&recordBytesArea, at + 8, try textOffset(entry.path))
            put32(&recordBytesArea, at + 12, try textOffset(track.artist))
            put32(&recordBytesArea, at + 16, try textOffset(track.album))
            put32(&recordBytesArea, at + 20, try textOffset(track.title))
            put32(&recordBytesArea, at + 24, UInt32(track.lengthBytes))
            put32(&recordBytesArea, at + 28,
                  UInt32(track.durationMilliseconds))
            put16(&recordBytesArea, at + 32, track.track)
            put16(&recordBytesArea, at + 34, track.disc)
            put16(&recordBytesArea, at + 36, track.year)
            recordBytesArea[at + 38] = formatByte(track.format)
            // The format's one byte is in 8 kbit/s units: 320 kbit/s is 40.
            recordBytesArea[at + 39] = UInt8(track.bitrateKilobits / 8)
            recordBytesArea[at + 40] = track.flags
            recordBytesArea[at + 41] = 0      // reserved
            recordBytesArea[at + 42] = 0      // reserved
            recordBytesArea[at + 43] = 0      // reserved
            put32(&recordBytesArea, at + 44, entry.albumID)
            put32(&recordBytesArea, at + 48, entry.artistID)
        }

        var orderBytes = [UInt8](repeating: 0,
                                 count: records * Int(orderCount) * 4)
        for (order, sequence) in [artistOrder, albumOrder, titleOrder, pathOrder]
            .enumerated() {
            let base = order * records * 4
            for (position, number) in sequence.enumerated() {
                put32(&orderBytes, base + position * 4, UInt32(number))
            }
        }

        var anchorBytesArea = [UInt8](repeating: 0, count: anchorCount * anchorBytes)
        for letter in 0..<anchorCount {
            put32(&anchorBytesArea, letter * anchorBytes, anchors[letter].first)
            put32(&anchorBytesArea, letter * anchorBytes + 4,
                  anchors[letter].count)
        }

        // Optional seek tables for VBR MP3 tracks (`DEN_INDEX_FLAG_SEEK_TABLE`).
        // Entries are emitted in ascending record order so `den_index.c` can
        // binary-search `seek_index`. `seek_data_bytes` must equal
        // `seek_entries * 96` (`seekAnchorCount * 8`).
        var seekTables: [(record: UInt32, anchors: [UInt64])] = []
        for (number, entry) in working.enumerated() {
            if let trackAnchors = entry.track.seekAnchors,
               trackAnchors.count == seekAnchorCount {
                seekTables.append((record: UInt32(number), anchors: trackAnchors))
            }
        }
        let seekEntries = seekTables.count
        let seekIndexBytes = seekEntries * seekEntryBytes
        let seekDataBytes = seekEntries * seekTableBytes

        var seekIndexArea = [UInt8](repeating: 0, count: seekIndexBytes)
        var seekDataArea = [UInt8](repeating: 0, count: seekDataBytes)
        for (slot, table) in seekTables.enumerated() {
            let entryAt = slot * seekEntryBytes
            let (dataOffset, offsetOverflow) =
                slot.multipliedReportingOverflow(by: seekTableBytes)
            // The seek index stores the table offset as a u32; a table past
            // that is refused here instead of trapping on the conversion.
            guard !offsetOverflow, dataOffset <= Int(UInt32.max) else {
                throw IndexError.indexTooLarge
            }
            put32(&seekIndexArea, entryAt + 0, table.record)
            put32(&seekIndexArea, entryAt + 4, UInt32(dataOffset))
            put16(&seekIndexArea, entryAt + 8, UInt16(seekAnchorCount))
            put16(&seekIndexArea, entryAt + 10, 0)
            for (anchorIdx, byteOffset) in table.anchors.enumerated() {
                put64(&seekDataArea, dataOffset + anchorIdx * 8, byteOffset)
            }
        }

        // The v1.1 region bytes, each field at its contract offset from the
        // region's first entry. Every entry is little-endian, like the rest
        // of the file.
        var artistDirArea = [UInt8](repeating: 0,
                                    count: artistCount * artistDirEntryBytes)
        for (index, entry) in artistDir.enumerated() {
            let at = index * artistDirEntryBytes
            put32(&artistDirArea, at + 0, UInt32(entry.first))
            put32(&artistDirArea, at + 4, UInt32(entry.tracks))
            put32(&artistDirArea, at + 8, entry.artistID)
            put32(&artistDirArea, at + 12, UInt32(entry.firstRecord))
        }

        var albumDirArea = [UInt8](repeating: 0,
                                   count: albumCount * albumDirEntryBytes)
        for (index, entry) in albumDir.enumerated() {
            let at = index * albumDirEntryBytes
            put32(&albumDirArea, at + 0, UInt32(entry.first))
            put32(&albumDirArea, at + 4, UInt32(entry.tracks))
            put32(&albumDirArea, at + 8, entry.albumID)
            put32(&albumDirArea, at + 12, entry.artistID)
            put32(&albumDirArea, at + 16, UInt32(entry.firstRecord))
            put32(&albumDirArea, at + 20, 0)
        }

        var artistAlbumsArea = [UInt8](
            repeating: 0, count: albumCount * artistAlbumsEntryBytes)
        for (index, entry) in artistAlbums.enumerated() {
            let at = index * artistAlbumsEntryBytes
            put32(&artistAlbumsArea, at + 0, entry.artistID)
            put32(&artistAlbumsArea, at + 4, UInt32(entry.albumIndex))
        }

        var hashIndexArea = [UInt8](repeating: 0,
                                    count: records * hashIndexEntryBytes)
        for (index, entry) in hashIndex.enumerated() {
            let at = index * hashIndexEntryBytes
            put64(&hashIndexArea, at + 0, entry.contentHash)
            put32(&hashIndexArea, at + 8, UInt32(entry.record))
            put32(&hashIndexArea, at + 12, 0)
        }

        // Page alignment with the arithmetic checked: an offset that would
        // wrap `Int` (or pass the format's u32 region offsets) is a refused
        // index, never a runtime trap.
        func pageAlignChecked(_ value: Int) throws -> Int {
            let (sum, overflow) = value.addingReportingOverflow(pageBytes - 1)
            guard !overflow else { throw IndexError.indexTooLarge }
            return sum & ~(pageBytes - 1)
        }
        func checkedAdd(_ lhs: Int, _ rhs: Int) throws -> Int {
            let (sum, overflow) = lhs.addingReportingOverflow(rhs)
            guard !overflow else { throw IndexError.indexTooLarge }
            return sum
        }

        // The regions, each on its own page boundary. `index_fixture.c` writes
        // the same shape: page zero holds the 512-byte header, and every later
        // region starts at a 4 KiB multiple so a record never straddles a page.
        // The v1.1 regions follow `seekData` in the order artist_dir,
        // album_dir, artist_albums, hash_index; no v1 offset moves.
        let recordsOffset = pageBytes
        let recordsBytes = records * recordBytes
        let textOffset = try pageAlignChecked(recordsOffset + recordsBytes)
        let ordersOffset = try pageAlignChecked(textOffset + text.count)
        let ordersBytes = records * Int(orderCount) * 4
        let anchorsOffset = try pageAlignChecked(ordersOffset + ordersBytes)
        let anchorsBytes = anchorCount * anchorBytes
        let seekIndexOffset = anchorsOffset + pageAlign(anchorsBytes)
        let seekDataOffset = seekEntries == 0
            ? seekIndexOffset
            : pageAlign(seekIndexOffset + seekIndexBytes)
        // The seek region's end is a u32 region offset in this layout (the
        // seek index's table offsets are u32, and every v1.1 region follows
        // it), so a `seekDataOffset` past `UInt32.max` — or one whose end
        // wraps — is refused with a clear error instead of trapping.
        guard seekDataOffset <= Int(UInt32.max) else {
            throw IndexError.indexTooLarge
        }
        let seekEnd = try checkedAdd(seekDataOffset, seekDataBytes)
        guard seekEnd <= Int(UInt32.max) else {
            throw IndexError.indexTooLarge
        }
        let artistDirOffset = try pageAlignChecked(seekEnd)
        let albumDirOffset = try pageAlignChecked(
            try checkedAdd(artistDirOffset, artistDirArea.count))
        let artistAlbumsOffset = try pageAlignChecked(
            try checkedAdd(albumDirOffset, albumDirArea.count))
        let hashIndexOffset = try pageAlignChecked(
            try checkedAdd(artistAlbumsOffset, artistAlbumsArea.count))
        let total = try checkedAdd(hashIndexOffset, hashIndexArea.count)
        var headerFlags: UInt32 = headerFlagDirs
        if seekEntries > 0 {
            headerFlags |= headerFlagSeekTables
        }

        var file = [UInt8](repeating: 0, count: total)

        // The header, first 128 bytes; the rest of the page stays zero.
        put32(&file, 0, magic)
        put16(&file, 4, version)
        put16(&file, 6, UInt16(headerBytes))
        put32(&file, 8, UInt32(pageBytes))
        put32(&file, 12, UInt32(pageShift))
        put32(&file, 16, UInt32(recordBytes))
        put32(&file, 20, UInt32(records))
        put64(&file, 24, UInt64(recordsOffset))
        put64(&file, 32, UInt64(textOffset))
        put64(&file, 40, UInt64(ordersOffset))
        put64(&file, 48, UInt64(anchorsOffset))
        put64(&file, 56, UInt64(seekIndexOffset))
        put64(&file, 64, UInt64(seekDataOffset))
        put32(&file, 72, UInt32(seekEntries))
        put32(&file, 76, headerFlags)
        put64(&file, 80, UInt64(recordsBytes))
        put64(&file, 88, UInt64(text.count))
        put64(&file, 96, UInt64(ordersBytes))
        put64(&file, 104, UInt64(anchorsBytes))
        put64(&file, 112, UInt64(seekIndexBytes))
        put64(&file, 120, UInt64(seekDataBytes))
        // The v1.1 header, bytes 128...231 of the 512-byte header; 232...511
        // stay zero (the file started as zeroes and nothing writes there).
        put32(&file, 128, UInt32(artistCount))
        put32(&file, 132, UInt32(albumCount))
        for index in 0..<formatKindCount {
            put32(&file, 136 + index * 4, formatCounts[index])
        }
        put32(&file, 164, 0)
        put64(&file, 168, UInt64(artistDirOffset))
        put64(&file, 176, UInt64(artistCount) * UInt64(artistDirEntryBytes))
        put64(&file, 184, UInt64(albumDirOffset))
        put64(&file, 192, UInt64(albumCount) * UInt64(albumDirEntryBytes))
        put64(&file, 200, UInt64(artistAlbumsOffset))
        put64(&file, 208, UInt64(albumCount) * UInt64(artistAlbumsEntryBytes))
        put64(&file, 216, UInt64(hashIndexOffset))
        put64(&file, 224, UInt64(records) * UInt64(hashIndexEntryBytes))

        file.replaceSubrange(recordsOffset..<(recordsOffset + recordBytesArea.count),
                             with: recordBytesArea)
        file.replaceSubrange(textOffset..<(textOffset + text.count), with: text)
        file.replaceSubrange(ordersOffset..<(ordersOffset + orderBytes.count),
                             with: orderBytes)
        file.replaceSubrange(anchorsOffset..<(anchorsOffset + anchorBytesArea.count),
                             with: anchorBytesArea)
        if seekEntries > 0 {
            file.replaceSubrange(seekIndexOffset..<(seekIndexOffset + seekIndexArea.count),
                                 with: seekIndexArea)
            file.replaceSubrange(seekDataOffset..<(seekDataOffset + seekDataArea.count),
                                 with: seekDataArea)
        }
        if !artistDirArea.isEmpty {
            file.replaceSubrange(artistDirOffset..<(artistDirOffset + artistDirArea.count),
                                 with: artistDirArea)
        }
        if !albumDirArea.isEmpty {
            file.replaceSubrange(albumDirOffset..<(albumDirOffset + albumDirArea.count),
                                 with: albumDirArea)
        }
        if !artistAlbumsArea.isEmpty {
            file.replaceSubrange(artistAlbumsOffset..<(artistAlbumsOffset + artistAlbumsArea.count),
                                 with: artistAlbumsArea)
        }
        if !hashIndexArea.isEmpty {
            file.replaceSubrange(hashIndexOffset..<(hashIndexOffset + hashIndexArea.count),
                                 with: hashIndexArea)
        }

        return Data(file)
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
        let data = try encode(tracks)
        let directory = url.deletingLastPathComponent()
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
            if FileManager.default.fileExists(atPath: url.path) {
                _ = try FileManager.default.replaceItemAt(url,
                                                          withItemAt: temporary)
            } else {
                try FileManager.default.moveItem(at: temporary, to: url)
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
    private static func v11HeaderFields(in data: Data) throws -> V11Header {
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
    private static func validateV11Header(_ header: V11Header,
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

    // MARK: - reading back

    /// The records of an index the companion wrote, for carrying metadata across
    /// sessions.
    ///
    /// The format stores only the low eight bytes of each content hash, so the
    /// returned `ContentHash` carries those bytes in a zero-padded digest. Its
    /// low eight bytes — the only part the format has — are exact, and writing
    /// the record again reproduces the same `content_hash`.
    public static func readTracks(at url: URL) throws -> [DenPodIndexTrack] {
        let data: Data
        do {
            data = try Data(contentsOf: url, options: .mappedIfSafe)
        } catch {
            throw IndexError.notAnIndex(error.localizedDescription)
        }
        return try readTracks(from: data)
    }

    public static func readTracks(from rawData: Data) throws -> [DenPodIndexTrack] {
        let data = rawData.startIndex == 0 ? rawData : Data(rawData)
        guard data.count >= headerBytes else {
            throw IndexError.notAnIndex("shorter than the 512-byte header")
        }
        guard read32(data, at: 0) == magic else {
            throw IndexError.notAnIndex("the magic is not DNIX")
        }
        guard read16(data, at: 4) == version else {
            throw IndexError.notAnIndex("unsupported version \(read16(data, at: 4))")
        }
        guard read16(data, at: 6) == UInt16(headerBytes),
              read32(data, at: 8) == UInt32(pageBytes),
              read32(data, at: 12) == UInt32(pageShift),
              read32(data, at: 16) == UInt32(recordBytes) else {
            throw IndexError.inconsistentHeader("page or record size")
        }

        // Contract A: a file whose header carries the dirs flag must also
        // carry consistent v1.1 counts and region bounds. A legacy v1 file
        // (flag clear) is read on its v1 regions alone, exactly as before.
        let v11 = try v11HeaderFields(in: data)
        try validateV11Header(v11,
                              reserved164: read32(data, at: 164),
                              records: read32(data, at: 20),
                              seekDataOffset: read64(data, at: 64),
                              seekDataBytes: read64(data, at: 120),
                              fileBytes: data.count)

        guard let records = Int(exactly: read32(data, at: 20)),
              let recordsOffset = Int(exactly: read64(data, at: 24)),
              let textOffset = Int(exactly: read64(data, at: 32)),
              let seekIndexOffset = Int(exactly: read64(data, at: 56)),
              let seekDataOffset = Int(exactly: read64(data, at: 64)),
              let seekEntries = Int(exactly: read32(data, at: 72)),
              let textBytes = Int(exactly: read64(data, at: 88)),
              let recordsBytes = Int(exactly: read64(data, at: 80)),
              let seekIndexBytes = Int(exactly: read64(data, at: 112)),
              let seekDataBytes = Int(exactly: read64(data, at: 120)) else {
            throw IndexError.inconsistentHeader("a region is outside the file")
        }

        let expectedRecordsBytes = records.multipliedReportingOverflow(by: recordBytes)
        let expectedSeekIndexBytes = seekEntries.multipliedReportingOverflow(by: seekEntryBytes)
        let expectedSeekDataBytes = seekEntries.multipliedReportingOverflow(by: seekTableBytes)

        func fits(_ offset: Int, _ length: Int) -> Bool {
            offset >= 0 && length >= 0 && offset <= data.count && length <= data.count - offset
        }

        guard !expectedRecordsBytes.overflow,
              recordsBytes == expectedRecordsBytes.partialValue,
              fits(recordsOffset, recordsBytes),
              fits(textOffset, textBytes),
              !expectedSeekIndexBytes.overflow,
              seekIndexBytes == expectedSeekIndexBytes.partialValue,
              !expectedSeekDataBytes.overflow,
              seekDataBytes == expectedSeekDataBytes.partialValue,
              fits(seekIndexOffset, seekIndexBytes),
              fits(seekDataOffset, seekDataBytes) else {
            throw IndexError.inconsistentHeader("a region is outside the file")
        }

        var seekAnchorsByRecord: [Int: [UInt64]] = [:]
        for slot in 0..<seekEntries {
            let entryAt = seekIndexOffset + slot * seekEntryBytes
            let recordIndex = Int(read32(data, at: entryAt))
            let tableOffset = Int(read32(data, at: entryAt + 4))
            let anchorTotal = Int(read16(data, at: entryAt + 8))
            guard anchorTotal == seekAnchorCount,
                  tableOffset >= 0,
                  tableOffset <= seekDataBytes,
                  seekTableBytes <= seekDataBytes - tableOffset else {
                throw IndexError.inconsistentHeader("seek table entry outside seek_data")
            }
            var anchors: [UInt64] = []
            anchors.reserveCapacity(seekAnchorCount)
            for idx in 0..<seekAnchorCount {
                anchors.append(read64(data, at: seekDataOffset + tableOffset + idx * 8))
            }
            seekAnchorsByRecord[recordIndex] = anchors
        }

        func text(at offset: UInt32) -> String? {
            let index = Int(offset)
            guard index < textBytes else { return nil }
            var end = textOffset + index
            let limit = textOffset + textBytes
            while end < limit && data[end] != 0 { end += 1 }
            guard end < limit else { return nil }
            return String(decoding: data[(textOffset + index)..<end], as: UTF8.self)
        }

        var tracks: [DenPodIndexTrack] = []
        tracks.reserveCapacity(records)
        for number in 0..<records {
            let at = recordsOffset + number * recordBytes
            let low = read64(data, at: at)
            guard let path = text(at: read32(data, at: at + 8)),
                  let artist = text(at: read32(data, at: at + 12)),
                  let album = text(at: read32(data, at: at + 16)),
                  let title = text(at: read32(data, at: at + 20)) else {
                throw IndexError.inconsistentHeader(
                    "record \(number) names text outside the table")
            }

            let formatValue = data[at + 38]
            let format: AudioFormat
            switch formatValue {
            case 1: format = .flac
            case 2: format = .alac
            case 3: format = .wav
            case 4: format = .aiff
            case 5: format = .mp3
            case 6: format = .aacLC
            default: format = .unknown
            }

            tracks.append(DenPodIndexTrack(
                contentHash: contentHash(fromLow: low),
                path: path,
                artist: artist,
                album: album,
                title: title,
                lengthBytes: UInt64(read32(data, at: at + 24)),
                durationMilliseconds: UInt64(read32(data, at: at + 28)),
                track: read16(data, at: at + 32),
                disc: read16(data, at: at + 34),
                year: read16(data, at: at + 36),
                format: format,
                bitrateKilobits: UInt16(data[at + 39]) * 8,
                seekAnchors: seekAnchorsByRecord[number]))
        }
        return tracks
    }

    // MARK: - the orders

    private struct Working {
        let track: DenPodIndexTrack
        let artistID: UInt32
        let albumID: UInt32
        let artistSort: [UInt8]
        let artistText: [UInt8]
        let albumSort: [UInt8]
        let albumText: [UInt8]
        let titleSort: [UInt8]
        let titleText: [UInt8]
        /// The record's path in NFD, matching the HFS+ bytes on the volume.
        let path: String
        let pathSort: [UInt8]
        let pathText: [UInt8]
        let bucket: Int
    }

    private struct AlbumIdentity: Hashable {
        let artistID: UInt32
        let album: String
        let year: UInt16
    }

    private static func asciiLowercased(_ s: String) -> String {
        var bytes = Array(s.utf8)
        for i in bytes.indices where bytes[i] >= UInt8(ascii: "A") && bytes[i] <= UInt8(ascii: "Z") {
            bytes[i] &+= 32
        }
        return String(decoding: bytes, as: UTF8.self)
    }

    /// A canonical sort key: NFD-decomposed, then ASCII case folded.
    ///
    /// Sorting is over the decomposed form so an accented name sorts by its
    /// base letter ("Émile" under E, not after Z as its composed UTF-8 bytes
    /// would), and so two spellings of one name — composed by one tagger,
    /// decomposed by HFS+ — produce one key. Display strings are never
    /// decomposed; only keys are.
    static func canonicalSortKey(_ text: String) -> String {
        asciiLowercased(text.decomposedStringWithCanonicalMapping)
    }

    /// §4.9: the display name, ASCII case folded, with one leading *The*, *A* or *An*
    /// ignored. The articles are tried longest first so "An Apple" loses "An "
    /// and not "A".
    static func artistSortKey(_ artist: String) -> String {
        var key = canonicalSortKey(artist.trimmingCharacters(in: .whitespacesAndNewlines))
        for article in ["the ", "an ", "a "] where key.hasPrefix(article) {
            key.removeFirst(article.count)
            break
        }
        return key.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    /// The album sort key: the canonical (NFD, ASCII-folded) album name.
    static func albumSortKey(_ album: String) -> String {
        canonicalSortKey(album)
    }

    /// The title sort key: the canonical (NFD, ASCII-folded) title.
    static func titleSortKey(_ title: String) -> String {
        canonicalSortKey(title)
    }

    /// A bucket of 0…25 for A–Z, 26 for anything that is not a letter, and 27
    /// for §7.5's `Unknown//Unsorted`, which sorts after every anchored run.
    ///
    /// The bucket is read from the decomposed sort key, so "Émile" (NFD:
    /// `E` + combining acute) lands in E whatever spelling the tag carried.
    private static func bucket(for track: DenPodIndexTrack,
                               artistSort: String) -> Int {
        if track.isUnsorted { return 27 }
        let decomposed = artistSort.decomposedStringWithCanonicalMapping
        guard let first = decomposed.utf8.first else { return 26 }
        let folded = first >= UInt8(ascii: "A") && first <= UInt8(ascii: "Z")
            ? first &+ 32 : first
        guard folded >= UInt8(ascii: "a"), folded <= UInt8(ascii: "z") else {
            return 26
        }
        return Int(folded - UInt8(ascii: "a"))
    }

    /// §6.2 prints a digit-leading name above the A, so bucket 26 comes first;
    /// A–Z follow, and `Unknown//Unsorted` is last.
    private static func bucketRank(_ bucket: Int) -> Int {
        if bucket == 26 { return 0 }
        if bucket == 27 { return 27 }
        return bucket + 1
    }

    private static func artistOrder(_ working: [Working]) -> [Int] {
        working.indices.sorted { left, right in
            let a = working[left]
            let b = working[right]
            if bucketRank(a.bucket) != bucketRank(b.bucket) {
                return bucketRank(a.bucket) < bucketRank(b.bucket)
            }
            if a.artistSort != b.artistSort {
                return a.artistSort.lexicographicallyPrecedes(b.artistSort)
            }
            if a.artistID != b.artistID { return a.artistID < b.artistID }
            if a.artistText != b.artistText {
                return a.artistText.lexicographicallyPrecedes(b.artistText)
            }
            if a.track.year != b.track.year { return a.track.year < b.track.year }
            if a.albumSort != b.albumSort {
                return a.albumSort.lexicographicallyPrecedes(b.albumSort)
            }
            if a.albumID != b.albumID { return a.albumID < b.albumID }
            if a.albumText != b.albumText {
                return a.albumText.lexicographicallyPrecedes(b.albumText)
            }
            if a.track.disc != b.track.disc { return a.track.disc < b.track.disc }
            if a.track.track != b.track.track { return a.track.track < b.track.track }
            if a.pathSort != b.pathSort {
                return a.pathSort.lexicographicallyPrecedes(b.pathSort)
            }
            return left < right
        }
    }

    private static func albumOrder(_ working: [Working]) -> [Int] {
        // Albums are groups, so a multi-disc album stays one contiguous run even
        // though its disc numbers differ. The group's sort key is the first
        // track's artist by §4.9's ordering, then release year, then album name.
        var groups: [UInt32: [Int]] = [:]
        for index in working.indices {
            groups[working[index].albumID, default: []].append(index)
        }

        let sortedGroups = groups.values.sorted { left, right in
            let a = representative(left, in: working)
            let b = representative(right, in: working)
            let aRank = groupIsUnsorted(left, working) ? 1 : 0
            let bRank = groupIsUnsorted(right, working) ? 1 : 0
            if aRank != bRank { return aRank < bRank }
            if a.artistSort != b.artistSort {
                return a.artistSort.lexicographicallyPrecedes(b.artistSort)
            }
            if a.track.year != b.track.year { return a.track.year < b.track.year }
            if a.albumSort != b.albumSort {
                return a.albumSort.lexicographicallyPrecedes(b.albumSort)
            }
            if a.albumText != b.albumText {
                return a.albumText.lexicographicallyPrecedes(b.albumText)
            }
            return a.albumID < b.albumID
        }

        var order: [Int] = []
        order.reserveCapacity(working.count)
        for group in sortedGroups {
            order.append(contentsOf: group.sorted { left, right in
                let a = working[left]
                let b = working[right]
                if a.track.disc != b.track.disc { return a.track.disc < b.track.disc }
                if a.track.track != b.track.track { return a.track.track < b.track.track }
                if a.pathSort != b.pathSort {
                    return a.pathSort.lexicographicallyPrecedes(b.pathSort)
                }
                return left < right
            })
        }
        return order
    }

    private static func representative(_ group: [Int],
                                       in working: [Working]) -> Working {
        group.map { working[$0] }.min { left, right in
            if left.artistSort != right.artistSort {
                return left.artistSort.lexicographicallyPrecedes(right.artistSort)
            }
            return left.artistID < right.artistID
        }!
    }

    private static func groupIsUnsorted(_ group: [Int], _ working: [Working]) -> Bool {
        group.allSatisfy { working[$0].track.isUnsorted }
    }

    private static func titleOrder(_ working: [Working]) -> [Int] {
        working.indices.sorted { left, right in
            let a = working[left]
            let b = working[right]
            let aRank = a.track.isUnsorted ? 1 : 0
            let bRank = b.track.isUnsorted ? 1 : 0
            if aRank != bRank { return aRank < bRank }
            if a.titleSort != b.titleSort {
                return a.titleSort.lexicographicallyPrecedes(b.titleSort)
            }
            if a.titleText != b.titleText {
                return a.titleText.lexicographicallyPrecedes(b.titleText)
            }
            if a.pathSort != b.pathSort {
                return a.pathSort.lexicographicallyPrecedes(b.pathSort)
            }
            return left < right
        }
    }

    private static func pathOrder(_ working: [Working]) -> [Int] {
        working.indices.sorted { left, right in
            let a = working[left]
            let b = working[right]
            let aRank = a.track.isUnsorted ? 1 : 0
            let bRank = b.track.isUnsorted ? 1 : 0
            if aRank != bRank { return aRank < bRank }
            if a.pathSort != b.pathSort {
                return a.pathSort.lexicographicallyPrecedes(b.pathSort)
            }
            if a.pathText != b.pathText {
                return a.pathText.lexicographicallyPrecedes(b.pathText)
            }
            return left < right
        }
    }

    private struct AnchorValue {
        let first: UInt32
        let count: UInt32
    }

    /// §9.9's anchors, over the artist order the device will read.
    ///
    /// Bucket 26 is written first because §6.2 sorts a digit-leading name above
    /// the A; A–Z follow in order and `Unknown//Unsorted` sits after all of
    /// them, so the anchored runs end at `records - unsorted`. An empty bucket
    /// still exists: its `first` is the next run's start, which is exactly what
    /// the ladder needs, and `count` is zero.
    private static func anchors(_ working: [Working]) -> [AnchorValue] {
        var counts = [Int](repeating: 0, count: anchorCount)
        for index in working.indices where !working[index].track.isUnsorted {
            counts[working[index].bucket] += 1
        }

        var values = [AnchorValue](repeating: AnchorValue(first: 0, count: 0),
                                   count: anchorCount)
        var first = 0
        for bucket in [26] + Array(0...25) {
            values[bucket] = AnchorValue(first: UInt32(first),
                                         count: UInt32(counts[bucket]))
            first += counts[bucket]
        }
        return values
    }

    // MARK: - track and disc numbers, from the file's own tags

    /// The two numbers §9.9's record carries beyond its text: which track of the
    /// disc, and which disc of the album. Both are the file's own tag, read from
    /// the container that holds it, and both are `0` when the file does not say —
    /// §7.5's rule that a missing field is never an invented one.
    ///
    /// The three containers are read where the tag actually lives rather than
    /// through AVFoundation's common metadata: `TRCK` and `TPOS` are ID3 frames,
    /// `trkn` and `disk` are MP4 atoms, and `TRACKNUMBER` and `DISCNUMBER` are
    /// Vorbis comments inside FLAC's metadata blocks. AVFoundation's
    /// `commonKey` vocabulary has no key for any of them, which is why these
    /// were zero until they were parsed here.
    public struct DenPodTagNumbers: Hashable, Sendable {
        public let track: UInt16
        public let disc: UInt16

        public init(track: UInt16 = 0, disc: UInt16 = 0) {
            self.track = track
            self.disc = disc
        }

        /// Neither tag present. The record then carries `0` in both fields, and
        /// the album order falls back to path — never to a number nobody wrote.
        public static let none = DenPodTagNumbers()

        public var isEmpty: Bool { track == 0 && disc == 0 }

        /// Two answers combined without letting a zero overwrite a number: the
        /// first tag that said something is the one kept.
        func merging(_ other: DenPodTagNumbers) -> DenPodTagNumbers {
            DenPodTagNumbers(track: track == 0 ? other.track : track,
                             disc: disc == 0 ? other.disc : disc)
        }
    }

    /// The numbers in one file, dispatching on the container's own signature.
    ///
    /// A tag is not read from an extension: an `.m4a` whose first bytes say
    /// `ID3` is an MP3-ish file and a `.flac` that does not begin `fLaC` is not
    /// one. The dispatch is the magic, and an unrecognised file answers `.none`.
    public static func numbers(in data: Data) -> DenPodTagNumbers {
        if data.count >= 10,
           data[data.startIndex] == 0x49,       // "ID3"
           data[data.startIndex + 1] == 0x44,
           data[data.startIndex + 2] == 0x33 {
            return id3Numbers(in: data)
        }
        if data.count >= 4,
           data[data.startIndex] == 0x66,       // "fLaC"
           data[data.startIndex + 1] == 0x4C,
           data[data.startIndex + 2] == 0x61,
           data[data.startIndex + 3] == 0x43 {
            return flacNumbers(in: data)
        }
        if isMP4(data) {
            return mp4Numbers(in: data, in: data.startIndex..<data.endIndex)
        }
        return .none
    }

    /// The numbers in the file at `url`. The data is mapped, not copied: the
    /// parser walks atoms and blocks by offset and never needs the whole file in
    /// memory, which matters for the album-sized files §7.7 copies verbatim.
    public static func numbers(at url: URL) -> DenPodTagNumbers {
        guard let data = try? Data(contentsOf: url, options: .mappedIfSafe) else {
            return .none
        }
        return numbers(in: data)
    }

    /// The album artist in one file, dispatching on the container's own
    /// signature like `numbers(in:)`, or "" when the file does not say.
    ///
    /// AVFoundation's common-key vocabulary has no album-artist key, so —
    /// like the track and disc numbers above — this is read where the tag
    /// lives: ID3's `TPE2` (v2.2's `TP2`), MP4's `aART`, and FLAC's
    /// `ALBUMARTIST` Vorbis comment. A compilation's tracks each credit
    /// their own performer under the track artist, while the album belongs
    /// to its album artist; §9.9's record carries the latter when present.
    public static func albumArtist(in data: Data) -> String {
        if data.count >= 10,
           data[data.startIndex] == 0x49,       // "ID3"
           data[data.startIndex + 1] == 0x44,
           data[data.startIndex + 2] == 0x33 {
            return id3AlbumArtist(in: data)
        }
        if data.count >= 4,
           data[data.startIndex] == 0x66,       // "fLaC"
           data[data.startIndex + 1] == 0x4C,
           data[data.startIndex + 2] == 0x61,
           data[data.startIndex + 3] == 0x43 {
            return flacAlbumArtist(in: data)
        }
        if isMP4(data) {
            return mp4AlbumArtist(in: data,
                                   in: data.startIndex..<data.endIndex)
        }
        return ""
    }

    /// The album artist in the file at `url`, mapped like `numbers(at:)`.
    public static func albumArtist(at url: URL) -> String {
        guard let data = try? Data(contentsOf: url, options: .mappedIfSafe) else {
            return ""
        }
        return albumArtist(in: data)
    }

    /// `"3/12"` is track 3, `"07"` is track 7, and anything that does not begin
    /// with a number is zero. The total after the separator is the disc's or the
    /// album's business, not the record's; §9.9 carries one number.
    public static func number(fromTagText text: String) -> UInt16 {
        let head = text.split(separator: "/", maxSplits: 1,
                              omittingEmptySubsequences: false).first
            .map(String.init) ?? text
        let trimmed = head.trimmingCharacters(in: .whitespacesAndNewlines)
        var digits = ""
        for character in trimmed {
            guard character.isASCII, character.isNumber else { break }
            digits.append(character)
        }
        guard !digits.isEmpty, let value = UInt16(digits) else { return 0 }
        return value
    }

    // MARK: - ID3v2 (MP3)

    /// `TRCK` / `TPOS` from an ID3v2 tag: v2.2's three-character `TRK`/`TPA`,
    /// and v2.3/v2.4's four-character frames. A frame whose body does not decode
    /// is skipped rather than guessed at, and the walk stops at the first frame
    /// id that is not one, which is how a tag with padding ends.
    private static func id3Numbers(in data: Data) -> DenPodTagNumbers {
        guard data.count >= 10 else { return .none }
        let base = data.startIndex
        let major = Int(data[base + 3])
        let flags = data[base + 5]
        // v2.3 and v2.4 use four syncsafe bytes; v2.2's size predates that and
        // is a plain 32-bit big-endian number.
        let declared = major == 2 ? Int(be32(data, at: base + 6))
                                  : syncsafe(data, at: base + 6)
        let end = min(data.endIndex, base + 10 + declared)
        var cursor = base + 10

        // An extended header sits before the frames; its size field includes or
        // excludes itself depending on the major version. Both shapes are read.
        if flags & 0x40 != 0 {
            if major == 4 {
                guard cursor + 4 <= end else { return .none }
                cursor += syncsafe(data, at: cursor)
            } else {
                guard cursor + 4 <= end else { return .none }
                let size = Int(be32(data, at: cursor)) + 4
                guard size >= 4, cursor + size <= end else { return .none }
                cursor += size
            }
        }

        let headerBytes = major == 2 ? 6 : 10
        let trackID = major == 2 ? "TRK" : "TRCK"
        let discID = major == 2 ? "TPA" : "TPOS"
        var track: UInt16 = 0
        var disc: UInt16 = 0

        while cursor + headerBytes <= end {
            let idLength = major == 2 ? 3 : 4
            let id = fourcc(data, at: cursor, length: idLength)
            // Padding, or a frame id that is not four characters, ends the tag.
            if id.isEmpty { break }

            let size: Int
            if major == 2 {
                size = Int(be24(data, at: cursor + 3))
            } else if major == 4 {
                size = syncsafe(data, at: cursor + 4)
            } else {
                size = Int(be32(data, at: cursor + 4))
            }
            guard size >= 0 else { break }
            let payloadStart = cursor + headerBytes
            guard payloadStart + size <= end else { break }
            let payload = payloadStart..<(payloadStart + size)

            if id == trackID, track == 0 {
                track = number(fromTagText: id3Text(data[payload]))
            } else if id == discID, disc == 0 {
                disc = number(fromTagText: id3Text(data[payload]))
            }
            if track != 0 && disc != 0 { break }
            cursor = payloadStart + size
        }

        return DenPodTagNumbers(track: track, disc: disc)
    }

    /// A frame body: one encoding byte and then the text in that encoding.
    /// ISO-8859-1, UTF-16 with a BOM, UTF-16BE and UTF-8 are the four ID3v2
    /// allows; a NUL terminator is legal and is trimmed with the spaces.
    private static func id3Text(_ bytes: Data) -> String {
        guard let encoding = bytes.first else { return "" }
        let body = bytes[bytes.startIndex + 1..<bytes.endIndex]
        let decoded: String?
        switch encoding {
        case 0: decoded = String(data: body, encoding: .isoLatin1)
        case 1: decoded = String(data: body, encoding: .utf16)
        case 2: decoded = String(data: body, encoding: .utf16BigEndian)
        case 3: decoded = String(data: body, encoding: .utf8)
        default: decoded = nil
        }
        guard let text = decoded else { return "" }
        return joinedNULSeparated(text)
    }

    /// ID3 multi-value text frames separate values with NUL (and a single
    /// trailing NUL terminates the whole frame). Joining the values with
    /// ", " preserves every credit and guarantees no 0x00 survives into a
    /// record field — the index text pool is NUL-terminated, so an embedded
    /// NUL would truncate the field on the device.
    private static func joinedNULSeparated(_ text: String) -> String {
        text.components(separatedBy: "\u{0}")
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
            .joined(separator: ", ")
    }

    /// `TPE2` (v2.2's `TP2`) from an ID3v2 tag: the frame walk `id3Numbers`
    /// makes, read for the one text frame instead of the two numbers.
    private static func id3AlbumArtist(in data: Data) -> String {
        guard data.count >= 10 else { return "" }
        let base = data.startIndex
        let major = Int(data[base + 3])
        let flags = data[base + 5]
        let declared = major == 2 ? Int(be32(data, at: base + 6))
                                  : syncsafe(data, at: base + 6)
        let end = min(data.endIndex, base + 10 + declared)
        var cursor = base + 10

        if flags & 0x40 != 0 {
            if major == 4 {
                guard cursor + 4 <= end else { return "" }
                cursor += syncsafe(data, at: cursor)
            } else {
                guard cursor + 4 <= end else { return "" }
                let size = Int(be32(data, at: cursor)) + 4
                guard size >= 4, cursor + size <= end else { return "" }
                cursor += size
            }
        }

        let headerBytes = major == 2 ? 6 : 10
        let albumArtistID = major == 2 ? "TP2" : "TPE2"
        while cursor + headerBytes <= end {
            let idLength = major == 2 ? 3 : 4
            let id = fourcc(data, at: cursor, length: idLength)
            if id.isEmpty { break }

            let size: Int
            if major == 2 {
                size = Int(be24(data, at: cursor + 3))
            } else if major == 4 {
                size = syncsafe(data, at: cursor + 4)
            } else {
                size = Int(be32(data, at: cursor + 4))
            }
            guard size >= 0 else { break }
            let payloadStart = cursor + headerBytes
            guard payloadStart + size <= end else { break }

            if id == albumArtistID {
                let text = id3Text(data[payloadStart..<(payloadStart + size)])
                if !text.isEmpty { return text }
            }
            cursor = payloadStart + size
        }
        return ""
    }

    // MARK: - Vorbis comments (FLAC)

    /// The FLAC metadata block chain from `fLaC` to the `VORBIS_COMMENT` block
    /// (type 4), whose `TRACKNUMBER` and `DISCNUMBER` the record takes. FLAC's
    /// comment block is the same one Ogg Vorbis uses; the walk is FLAC's because
    /// that is the container §11.3 plays.
    private static func flacNumbers(in data: Data) -> DenPodTagNumbers {
        let base = data.startIndex
        var cursor = base + 4
        while cursor + 4 <= data.endIndex {
            let header = data[cursor]
            let isLast = header & 0x80 != 0
            let type = header & 0x7F
            let length = Int(be24(data, at: cursor + 1))
            let start = cursor + 4
            guard start + length <= data.endIndex else { break }
            if type == 4 {
                return vorbisNumbers(in: data, in: start..<(start + length))
            }
            if isLast { break }
            cursor = start + length
        }
        return .none
    }

    /// `KEY=value` entries, each length-prefixed little-endian behind a vendor
    /// string and an entry count. Keys are compared upper-cased: the spec writes
    /// them that way, and a file from another tagger need not.
    private static func vorbisNumbers(in data: Data,
                                      in range: Range<Int>) -> DenPodTagNumbers {
        var cursor = range.lowerBound
        guard cursor + 4 <= range.upperBound else { return .none }
        let vendorLength = Int(le32(data, at: cursor))
        cursor += 4 + vendorLength
        guard cursor + 4 <= range.upperBound else { return .none }
        let count = Int(le32(data, at: cursor))
        cursor += 4

        var track: UInt16 = 0
        var disc: UInt16 = 0
        for _ in 0..<min(count, 4096) {
            guard cursor + 4 <= range.upperBound else { break }
            let length = Int(le32(data, at: cursor))
            cursor += 4
            guard length >= 0, cursor + length <= range.upperBound else { break }
            let entry = String(decoding: data[cursor..<(cursor + length)],
                               as: UTF8.self)
            cursor += length

            guard let separator = entry.firstIndex(of: "=") else { continue }
            let key = entry[..<separator].uppercased()
            let value = String(entry[entry.index(after: separator)...])
            switch key {
            case "TRACKNUMBER", "TRACK":
                if track == 0 { track = number(fromTagText: value) }
            case "DISCNUMBER", "DISC":
                if disc == 0 { disc = number(fromTagText: value) }
            default:
                break
            }
            if track != 0 && disc != 0 { break }
        }
        return DenPodTagNumbers(track: track, disc: disc)
    }

    /// The `ALBUMARTIST` comment in a FLAC file's `VORBIS_COMMENT` block:
    /// the block walk `flacNumbers` makes, read for the one text entry.
    private static func flacAlbumArtist(in data: Data) -> String {
        let base = data.startIndex
        var cursor = base + 4
        while cursor + 4 <= data.endIndex {
            let header = data[cursor]
            let isLast = header & 0x80 != 0
            let type = header & 0x7F
            let length = Int(be24(data, at: cursor + 1))
            let start = cursor + 4
            guard start + length <= data.endIndex else { break }
            if type == 4 {
                return vorbisAlbumArtist(in: data, in: start..<(start + length))
            }
            if isLast { break }
            cursor = start + length
        }
        return ""
    }

    private static func vorbisAlbumArtist(in data: Data,
                                          in range: Range<Int>) -> String {
        var cursor = range.lowerBound
        guard cursor + 4 <= range.upperBound else { return "" }
        let vendorLength = Int(le32(data, at: cursor))
        cursor += 4 + vendorLength
        guard cursor + 4 <= range.upperBound else { return "" }
        let count = Int(le32(data, at: cursor))
        cursor += 4

        for _ in 0..<min(count, 4096) {
            guard cursor + 4 <= range.upperBound else { break }
            let length = Int(le32(data, at: cursor))
            cursor += 4
            guard length >= 0, cursor + length <= range.upperBound else { break }
            let entry = String(decoding: data[cursor..<(cursor + length)],
                               as: UTF8.self)
            cursor += length

            guard let separator = entry.firstIndex(of: "=") else { continue }
            let key = entry[..<separator].uppercased()
            let value = String(entry[entry.index(after: separator)...])
                .trimmingCharacters(in: .whitespacesAndNewlines)
            if ["ALBUMARTIST", "ALBUM ARTIST", "ALBUM_ARTIST"].contains(key),
               !value.isEmpty {
                return value
            }
        }
        return ""
    }

    // MARK: - MP4 atoms (M4A)

    /// The `moov/udta/meta/ilst` walk. `trkn` and `disk` are binary tuples —
    /// two reserved bytes, the number, the total, two more — and a tagger that
    /// wrote the pair as text is decoded as text. `meta` is a full box, so its
    /// four version/flag bytes are skipped before its children.
    private static func mp4Numbers(in data: Data, in range: Range<Int>,
                                   depth: Int = 0) -> DenPodTagNumbers {
        var result = DenPodTagNumbers()
        guard depth < 16,
              range.lowerBound >= data.startIndex,
              range.upperBound <= data.endIndex else { return result }
        var cursor = range.lowerBound

        while cursor + 8 <= range.upperBound {
            let size32 = be32(data, at: cursor)
            let type = fourcc(data, at: cursor + 4, length: 4)
            var header = 8
            var size = Int(size32)
            if size32 == 1 {
                guard cursor + 16 <= range.upperBound else { break }
                let large = be64(data, at: cursor + 8)
                guard large <= UInt64(Int.max) else { break }
                size = Int(large)
                header = 16
            } else if size32 == 0 {
                size = range.upperBound - cursor   // "to the end of the file"
            }
            guard size >= header, size <= range.upperBound - cursor else { break }
            let payload = (cursor + header)..<(cursor + size)

            switch type {
            case "moov", "udta", "ilst":
                result = result.merging(mp4Numbers(in: data, in: payload, depth: depth + 1))
            case "meta":
                let children = payload.count > 4
                    ? (payload.lowerBound + 4)..<payload.upperBound : payload
                result = result.merging(mp4Numbers(in: data, in: children, depth: depth + 1))
            case "trkn":
                if result.track == 0,
                   let value = mp4ItemValue(data, in: payload) {
                    result = DenPodTagNumbers(track: value, disc: result.disc)
                }
            case "disk":
                if result.disc == 0,
                   let value = mp4ItemValue(data, in: payload) {
                    result = DenPodTagNumbers(track: result.track, disc: value)
                }
            default:
                break
            }
            if result.track != 0 && result.disc != 0 { break }
            cursor += size
        }
        return result
    }

    /// The number inside a `trkn`/`disk` atom: its `data` child, then the
    /// payload. A type indicator of 1 means UTF-8 text; anything else is the
    /// binary tuple, whose number is the third and fourth bytes.
    private static func mp4ItemValue(_ data: Data, in payload: Range<Int>) -> UInt16? {
        var cursor = payload.lowerBound
        while cursor + 8 <= payload.upperBound {
            let size = Int(be32(data, at: cursor))
            let type = fourcc(data, at: cursor + 4, length: 4)
            guard size >= 8, cursor + size <= payload.upperBound else { break }
            if type == "data" {
                // A `data` atom carries four bytes of type/flags and four of
                // locale before the value; a body shorter than that is not one.
                guard size >= 16 else { break }
                let body = (cursor + 16)..<(cursor + size)
                return mp4DataValue(data, in: body, type: be32(data, at: cursor + 8))
            }
            cursor += size
        }
        // Some writers store the tuple without a `data` child; the atom's body
        // is then the value itself.
        return mp4DataValue(data, in: payload, type: 0)
    }

    private static func mp4DataValue(_ data: Data, in range: Range<Int>,
                                     type: UInt32) -> UInt16? {
        guard range.lowerBound <= range.upperBound,
              range.upperBound <= data.endIndex,
              !range.isEmpty else { return nil }
        let kind = type & 0x00FF_FFFF
        if kind == 1 {
            let text = String(decoding: data[range], as: UTF8.self)
            return number(fromTagText: text)
        }
        // The binary tuple is two reserved bytes, the number, the total and two
        // more: the number is at +2 however many of the pair were written, and a
        // body with no reserved bytes starts with it.
        let base = range.lowerBound
        if range.count >= 4 {
            return UInt16(be16(data, at: base + 2))
        }
        if range.count >= 2 {
            return UInt16(be16(data, at: base))
        }
        return nil
    }

    /// The `aART` atom in the `moov/udta/meta/ilst` walk `mp4Numbers`
    /// makes, read as the text it is instead of a binary tuple.
    private static func mp4AlbumArtist(in data: Data, in range: Range<Int>,
                                       depth: Int = 0) -> String {
        guard depth < 16,
              range.lowerBound >= data.startIndex,
              range.upperBound <= data.endIndex else { return "" }
        var cursor = range.lowerBound

        while cursor + 8 <= range.upperBound {
            let size32 = be32(data, at: cursor)
            let type = fourcc(data, at: cursor + 4, length: 4)
            var header = 8
            var size = Int(size32)
            if size32 == 1 {
                guard cursor + 16 <= range.upperBound else { break }
                let large = be64(data, at: cursor + 8)
                guard large <= UInt64(Int.max) else { break }
                size = Int(large)
                header = 16
            } else if size32 == 0 {
                size = range.upperBound - cursor
            }
            guard size >= header, size <= range.upperBound - cursor else { break }
            let payload = (cursor + header)..<(cursor + size)

            switch type {
            case "moov", "udta", "ilst":
                let found = mp4AlbumArtist(in: data, in: payload, depth: depth + 1)
                if !found.isEmpty { return found }
            case "meta":
                let children = payload.count > 4
                    ? (payload.lowerBound + 4)..<payload.upperBound : payload
                let found = mp4AlbumArtist(in: data, in: children, depth: depth + 1)
                if !found.isEmpty { return found }
            case "aART":
                let text = mp4TextValue(data, in: payload)
                if !text.isEmpty { return text }
            default:
                break
            }
            cursor += size
        }
        return ""
    }

    /// The text inside an `aART` atom: its `data` child with a type
    /// indicator of 1 (UTF-8), or the atom's own payload where a writer
    /// stored the text without one.
    private static func mp4TextValue(_ data: Data, in payload: Range<Int>) -> String {
        var cursor = payload.lowerBound
        while cursor + 8 <= payload.upperBound {
            let size = Int(be32(data, at: cursor))
            let type = fourcc(data, at: cursor + 4, length: 4)
            guard size >= 8, cursor + size <= payload.upperBound else { break }
            if type == "data" {
                guard size >= 16 else { break }
                let kind = be32(data, at: cursor + 8) & 0x00FF_FFFF
                guard kind == 1 else { return "" }
                let body = (cursor + 16)..<(cursor + size)
                return joinedNULSeparated(
                    String(decoding: data[body], as: UTF8.self))
            }
            cursor += size
        }
        return joinedNULSeparated(String(decoding: data[payload], as: UTF8.self))
    }

    /// `ftyp`, `moov`, `mdat`, `free`, `wide`, `skip`, `pnot` are the top-level
    /// atoms a QuickTime/MP4 file may begin with. The signature is one of them
    /// at offset 4, which is enough to tell an MP4 from anything else here.
    private static func isMP4(_ data: Data) -> Bool {
        guard data.count >= 8 else { return false }
        let type = fourcc(data, at: data.startIndex + 4, length: 4)
        return ["ftyp", "moov", "mdat", "free", "wide", "skip", "pnot"]
            .contains(type)
    }

    // MARK: - format vocabulary

    /// `DEN_INDEX_FORMAT_*`. A format the device cannot decode is not given one
    /// of the six numbers: it is `UNKNOWN`, and the record's unplayable flag
    /// says why.
    public static func formatByte(_ format: AudioFormat) -> UInt8 {
        switch format {
        case .flac: return 1
        case .alac: return 2
        case .wav: return 3
        case .aiff: return 4
        case .mp3: return 5
        case .aacLC: return 6
        case .heAAC, .vorbis, .opus, .wma, .ape, .dsd, .unknown: return 0
        }
    }

    // MARK: - byte helpers

    public static func hexBytes(_ hex: String) -> [UInt8] {
        var bytes: [UInt8] = []
        bytes.reserveCapacity(hex.count / 2)
        var index = hex.startIndex
        while index < hex.endIndex {
            let next = hex.index(index, offsetBy: 2, limitedBy: hex.endIndex)
                ?? hex.endIndex
            bytes.append(UInt8(hex[index..<next], radix: 16) ?? 0)
            index = next
        }
        return bytes
    }

    /// The zero-padded digest `readTracks` builds from the eight bytes the
    /// format stores. See its documentation for why this is not a second hash.
    private static func contentHash(fromLow low: UInt64) -> ContentHash {
        var hex = ""
        hex.reserveCapacity(64)
        for index in 0..<8 {
            let byte = UInt8((low >> (8 * UInt64(index))) & 0xFF)
            hex += String(format: "%02x", byte)
        }
        hex += String(repeating: "0", count: 64 - hex.count)
        return ContentHash(hex)!
    }

    private static func pageAlign(_ value: Int) -> Int {
        (value + pageBytes - 1) & ~(pageBytes - 1)
    }

    /// The four-character atom/frame name at `offset`. A name with a NUL in it
    /// is not a name, and the caller's bounds are checked here so no walk has to
    /// repeat it.
    private static func fourcc(_ data: Data, at offset: Int, length: Int) -> String {
        guard offset >= data.startIndex, length > 0,
              offset + length <= data.endIndex else { return "" }
        var name = ""
        name.reserveCapacity(length)
        for index in 0..<length {
            let byte = data[offset + index]
            if byte == 0 { return "" }
            name.append(Character(UnicodeScalar(byte)))
        }
        return name
    }

    /// ID3v2's four syncsafe bytes: seven bits each, which is why a tag can
    /// never claim more than 256 MB.
    private static func syncsafe(_ data: Data, at offset: Int) -> Int {
        guard offset + 4 <= data.endIndex else { return 0 }
        return (Int(data[offset] & 0x7F) << 21)
            | (Int(data[offset + 1] & 0x7F) << 14)
            | (Int(data[offset + 2] & 0x7F) << 7)
            | Int(data[offset + 3] & 0x7F)
    }

    private static func be16(_ data: Data, at offset: Int) -> UInt16 {
        guard offset + 2 <= data.endIndex else { return 0 }
        return (UInt16(data[offset]) << 8) | UInt16(data[offset + 1])
    }

    private static func be24(_ data: Data, at offset: Int) -> UInt32 {
        guard offset + 3 <= data.endIndex else { return 0 }
        return (UInt32(data[offset]) << 16)
            | (UInt32(data[offset + 1]) << 8)
            | UInt32(data[offset + 2])
    }

    private static func be32(_ data: Data, at offset: Int) -> UInt32 {
        guard offset + 4 <= data.endIndex else { return 0 }
        return (UInt32(data[offset]) << 24)
            | (UInt32(data[offset + 1]) << 16)
            | (UInt32(data[offset + 2]) << 8)
            | UInt32(data[offset + 3])
    }

    private static func be64(_ data: Data, at offset: Int) -> UInt64 {
        (UInt64(be32(data, at: offset)) << 32) | UInt64(be32(data, at: offset + 4))
    }

    private static func le32(_ data: Data, at offset: Int) -> UInt32 {
        guard offset + 4 <= data.endIndex else { return 0 }
        return UInt32(data[offset])
            | (UInt32(data[offset + 1]) << 8)
            | (UInt32(data[offset + 2]) << 16)
            | (UInt32(data[offset + 3]) << 24)
    }

    private static func textByteCount(of data: Data) -> Int {
        guard data.count >= 96 else { return 0 }
        return Int(read64(data, at: 88))
    }

    private static func put16(_ bytes: inout [UInt8], _ offset: Int, _ value: UInt16) {
        bytes[offset] = UInt8(value & 0xFF)
        bytes[offset + 1] = UInt8((value >> 8) & 0xFF)
    }

    private static func put32(_ bytes: inout [UInt8], _ offset: Int, _ value: UInt32) {
        bytes[offset] = UInt8(value & 0xFF)
        bytes[offset + 1] = UInt8((value >> 8) & 0xFF)
        bytes[offset + 2] = UInt8((value >> 16) & 0xFF)
        bytes[offset + 3] = UInt8((value >> 24) & 0xFF)
    }

    private static func put64(_ bytes: inout [UInt8], _ offset: Int, _ value: UInt64) {
        put32(&bytes, offset, UInt32(value & 0xFFFF_FFFF))
        put32(&bytes, offset + 4, UInt32(value >> 32))
    }

    static func read16(_ bytes: Data, at offset: Int) -> UInt16 {
        UInt16(bytes[offset]) | (UInt16(bytes[offset + 1]) << 8)
    }

    static func read32(_ bytes: Data, at offset: Int) -> UInt32 {
        UInt32(bytes[offset]) |
        (UInt32(bytes[offset + 1]) << 8) |
        (UInt32(bytes[offset + 2]) << 16) |
        (UInt32(bytes[offset + 3]) << 24)
    }

    static func read64(_ bytes: Data, at offset: Int) -> UInt64 {
        UInt64(read32(bytes, at: offset)) |
        (UInt64(read32(bytes, at: offset + 4)) << 32)
    }
}
