// DenPod companion — the byte encoder for §9.9's index.
//
// This file holds `DenPodIndexWriter.encode(_:)` and the little-endian byte
// writers it uses. The on-disk layout is `shared/formats/index/den_index.h`'s,
// mirrored in `DenPodIndexWriter.swift`'s header and verified by the device's
// own C reader. Nothing here is written to disk; `write(_:to:)` is the one
// place a file appears.

import Foundation

extension DenPodIndexWriter {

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
            let artistSortBytes = Array(artistSort.utf8)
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
                contentHashLow: track.contentHashLow,
                artistID: artistID,
                albumID: albumID,
                artistSort: artistSortBytes,
                artistText: Array(track.artist.utf8),
                albumSort: Array(albumKey.utf8),
                albumText: Array(track.album.utf8),
                titleSort: canonicalSortBytes(track.title),
                titleText: Array(track.title.utf8),
                path: nfdPath,
                pathSort: asciiFoldedBytes(nfdPath),
                pathText: Array(nfdPath.utf8),
                bucket: bucket(for: track, artistSortBytes: artistSortBytes)))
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
            .map { (contentHash: $0.element.contentHashLow,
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

            put64(&recordBytesArea, at + 0, entry.contentHashLow)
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

    private static func pageAlign(_ value: Int) -> Int {
        (value + pageBytes - 1) & ~(pageBytes - 1)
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
}
