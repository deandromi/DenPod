// DenPod companion — track/disc numbers, album artist and format vocabulary.
//
// Track and disc numbers live where each container puts its own tags: ID3v2's
// `TRCK`/`TPOS` (`TRK`/`TPA` in v2.2), MP4's `trkn`/`disk`, and FLAC's Vorbis
// comments. Album artist comes from ID3's `TPE2`/`TP2`, MP4's `aART`, or FLAC's
// `ALBUMARTIST`. A missing tag is zero or empty, never an invented value; the
// container is recognised by its magic bytes, not its extension.

import Foundation

extension DenPodIndexWriter {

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
        /// The declared track total from a "3/12"-style tag, or 0 when absent.
        public let trackTotal: UInt16
        /// The declared disc total from a "1/2"-style tag, or 0 when absent.
        public let discTotal: UInt16

        public init(track: UInt16 = 0, disc: UInt16 = 0,
                    trackTotal: UInt16 = 0, discTotal: UInt16 = 0) {
            self.track = track
            self.disc = disc
            self.trackTotal = trackTotal
            self.discTotal = discTotal
        }

        /// Neither tag present. The record then carries `0` in both fields, and
        /// the album order falls back to path — never to a number nobody wrote.
        public static let none = DenPodTagNumbers()

        public var isEmpty: Bool { track == 0 && disc == 0 }

        /// Two answers combined without letting a zero overwrite a number: the
        /// first tag that said something is the one kept.
        func merging(_ other: DenPodTagNumbers) -> DenPodTagNumbers {
            DenPodTagNumbers(track: track == 0 ? other.track : track,
                             disc: disc == 0 ? other.disc : disc,
                             trackTotal: trackTotal == 0 ? other.trackTotal : trackTotal,
                             discTotal: discTotal == 0 ? other.discTotal : discTotal)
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

    /// The total after the separator in a `"3/12"`-style tag: `"3/12"` is
    /// twelve, `"07"` has no total (zero), and anything without a numeric
    /// second component is zero. This is the field the archaeology
    /// missing-final-track check needs (§BA2/BA5); §9.9's index record still
    /// carries only the one number.
    public static func total(fromTagText text: String) -> UInt16 {
        let parts = text.split(separator: "/", maxSplits: 1,
                               omittingEmptySubsequences: false)
        guard parts.count == 2 else { return 0 }
        let trimmed = parts[1].trimmingCharacters(in: .whitespacesAndNewlines)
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
        // The tag-header size is four syncsafe bytes in EVERY major version —
        // seven bits per byte, high bit must be zero (ID3v2.2's "ID3v2 size"
        // field, ID3v2.3.0 §3.1, ID3v2.4.0 §4; `MP3SeekTableBuilder`'s
        // `id3v2TagTotalSize` reads it the same way). Only the FRAME sizes
        // depend on the version (three plain bytes in v2.2, plain big-endian
        // in v2.3, syncsafe in v2.4; decoded at the frame sites below).
        // Reading the header size as plain big-endian overestimates it (the
        // big-endian reading of syncsafe bytes is never smaller), pushing
        // `end` past the declared tag so the frame walk can accept a fake
        // frame in the audio bytes that follow the tag (AE2).
        guard let declared = syncsafeTagSize(data, at: base + 6) else { return .none }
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
        var trackTotal: UInt16 = 0
        var discTotal: UInt16 = 0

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
                let text = id3Text(data[payload])
                track = number(fromTagText: text)
                trackTotal = total(fromTagText: text)
            } else if id == discID, disc == 0 {
                let text = id3Text(data[payload])
                disc = number(fromTagText: text)
                discTotal = total(fromTagText: text)
            }
            if track != 0 && disc != 0 { break }
            cursor = payloadStart + size
        }

        return DenPodTagNumbers(track: track, disc: disc,
                                trackTotal: trackTotal, discTotal: discTotal)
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
        // The tag-header size is syncsafe in every major version (see
        // `id3Numbers`); a header whose size bytes carry a high bit is not a
        // tag this walk will enter (AE2).
        guard let declared = syncsafeTagSize(data, at: base + 6) else { return "" }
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
        var trackTotal: UInt16 = 0
        var discTotal: UInt16 = 0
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
                if track == 0 {
                    track = number(fromTagText: value)
                    trackTotal = total(fromTagText: value)
                }
            case "TRACKTOTAL", "TOTALTRACKS":
                if trackTotal == 0 { trackTotal = number(fromTagText: value) }
            case "DISCNUMBER", "DISC":
                if disc == 0 {
                    disc = number(fromTagText: value)
                    discTotal = total(fromTagText: value)
                }
            case "DISCTOTAL", "TOTALDISCS":
                if discTotal == 0 { discTotal = number(fromTagText: value) }
            default:
                break
            }
            if track != 0 && disc != 0 { break }
        }
        return DenPodTagNumbers(track: track, disc: disc,
                                trackTotal: trackTotal, discTotal: discTotal)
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
                   let pair = mp4ItemPair(data, in: payload) {
                    result = DenPodTagNumbers(track: pair.number, disc: result.disc,
                                              trackTotal: pair.total,
                                              discTotal: result.discTotal)
                }
            case "disk":
                if result.disc == 0,
                   let pair = mp4ItemPair(data, in: payload) {
                    result = DenPodTagNumbers(track: result.track, disc: pair.number,
                                              trackTotal: result.trackTotal,
                                              discTotal: pair.total)
                }
            default:
                break
            }
            if result.track != 0 && result.disc != 0 { break }
            cursor += size
        }
        return result
    }

    /// The number and total inside a `trkn`/`disk` atom: its `data` child,
    /// then the payload. A type indicator of 1 means UTF-8 text ("3/12");
    /// anything else is the binary tuple — two reserved bytes, the number,
    /// the total, two more — whose number is at +2 and total at +4.
    private static func mp4ItemPair(_ data: Data, in payload: Range<Int>)
        -> (number: UInt16, total: UInt16)?
    {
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
                return mp4DataPair(data, in: body, type: be32(data, at: cursor + 8))
            }
            cursor += size
        }
        // Some writers store the tuple without a `data` child; the atom's body
        // is then the value itself.
        return mp4DataPair(data, in: payload, type: 0)
    }

    private static func mp4DataPair(_ data: Data, in range: Range<Int>,
                                    type: UInt32) -> (number: UInt16, total: UInt16)? {
        guard range.lowerBound <= range.upperBound,
              range.upperBound <= data.endIndex,
              !range.isEmpty else { return nil }
        let kind = type & 0x00FF_FFFF
        if kind == 1 {
            let text = String(decoding: data[range], as: UTF8.self)
            return (number(fromTagText: text), total(fromTagText: text))
        }
        // The binary tuple is two reserved bytes, the number, the total and two
        // more: the number is at +2 and the total at +4 however many of the
        // pair were written, and a body with no reserved bytes starts with it.
        let base = range.lowerBound
        if range.count >= 6 {
            return (UInt16(be16(data, at: base + 2)),
                    UInt16(be16(data, at: base + 4)))
        }
        if range.count >= 4 {
            return (UInt16(be16(data, at: base + 2)), 0)
        }
        if range.count >= 2 {
            return (UInt16(be16(data, at: base)), 0)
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

    /// The ID3v2 **tag-header** size, strict: four syncsafe bytes, seven bits
    /// each, and every high bit must be zero — in every major version,
    /// v2.2 included (ID3v2.2's "ID3v2 size" field is `4 * %0xxxxxxx`, the
    /// same shape v2.3 §3.1 and v2.4 §4 specify; `MP3SeekTableBuilder`'s
    /// `id3v2TagTotalSize` refuses a high bit the same way). Returns nil when
    /// any byte carries its high bit: a size field that is not syncsafe is
    /// not a size, and reading it as plain big-endian would overestimate the
    /// tag and let the frame walk run past the tag into the audio bytes
    /// (AE2). Frame sizes keep their own per-version rules at the frame
    /// sites; this helper is only for the ten-byte tag header.
    private static func syncsafeTagSize(_ data: Data, at offset: Int) -> Int? {
        guard offset + 4 <= data.endIndex else { return nil }
        var value = 0
        for index in 0..<4 {
            let byte = data[offset + index]
            guard byte & 0x80 == 0 else { return nil }
            value = (value << 7) | Int(byte)
        }
        return value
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
}
