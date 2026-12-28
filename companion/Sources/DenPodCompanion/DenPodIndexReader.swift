// DenPod companion — reading §9.9's index back into tracks.
//
// The companion writes the index and reads it back to carry metadata across
// sessions; the on-disk format is still `den_index.h`'s. Decoding is deduplicated
// by text-table offset so a shared artist or album is decoded once per unique
// offset instead of once per record.

import Foundation

private let denIndexHexDigits: [UInt8] = Array("0123456789abcdef".utf8)

extension DenPodIndexWriter {

    // MARK: - reading back

    /// The records of an index the companion wrote, for carrying metadata across
    /// sessions.
    ///
    /// The format stores only the low eight bytes of each content hash, so the
    /// returned `ContentHash` carries those bytes in a zero-padded digest. Its
    /// low eight bytes — the only part the format has — are exact, and writing
    /// the record again reproduces the same `content_hash`.
    public static func readTracks(at url: URL) throws -> [DenPodIndexTrack] {
        // The index lives at the mount's root, so the file's own directory is
        // the mount anchor: verification refuses a symlinked `denpod-index`
        // and any resolved escape before the file is mapped (C2/CC7 class).
        try readTracks(at: url, relativeTo: url.deletingLastPathComponent())
    }

    /// `readTracks(at:)` with an explicit mount anchor. The target is verified
    /// with `SafeMountPath.verifiedFileURL` — parent-chain containment plus a
    /// refusal of a symlinked final component — and the verified standardized
    /// URL is what gets mapped. Throws `SafeMountPathError` when the path is
    /// unsafe; a plain unreadable file still throws `IndexError.notAnIndex`.
    public static func readTracks(at url: URL,
                                  relativeTo mount: URL) throws -> [DenPodIndexTrack] {
        let verifiedURL = try SafeMountPath.verifiedFileURL(url, relativeTo: mount)
        let data: Data
        do {
            data = try Data(contentsOf: verifiedURL, options: .mappedIfSafe)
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

        // Deduplicated artist/album strings share one offset in the table, so
        // decode each unique offset once instead of once per record.
        var textCache: [UInt32: String] = [:]
        func text(at offset: UInt32) -> String? {
            if let cached = textCache[offset] { return cached }
            let index = Int(offset)
            guard index < textBytes else { return nil }
            var end = textOffset + index
            let limit = textOffset + textBytes
            while end < limit && data[end] != 0 { end += 1 }
            guard end < limit else { return nil }
            let decoded = String(decoding: data[(textOffset + index)..<end],
                                 as: UTF8.self)
            textCache[offset] = decoded
            return decoded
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

    private static func contentHash(fromLow low: UInt64) -> ContentHash {
        var bytes = [UInt8](repeating: 0x30, count: 64)
        for index in 0..<8 {
            let byte = UInt8((low >> (8 * UInt64(index))) & 0xFF)
            bytes[index * 2] = denIndexHexDigits[Int(byte >> 4)]
            bytes[index * 2 + 1] = denIndexHexDigits[Int(byte & 0x0F)]
        }
        return ContentHash(String(decoding: bytes, as: UTF8.self))!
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
