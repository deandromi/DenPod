// DenPod companion — §9.9's index, read back byte by byte.
//
// This suite is the companion's half of the format contract. Every field is
// decoded here with a literal offset and a literal width, never through the
// writer's own helpers, so a wrong offset in both would have to be the same
// wrong offset in two files. `shared/formats/index/den_index.c`'s
// `parse_header` and `parse_record` are the source of the offsets and the
// comments below name them.
//
// The claims:
//
//   * the 512-byte header carries `den_index.h`'s constants and six lengths
//     that agree with the counts they describe;
//   * a record is 64 bytes, little-endian, and `parse_record` finds every field
//     where this file puts it;
//   * the text table is deduplicated and begins with a NUL at offset 0;
//   * all four orders are permutations and are what §4.9 and §6.2 say they are;
//   * the 27 anchors partition the artist order, A–Z never go backwards, and
//     `Unknown//Unsorted` sits after the anchored runs;
//   * an empty library is still a valid index.

import XCTest
@testable import DenPodCompanion

final class DenPodIndexWriterTests: XCTestCase {

    // MARK: - helpers

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func track(_ path: String,
                       artist: String = "",
                       album: String = "",
                       title: String = "",
                       length: UInt64 = 1000,
                       duration: UInt64 = 2000,
                       number: UInt16 = 1,
                       disc: UInt16 = 1,
                       year: UInt16 = 2000,
                       format: AudioFormat = .flac,
                       bitrate: UInt16 = 320,
                       hashValue: Int = 1) -> DenPodIndexTrack {
        DenPodIndexTrack(contentHash: hash(hashValue),
                         path: path,
                         artist: artist,
                         album: album,
                         title: title,
                         lengthBytes: length,
                         durationMilliseconds: duration,
                         track: number,
                         disc: disc,
                         year: year,
                         format: format,
                         bitrateKilobits: bitrate)
    }

    /// A decode of the written bytes with literal offsets. It deliberately does
    /// not call any `DenPodIndexWriter` reader.
    private struct Parsed {
        let data: Data

        func u16(_ offset: Int) -> UInt16 {
            UInt16(data[offset]) | (UInt16(data[offset + 1]) << 8)
        }

        func u32(_ offset: Int) -> UInt32 {
            UInt32(data[offset]) |
            (UInt32(data[offset + 1]) << 8) |
            (UInt32(data[offset + 2]) << 16) |
            (UInt32(data[offset + 3]) << 24)
        }

        func u64(_ offset: Int) -> UInt64 {
            UInt64(u32(offset)) | (UInt64(u32(offset + 4)) << 32)
        }

        var magic: UInt32 { u32(0) }
        var version: UInt16 { u16(4) }
        var headerBytes: UInt16 { u16(6) }
        var pageBytes: UInt32 { u32(8) }
        var pageShift: UInt32 { u32(12) }
        var recordBytes: UInt32 { u32(16) }
        var records: Int { Int(u32(20)) }
        var recordsOffset: Int { Int(u64(24)) }
        var textOffset: Int { Int(u64(32)) }
        var ordersOffset: Int { Int(u64(40)) }
        var anchorsOffset: Int { Int(u64(48)) }
        var seekIndexOffset: Int { Int(u64(56)) }
        var seekDataOffset: Int { Int(u64(64)) }
        var seekEntries: UInt32 { u32(72) }
        var flags: UInt32 { u32(76) }
        var recordsBytes: UInt64 { u64(80) }
        var textBytes: UInt64 { u64(88) }
        var ordersBytes: UInt64 { u64(96) }
        var anchorsBytes: UInt64 { u64(104) }
        var seekIndexBytes: UInt64 { u64(112) }
        var seekDataBytes: UInt64 { u64(120) }

        // Contract A's v1.1 header fields, at their literal offsets.
        var artistCount: Int { Int(u32(128)) }
        var albumCount: Int { Int(u32(132)) }
        func formatCount(_ index: Int) -> UInt32 { u32(136 + index * 4) }
        var reserved164: UInt32 { u32(164) }
        var artistDirOffset: Int { Int(u64(168)) }
        var artistDirBytes: UInt64 { u64(176) }
        var albumDirOffset: Int { Int(u64(184)) }
        var albumDirBytes: UInt64 { u64(192) }
        var artistAlbumsOffset: Int { Int(u64(200)) }
        var artistAlbumsBytes: UInt64 { u64(208) }
        var hashIndexOffset: Int { Int(u64(216)) }
        var hashIndexBytes: UInt64 { u64(224) }

        func artistDir(_ index: Int) -> (first: UInt32, tracks: UInt32,
                                          artistID: UInt32, firstRecord: UInt32) {
            let at = artistDirOffset + index * 16
            return (u32(at), u32(at + 4), u32(at + 8), u32(at + 12))
        }

        func albumDir(_ index: Int) -> (first: UInt32, tracks: UInt32,
                                        albumID: UInt32, artistID: UInt32,
                                        firstRecord: UInt32, reserved: UInt32) {
            let at = albumDirOffset + index * 24
            return (u32(at), u32(at + 4), u32(at + 8), u32(at + 12),
                    u32(at + 16), u32(at + 20))
        }

        func artistAlbum(_ index: Int) -> (artistID: UInt32, albumIndex: UInt32) {
            let at = artistAlbumsOffset + index * 8
            return (u32(at), u32(at + 4))
        }

        func hashIndex(_ index: Int) -> (contentHash: UInt64, record: UInt32,
                                         reserved: UInt32) {
            let at = hashIndexOffset + index * 16
            return (u64(at), u32(at + 8), u32(at + 12))
        }

        func text(at offset: UInt32) -> String {
            let start = textOffset + Int(offset)
            var end = start
            while data[end] != 0 { end += 1 }
            return String(decoding: data[start..<end], as: UTF8.self)
        }

        func textByte(at index: Int) -> UInt8 {
            data[textOffset + index]
        }

        /// `parse_record`'s field order, decoded at literal offsets.
        struct Record {
            let contentHash: UInt64
            let pathOffset: UInt32
            let artistOffset: UInt32
            let albumOffset: UInt32
            let titleOffset: UInt32
            let lengthBytes: UInt32
            let durationMilliseconds: UInt32
            let track: UInt16
            let disc: UInt16
            let year: UInt16
            let format: UInt8
            let bitrate: UInt8
            let flags: UInt8
            let reserved: (UInt8, UInt8, UInt8)
            let albumID: UInt32
            let artistID: UInt32
        }

        func record(_ number: Int) -> Record {
            let at = recordsOffset + number * DenPodIndexWriter.recordBytes
            return Record(contentHash: u64(at),
                          pathOffset: u32(at + 8),
                          artistOffset: u32(at + 12),
                          albumOffset: u32(at + 16),
                          titleOffset: u32(at + 20),
                          lengthBytes: u32(at + 24),
                          durationMilliseconds: u32(at + 28),
                          track: u16(at + 32),
                          disc: u16(at + 34),
                          year: u16(at + 36),
                          format: data[at + 38],
                          bitrate: data[at + 39],
                          flags: data[at + 40],
                          reserved: (data[at + 41], data[at + 42], data[at + 43]),
                          albumID: u32(at + 44),
                          artistID: u32(at + 48))
        }

        /// Order `order` at `position`, from `orders_offset +
        /// order * records * 4 + position * 4`.
        func order(_ order: Int, _ position: Int) -> UInt32 {
            u32(ordersOffset + order * records * 4 + position * 4)
        }

        func anchor(_ letter: Int) -> (first: UInt32, count: UInt32) {
            (u32(anchorsOffset + letter * 8),
             u32(anchorsOffset + letter * 8 + 4))
        }
    }

    private func parsed(_ tracks: [DenPodIndexTrack]) throws -> Parsed {
        Parsed(data: try DenPodIndexWriter.encode(tracks))
    }

    private func artistOrder(_ parsed: Parsed) -> [Int] {
        (0..<parsed.records).map { Int(parsed.order(0, $0)) }
    }

    // MARK: - header

    func testHeaderCarriesDenIndexConstantsAndConsistentLengths() throws {
        let index = try parsed([
            track("Music/a.flac", hashValue: 1),
            track("Music/b.flac", hashValue: 2),
            track("Music/c.flac", hashValue: 3),
        ])

        XCTAssertEqual(index.magic, 0x5849_4E44, "DNIX read little-endian")
        XCTAssertEqual(index.version, 1)
        XCTAssertEqual(index.headerBytes, 512)
        XCTAssertEqual(index.pageBytes, 4096)
        XCTAssertEqual(index.pageShift, 12)
        XCTAssertEqual(index.recordBytes, 64)
        XCTAssertEqual(index.records, 3)
        XCTAssertEqual(index.seekEntries, 0, "the companion writes no seek tables")
        XCTAssertEqual(index.flags, DenPodIndexWriter.headerFlagDirs,
                       "Contract A: the dirs flag is set, and no seek flag without seek tables")

        XCTAssertEqual(index.recordsOffset, 4096,
                       "records start on the second page")
        XCTAssertEqual(index.recordsBytes, 3 * 64)
        XCTAssertEqual(index.ordersBytes, UInt64(3 * 4 * 4))
        XCTAssertEqual(index.anchorsBytes, 27 * 8)

        XCTAssertGreaterThanOrEqual(index.textBytes, 1,
                                    "offset 0 is the empty string")
        XCTAssertEqual(index.recordsOffset % 4096, 0)
        XCTAssertEqual(index.textOffset % 4096, 0)
        XCTAssertEqual(index.ordersOffset % 4096, 0)
        XCTAssertEqual(index.anchorsOffset % 4096, 0)

        XCTAssertGreaterThanOrEqual(UInt64(index.textOffset),
                                    UInt64(index.recordsOffset) + index.recordsBytes,
                                    "the text table follows the records")
        XCTAssertEqual(index.seekIndexBytes, 0)
        XCTAssertEqual(index.seekDataBytes, 0)
        XCTAssertEqual(index.seekDataOffset, index.seekIndexOffset)
        // The v1.1 regions follow the (empty) seek region; the file ends at
        // the end of `hash_index`, not where v1 used to end.
        XCTAssertEqual(UInt64(index.data.count),
                       UInt64(index.hashIndexOffset) + index.hashIndexBytes,
                       "the file ends where hash_index ends")
        XCTAssertGreaterThan(index.data.count, index.seekDataOffset)
    }

    /// Storage-lane handoff: the header's seek-tables bit is its own named
    /// constant (`DEN_INDEX_HEADER_FLAG_SEEK_TABLES`), not the record flag
    /// reused as a header bit. The bit value is unchanged, so files already
    /// emitted read the same; this pins the value, the emission, and the
    /// clear case.
    func testHeaderSeekTablesFlagIsNamedAndEmittedWithSeekEntries() throws {
        XCTAssertEqual(DenPodIndexWriter.headerFlagSeekTables, 0x0000_0004,
                       "DEN_INDEX_HEADER_FLAG_SEEK_TABLES keeps the emitted bit value")
        XCTAssertEqual(DenPodIndexWriter.headerFlagSeekTables,
                       UInt32(DenPodIndexWriter.flagSeekTable),
                       "same bit value as the record flag, but a distinct named header constant")

        let anchors = (0..<DenPodIndexWriter.seekAnchorCount).map { UInt64($0 * 4096) }
        let withSeekTable = DenPodIndexTrack(
            contentHash: hash(7),
            path: "Music/vbr.mp3",
            artist: "A", album: "B", title: "C",
            lengthBytes: 1000,
            durationMilliseconds: 2000,
            format: .mp3,
            bitrateKilobits: 320,
            seekAnchors: anchors)
        let index = try parsed([withSeekTable, track("Music/b.flac", hashValue: 2)])

        XCTAssertEqual(index.seekEntries, 1)
        XCTAssertEqual(index.flags & DenPodIndexWriter.headerFlagSeekTables,
                       DenPodIndexWriter.headerFlagSeekTables,
                       "a file with seek tables carries the header bit")
        XCTAssertEqual(index.flags & DenPodIndexWriter.headerFlagDirs,
                       DenPodIndexWriter.headerFlagDirs,
                       "the dirs flag is independent of the seek-tables bit")

        // The record flag and the header flag are different domains that
        // happen to share a bit value: the record byte marks the track, the
        // header word marks the file.
        XCTAssertEqual(index.record(0).flags & DenPodIndexWriter.flagSeekTable,
                       DenPodIndexWriter.flagSeekTable)

        // Without seek tables the header bit stays clear.
        let plain = try parsed([track("Music/b.flac", hashValue: 2)])
        XCTAssertEqual(plain.seekEntries, 0)
        XCTAssertEqual(plain.flags & DenPodIndexWriter.headerFlagSeekTables, 0,
                       "no seek entries, no header seek-tables bit")
    }

    // MARK: - Contract A v1.1 regions

    /// Five artist groups (one of them `Unknown//Unsorted`) and six album
    /// groups across all seven format bytes, so every v1.1 count is small
    /// enough to state exactly.
    private func v11Fixture() -> [DenPodIndexTrack] {
        [
            track("Music/beatles-abbey1.flac", artist: "The Beatles",
                  album: "Abbey Road", title: "One", year: 1969,
                  format: .flac, hashValue: 11),
            track("Music/beatles-abbey2.m4a", artist: "Beatles",
                  album: "Abbey Road", title: "Two", year: 1969,
                  format: .alac, hashValue: 22),
            track("Music/beatles-letitbe.mp3", artist: "The Beatles",
                  album: "Let It Be", title: "Three", year: 1970,
                  format: .mp3, hashValue: 33),
            track("Music/apc.wav", artist: "A Perfect Circle",
                  album: "Mer de Noms", title: "Four", year: 2000,
                  format: .wav, hashValue: 44),
            track("Music/3dd.aiff", artist: "3 Doors Down",
                  album: "The Better Life", title: "Five", year: 2000,
                  format: .aiff, hashValue: 55),
            track("Music/zebra.m4a", artist: "Zebra", album: "Zebra",
                  title: "Six", year: 1983, format: .aacLC, hashValue: 66),
            track("Music/unknown.bin", format: .unknown, hashValue: 77),
        ]
    }

    func testV11HeaderFieldsCountsAlignmentsAndSequentialLayout() throws {
        let index = try parsed(v11Fixture())

        XCTAssertEqual(index.flags & DenPodIndexWriter.headerFlagDirs,
                       DenPodIndexWriter.headerFlagDirs)
        XCTAssertEqual(index.artistCount, 5,
                       "3 Doors Down, Beatles, A Perfect Circle, Zebra, Unsorted")
        XCTAssertEqual(index.albumCount, 6,
                       "Abbey Road is one album for both Beatles spellings")
        XCTAssertEqual((0..<7).map { index.formatCount($0) },
                       [1, 1, 1, 1, 1, 1, 1],
                       "one record per format byte, UNKNOWN through AAC")
        XCTAssertEqual(index.reserved164, 0)

        XCTAssertEqual(index.artistDirBytes, UInt64(5 * 16))
        XCTAssertEqual(index.albumDirBytes, UInt64(6 * 24))
        XCTAssertEqual(index.artistAlbumsBytes, UInt64(6 * 8))
        XCTAssertEqual(index.hashIndexBytes, UInt64(7 * 16))

        for offset in [index.artistDirOffset, index.albumDirOffset,
                       index.artistAlbumsOffset, index.hashIndexOffset] {
            XCTAssertEqual(offset % 4096, 0, "every v1.1 region is page-aligned")
        }

        func pageAligned(_ value: Int) -> Int { (value + 4095) & ~4095 }
        let seekEnd = index.seekDataOffset + Int(index.seekDataBytes)
        XCTAssertEqual(index.artistDirOffset, pageAligned(seekEnd),
                       "artist_dir follows seekData")
        XCTAssertEqual(index.albumDirOffset,
                       pageAligned(index.artistDirOffset + Int(index.artistDirBytes)))
        XCTAssertEqual(index.artistAlbumsOffset,
                       pageAligned(index.albumDirOffset + Int(index.albumDirBytes)))
        XCTAssertEqual(index.hashIndexOffset,
                       pageAligned(index.artistAlbumsOffset + Int(index.artistAlbumsBytes)))
        XCTAssertEqual(UInt64(index.data.count),
                       UInt64(index.hashIndexOffset) + index.hashIndexBytes)

        for byte in 232..<512 {
            XCTAssertEqual(index.data[byte], 0, "header byte \(byte) is zero padding")
        }
    }

    /// The directories are the device's runs, reconstructed here from the
    /// orders and records alone — the same walk `den_model_library.c` makes.
    func testArtistDirAndAlbumDirMatchDeviceRunGrouping() throws {
        let index = try parsed(v11Fixture())

        var expectedArtists: [(first: UInt32, tracks: UInt32, artistID: UInt32,
                               firstRecord: UInt32)] = []
        var position = 0
        while position < index.records {
            let firstRecord = index.order(0, position)
            let artistID = index.record(Int(firstRecord)).artistID
            var end = position + 1
            while end < index.records,
                  index.record(Int(index.order(0, end))).artistID == artistID {
                end += 1
            }
            expectedArtists.append((UInt32(position), UInt32(end - position),
                                    artistID, firstRecord))
            position = end
        }
        XCTAssertEqual(index.artistCount, expectedArtists.count)
        for entry in expectedArtists.indices {
            let expected = expectedArtists[entry]
            let actual = index.artistDir(entry)
            XCTAssertEqual(actual.first, expected.first, "artist \(entry)")
            XCTAssertEqual(actual.tracks, expected.tracks, "artist \(entry)")
            XCTAssertEqual(actual.artistID, expected.artistID, "artist \(entry)")
            XCTAssertEqual(actual.firstRecord, expected.firstRecord, "artist \(entry)")
        }

        var expectedAlbums: [(first: UInt32, tracks: UInt32, albumID: UInt32,
                              artistID: UInt32, firstRecord: UInt32)] = []
        position = 0
        while position < index.records {
            let firstRecord = index.order(1, position)
            let albumID = index.record(Int(firstRecord)).albumID
            var end = position + 1
            while end < index.records,
                  index.record(Int(index.order(1, end))).albumID == albumID {
                end += 1
            }
            expectedAlbums.append((UInt32(position), UInt32(end - position),
                                   albumID,
                                   index.record(Int(firstRecord)).artistID,
                                   firstRecord))
            position = end
        }
        XCTAssertEqual(index.albumCount, expectedAlbums.count)
        for entry in expectedAlbums.indices {
            let expected = expectedAlbums[entry]
            let actual = index.albumDir(entry)
            XCTAssertEqual(actual.first, expected.first, "album \(entry)")
            XCTAssertEqual(actual.tracks, expected.tracks, "album \(entry)")
            XCTAssertEqual(actual.albumID, expected.albumID, "album \(entry)")
            XCTAssertEqual(actual.artistID, expected.artistID, "album \(entry)")
            XCTAssertEqual(actual.firstRecord, expected.firstRecord, "album \(entry)")
            XCTAssertEqual(actual.reserved, 0, "album \(entry)")
        }
    }

    func testArtistAlbumsAndHashIndexAreSortedAsContracted() throws {
        let index = try parsed(v11Fixture())

        XCTAssertEqual(index.artistAlbumsBytes,
                       UInt64(index.albumCount) * 8)
        var seenAlbums = Set<UInt32>()
        var previous: (artistID: UInt32, albumIndex: UInt32)?
        for entry in 0..<index.albumCount {
            let actual = index.artistAlbum(entry)
            XCTAssertEqual(actual.artistID,
                           index.albumDir(Int(actual.albumIndex)).artistID,
                           "artist_albums \(entry) names its album's artist")
            XCTAssertTrue(seenAlbums.insert(actual.albumIndex).inserted,
                          "album \(actual.albumIndex) listed twice")
            if let previous {
                XCTAssertLessThanOrEqual(
                    previous.artistID, actual.artistID,
                    "artist_albums is sorted by artistID first")
                if previous.artistID == actual.artistID {
                    XCTAssertLessThan(previous.albumIndex, actual.albumIndex,
                                      "then by albumIndex")
                }
            }
            previous = actual
        }
        XCTAssertEqual(seenAlbums.count, index.albumCount)

        var previousHash: (contentHash: UInt64, record: UInt32,
                           reserved: UInt32)?
        var seenRecords = Set<UInt32>()
        for entry in 0..<index.records {
            let actual = index.hashIndex(entry)
            XCTAssertEqual(actual.contentHash,
                           index.record(Int(actual.record)).contentHash,
                           "hash_index \(entry) is its record's hash")
            XCTAssertEqual(actual.reserved, 0, "hash_index \(entry)")
            XCTAssertTrue(seenRecords.insert(actual.record).inserted,
                          "record \(actual.record) listed twice")
            if let previousHash {
                XCTAssertLessThanOrEqual(
                    previousHash.contentHash, actual.contentHash,
                    "hash_index is sorted by contentHash")
                if previousHash.contentHash == actual.contentHash {
                    XCTAssertLessThan(previousHash.record, actual.record,
                                      "then by record")
                }
            }
            previousHash = actual
        }
        XCTAssertEqual(seenRecords.count, index.records)
    }

    func testHashIndexOrdersEqualHashesByRecordNumber() throws {
        // The varying byte is digest byte 0 — the least significant byte of
        // the stored `content_hash` — so the low eight bytes read back as
        // the byte's value followed by zeroes.
        func firstByteTrack(_ path: String, _ byte: Int) -> DenPodIndexTrack {
            let hex = String(format: "%02x", byte)
                + String(repeating: "00", count: 31)
            return DenPodIndexTrack(contentHash: ContentHash(hex)!,
                                    path: path, artist: "Artist",
                                    album: "Album", title: "Title",
                                    lengthBytes: 1_000, format: .flac)
        }
        let tracks = [
            firstByteTrack("Music/a.flac", 40),
            firstByteTrack("Music/b.flac", 10),
            firstByteTrack("Music/c.flac", 30),
            firstByteTrack("Music/d.flac", 20),
            firstByteTrack("Music/e.flac", 20),
            firstByteTrack("Music/f.flac", 50),
        ]
        let index = try parsed(tracks)
        let expected: [(UInt64, UInt32)] =
            [(10, 1), (20, 3), (20, 4), (30, 2), (40, 0), (50, 5)]
        for entry in expected.indices {
            let actual = index.hashIndex(entry)
            XCTAssertEqual(actual.contentHash, expected[entry].0, "entry \(entry)")
            XCTAssertEqual(actual.record, expected[entry].1, "entry \(entry)")
            XCTAssertEqual(actual.reserved, 0, "entry \(entry)")
        }
    }

    func testV11HeaderDecodesThroughTheReadbackAccessor() throws {
        let index = try parsed(v11Fixture())
        let decoded = try DenPodIndexWriter.decodedV11Header(from: index.data)

        XCTAssertEqual(decoded.flags, index.flags)
        XCTAssertEqual(decoded.artistCount, UInt32(index.artistCount))
        XCTAssertEqual(decoded.albumCount, UInt32(index.albumCount))
        XCTAssertEqual(decoded.formatCounts, (0..<7).map { index.formatCount($0) })
        XCTAssertEqual(decoded.artistDirOffset, UInt64(index.artistDirOffset))
        XCTAssertEqual(decoded.artistDirBytes, index.artistDirBytes)
        XCTAssertEqual(decoded.albumDirOffset, UInt64(index.albumDirOffset))
        XCTAssertEqual(decoded.albumDirBytes, index.albumDirBytes)
        XCTAssertEqual(decoded.artistAlbumsOffset, UInt64(index.artistAlbumsOffset))
        XCTAssertEqual(decoded.artistAlbumsBytes, index.artistAlbumsBytes)
        XCTAssertEqual(decoded.hashIndexOffset, UInt64(index.hashIndexOffset))
        XCTAssertEqual(decoded.hashIndexBytes, index.hashIndexBytes)
    }

    /// Backward compatibility, in the reader's terms: strip the v1.1 header
    /// and regions away and the v1 file that remains still reads back the
    /// same tracks, because no v1 offset moved.
    func testLegacyV1FileStillReadsWhenV11HeaderIsAbsent() throws {
        let index = try parsed(v11Fixture())
        var legacy = index.data
        legacy[76] &= ~UInt8(DenPodIndexWriter.headerFlagDirs)
        for byte in 128..<512 { legacy[byte] = 0 }
        let seekEnd = index.seekDataOffset + Int(index.seekDataBytes)
        let truncated = Data(legacy[0..<seekEnd])

        let readBack = try DenPodIndexWriter.readTracks(from: truncated)
        XCTAssertEqual(readBack.map(\.path), v11Fixture().map(\.path))
        XCTAssertEqual(readBack.map(\.artist), v11Fixture().map(\.artist))
    }

    func testReadTracksRefusesCorruptV11HeaderFields() throws {
        let base = try DenPodIndexWriter.encode(v11Fixture())

        for offset in [136, 168, 176, 184, 216, 224] {
            var corrupted = base
            corrupted[offset] ^= 0xFF
            XCTAssertThrowsError(try DenPodIndexWriter.readTracks(from: corrupted)) {
                error in
                guard case DenPodIndexWriter.IndexError.inconsistentHeader = error else {
                    XCTFail("expected inconsistentHeader for byte \(offset), got \(error)")
                    return
                }
            }
        }

        var reserved = base
        reserved[164] = 1
        XCTAssertThrowsError(try DenPodIndexWriter.readTracks(from: reserved)) { error in
            guard case DenPodIndexWriter.IndexError.inconsistentHeader = error else {
                XCTFail("expected inconsistentHeader for reserved 164, got \(error)")
                return
            }
        }

        // The pre-replace verification refuses the same corruption before a
        // bad write could replace a good index.
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodV11Verify-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent(DenPodIndexWriter.fileName)
        var corruptedFile = base
        corruptedFile[176] ^= 0xFF
        try corruptedFile.write(to: url)
        XCTAssertThrowsError(try DenPodIndexWriter.verifyWrittenIndex(
            at: url, expectedBytes: corruptedFile.count))
    }

    // MARK: - records

    func testRecordLayoutMatchesParseRecord() throws {
        let digest = "0001020304050607" + String(repeating: "00", count: 24)
        let one = DenPodIndexTrack(contentHash: ContentHash(digest)!,
                                   path: "Music/Abbey Road/01 Come Together.flac",
                                   artist: "The Beatles",
                                   album: "Abbey Road",
                                   title: "Come Together",
                                   lengthBytes: 123_456,
                                   durationMilliseconds: 259_000,
                                   track: 1,
                                   disc: 2,
                                   year: 1969,
                                   format: .flac,
                                   bitrateKilobits: 320)
        let index = try parsed([one])
        let record = index.record(0)

        // Digest bytes 00 01 02 03 04 05 06 07, little-endian.
        XCTAssertEqual(record.contentHash, 0x0706_0504_0302_0100)
        XCTAssertEqual(index.text(at: record.pathOffset),
                       "Music/Abbey Road/01 Come Together.flac")
        XCTAssertEqual(index.text(at: record.artistOffset), "The Beatles")
        XCTAssertEqual(index.text(at: record.albumOffset), "Abbey Road")
        XCTAssertEqual(index.text(at: record.titleOffset), "Come Together")
        XCTAssertEqual(record.lengthBytes, 123_456)
        XCTAssertEqual(record.durationMilliseconds, 259_000)
        XCTAssertEqual(record.track, 1)
        XCTAssertEqual(record.disc, 2)
        XCTAssertEqual(record.year, 1969)
        XCTAssertEqual(record.format, 1, "DEN_INDEX_FORMAT_FLAC")
        XCTAssertEqual(record.bitrate, 40, "320 kbit/s in 8 kbit/s units")
        XCTAssertEqual(record.flags, 0)
        XCTAssertEqual(record.reserved.0, 0)
        XCTAssertEqual(record.reserved.1, 0)
        XCTAssertEqual(record.reserved.2, 0)
    }

    func testEveryFormatByteIsDenIndexFormat() throws {
        let cases: [(AudioFormat, UInt8)] = [
            (.unknown, 0), (.flac, 1), (.alac, 2), (.wav, 3),
            (.aiff, 4), (.mp3, 5), (.aacLC, 6),
            (.vorbis, 0), (.opus, 0), (.heAAC, 0), (.wma, 0),
            (.ape, 0), (.dsd, 0),
        ]
        for (format, expected) in cases {
            let index = try parsed([track("Music/a.flac", format: format)])
            XCTAssertEqual(index.record(0).format, expected, format.name)
        }
    }

    func testUnplayableAndUnsortedFlagsAreOrdinaryRecordsWithBits() throws {
        let index = try parsed([
            track("Music/plays.flac", artist: "Artist", album: "Album",
                  title: "Title"),
            track("Music/unknown.ogg", format: .vorbis),
        ])

        XCTAssertEqual(index.record(0).flags, 0)
        XCTAssertEqual(index.record(1).flags,
                       DenPodIndexWriter.flagUnplayable
                       | DenPodIndexWriter.flagUnsorted)
        XCTAssertEqual(index.records, 2,
                       "the unsorted bucket is not a second record shape")
    }

    func testAlbumAndArtistIDsKeepGroupsContiguous() throws {
        let index = try parsed([
            track("Music/beatles1.flac", artist: "The Beatles",
                  album: "Abbey Road", year: 1969, hashValue: 1),
            track("Music/ac.flac", artist: "A Perfect Circle",
                  album: "Mer de Noms", year: 2000, hashValue: 2),
            track("Music/beatles2.flac", artist: "Beatles",
                  album: "Abbey Road", year: 1969, hashValue: 3),
            track("Music/beatles3.flac", artist: "The Beatles",
                  album: "Let It Be", year: 1970, hashValue: 4),
        ])

        let first = index.record(0)
        let second = index.record(1)
        let third = index.record(2)
        let fourth = index.record(3)

        XCTAssertEqual(first.artistID, third.artistID,
                       "The Beatles and Beatles are one artist after §4.9")
        XCTAssertNotEqual(first.artistID, second.artistID)
        XCTAssertEqual(first.albumID, third.albumID)
        XCTAssertNotEqual(first.albumID, fourth.albumID)

        // The artist order keeps each id's records together.
        let order = artistOrder(index)
        let ids = order.map { index.record($0).artistID }
        var seen = Set<UInt32>()
        var previous: UInt32?
        for id in ids {
            if id != previous {
                XCTAssertFalse(seen.contains(id), "artist \(id) split in two runs")
                seen.insert(id)
                previous = id
            }
        }
    }

    // MARK: - text table

    func testTextTableStartsWithNulAndDeduplicates() throws {
        let index = try parsed([
            track("Music/a.flac", artist: "Shared", album: "Same",
                  title: "One", hashValue: 1),
            track("Music/b.flac", artist: "Shared", album: "Same",
                  title: "Two", hashValue: 2),
        ])

        XCTAssertEqual(index.textByte(at: 0), 0,
                       "offset 0 is the empty string's terminator")
        let first = index.record(0)
        let second = index.record(1)
        XCTAssertEqual(first.artistOffset, second.artistOffset)
        XCTAssertEqual(first.albumOffset, second.albumOffset)
        XCTAssertNotEqual(first.titleOffset, second.titleOffset)
        let artist = index.text(at: first.artistOffset)
        XCTAssertEqual(index.textByte(at: Int(first.artistOffset) + artist.utf8.count), 0,
                       "each string is NUL-terminated, not length-prefixed")
    }

    func testAMissingFieldIsOffsetZeroNotASpecialCase() throws {
        let index = try parsed([track("Music/a.flac", title: "Only a title")])
        let record = index.record(0)
        XCTAssertEqual(record.artistOffset, 0)
        XCTAssertEqual(record.albumOffset, 0)
        XCTAssertEqual(index.text(at: 0), "")
    }

    // MARK: - the four orders

    func testArtistOrderIgnoresArticlesAndPutsUnsortedLast() throws {
        let index = try parsed([
            track("Music/a.flac", artist: "The Beatles", album: "Abbey Road",
                  year: 1970, hashValue: 0),
            track("Music/b.flac", artist: "Beatles", album: "Let It Be",
                  year: 1969, hashValue: 1),
            track("Music/c.flac", artist: "A Perfect Circle",
                  album: "Mer de Noms", year: 2000, hashValue: 2),
            track("Music/d.flac", artist: "3 Doors Down",
                  album: "The Better Life", year: 2000, hashValue: 3),
            track("Music/e.flac", hashValue: 4),
            track("Music/f.flac", artist: "Zebra", album: "Zebra",
                  year: 1983, hashValue: 5),
        ])

        // A digit-leading artist is the non-letter bucket and comes first
        // (§6.2); A–Z follow; the article is ignored for sorting, so "A Perfect
        // Circle" is under P and "The Beatles" under B; the artist group is one
        // run ordered by release year; Unsorted is last.
        XCTAssertEqual(artistOrder(index), [3, 1, 0, 2, 5, 4])
        XCTAssertEqual(index.record(4).flags & DenPodIndexWriter.flagUnsorted,
                       DenPodIndexWriter.flagUnsorted)
    }

    func testAlbumOrderIsArtistThenYearThenDiscThenTrack() throws {
        let index = try parsed([
            track("Music/letitbe.flac", artist: "The Beatles",
                  album: "Let It Be", number: 1, disc: 1, year: 1970,
                  hashValue: 0),
            track("Music/abbey-disc2.flac", artist: "The Beatles",
                  album: "Abbey Road", number: 5, disc: 2, year: 1969,
                  hashValue: 1),
            track("Music/abbey-disc1.flac", artist: "The Beatles",
                  album: "Abbey Road", number: 1, disc: 1, year: 1969,
                  hashValue: 2),
            track("Music/mer.flac", artist: "A Perfect Circle",
                  album: "Mer de Noms", number: 1, disc: 1, year: 2000,
                  hashValue: 3),
        ])

        // Beatles first (artist "beatles" < "perfect circle"), then by year:
        // Abbey Road (1969) as one album, disc 1 before disc 2, then Let It Be
        // (1970), then A Perfect Circle.
        let album = (0..<index.records).map { Int(index.order(1, $0)) }
        XCTAssertEqual(album, [2, 1, 0, 3])
        XCTAssertEqual(index.record(2).albumID, index.record(1).albumID,
                       "a multi-disc album is one album")
    }

    func testTitleAndPathOrdersAreCaseInsensitiveAndUnsortedLast() throws {
        let index = try parsed([
            track("Music/b.flac", title: "banana", hashValue: 0),
            track("Music/A.flac", title: "Apple", hashValue: 1),
            track("Music/c.flac", title: "cherry", hashValue: 2),
            track("Music/z.flac", hashValue: 3),
        ])

        let title = (0..<index.records).map { Int(index.order(2, $0)) }
        XCTAssertEqual(title, [1, 0, 2, 3])

        let path = (0..<index.records).map { Int(index.order(3, $0)) }
        XCTAssertEqual(path, [1, 0, 2, 3], "A before b, and Unsorted last")
    }

    // MARK: - canonical (NFD) sort keys and path text

    /// Sort keys are the decomposed form, case-folded: "Émile" sorts by its
    /// base letter E in every spelling a tagger wrote, composed or not.
    func testCanonicalSortKeysAreDecomposedAndFolded() {
        let decomposed = "E\u{301}mile"
        XCTAssertEqual(Array(DenPodIndexWriter.canonicalSortKey("Émile").utf8),
                       Array(decomposed.lowercased().utf8))
        XCTAssertEqual(DenPodIndexWriter.canonicalSortKey("Émile"),
                       DenPodIndexWriter.canonicalSortKey("E\u{301}mile"))
        XCTAssertEqual(DenPodIndexWriter.albumSortKey("Über"),
                       "u\u{308}ber")
        XCTAssertEqual(DenPodIndexWriter.titleSortKey("Été"),
                       "e\u{301}te\u{301}")
        XCTAssertEqual(DenPodIndexWriter.artistSortKey("Émile"),
                       DenPodIndexWriter.canonicalSortKey("Émile"))
    }

    /// An accented artist is bucketed by its decomposed base letter:
    /// "Émile" lands in E (bucket 4), before Z, instead of after the
    /// alphabet as its composed UTF-8 bytes would put it.
    func testAccentedArtistBucketsByDecomposedBaseLetter() throws {
        let index = try parsed([
            track("Music/1.flac", artist: "Zebra", hashValue: 1),
            track("Music/2.flac", artist: "Émile", hashValue: 2),
        ])
        XCTAssertEqual(artistOrder(index), [1, 0],
                       "Émile (E) comes before Zebra in the artist order")
        let anchor = index.anchor(4) // E
        XCTAssertEqual(anchor.first, 0)
        XCTAssertEqual(anchor.count, 1)
    }

    /// The path text stored for a record is NFD — the bytes HFS+ holds on
    /// the volume — while the display texts (artist, album, title) are
    /// stored exactly as the tags state them. Compared byte for byte,
    /// because Swift's `==` treats the two spellings as one string.
    func testPathTextIsDecomposedWhileDisplayTextIsPreserved() throws {
        let path = "Music/Björk/Jóga.flac"
        let index = try parsed([
            track(path, artist: "Björk", album: "Jóga", title: "Jóga",
                  hashValue: 7),
        ])
        let record = index.record(0)
        XCTAssertEqual(Array(index.text(at: record.pathOffset).utf8),
                       Array(path.decomposedStringWithCanonicalMapping.utf8))
        XCTAssertEqual(Array(index.text(at: record.artistOffset).utf8),
                       Array("Björk".utf8))
        XCTAssertEqual(Array(index.text(at: record.titleOffset).utf8),
                       Array("Jóga".utf8))
    }

    func testEveryOrderIsAPermutationOfTheRecords() throws {
        let tracks = (0..<9).map { index in
            track("Music/\(index).flac",
                  artist: index.isMultiple(of: 2) ? "Artist A" : "Artist B",
                  album: "Album \(index % 3)",
                  title: "Title \(8 - index)",
                  year: UInt16(2000 + index % 3),
                  hashValue: index)
        }
        let index = try parsed(tracks)
        for order in 0..<4 {
            let values = (0..<index.records).map { Int(index.order(order, $0)) }
            XCTAssertEqual(Set(values).count, index.records, "order \(order)")
            XCTAssertEqual(values.sorted(), Array(0..<index.records),
                           "order \(order)")
        }
    }

    // MARK: - anchors

    func testAnchorsPartitionTheArtistOrderFromAToZ() throws {
        let index = try parsed([
            track("Music/1.flac", artist: "3 Doors Down", hashValue: 1),
            track("Music/2.flac", artist: "Aardvark", hashValue: 2),
            track("Music/3.flac", artist: "The Beatles", hashValue: 3),
            track("Music/4.flac", artist: "The Beatles", hashValue: 4),
            track("Music/5.flac", artist: "Zebra", hashValue: 5),
            track("Music/6.flac", hashValue: 6),
        ])

        XCTAssertEqual(index.record(5).flags & DenPodIndexWriter.flagUnsorted,
                       DenPodIndexWriter.flagUnsorted)

        // The non-letter bucket leads (a digit sorts above the A), A–Z follow,
        // and Unsorted is after every anchored run.
        let nonLetter = index.anchor(26)
        XCTAssertEqual(nonLetter.first, 0)
        XCTAssertEqual(nonLetter.count, 1)

        XCTAssertEqual(index.anchor(0).first, 1)
        XCTAssertEqual(index.anchor(0).count, 1)
        XCTAssertEqual(index.anchor(1).first, 2, "B follows A")
        XCTAssertEqual(index.anchor(1).count, 2)
        XCTAssertEqual(index.anchor(25).first, 4, "Z follows the empty letters")
        XCTAssertEqual(index.anchor(25).count, 1)

        // Empty buckets are present, contiguous and zero-length.
        for letter in 2..<25 {
            XCTAssertEqual(index.anchor(letter).count, 0, "letter \(letter)")
            XCTAssertEqual(index.anchor(letter).first, 4, "letter \(letter)")
        }

        // A–Z never go backwards, which `den_index_open` enforces.
        var previous: UInt32 = 0
        for letter in 0..<26 {
            let anchor = index.anchor(letter)
            XCTAssertGreaterThanOrEqual(anchor.first, previous, "letter \(letter)")
            previous = anchor.first
        }

        // The anchored runs end exactly where Unsorted begins.
        let anchored = (0..<27).reduce(UInt32(0)) { $0 + index.anchor($1).count }
        XCTAssertEqual(Int(anchored), index.records - 1)
        let lastRun = index.anchor(25)
        XCTAssertEqual(Int(lastRun.first + lastRun.count), index.records - 1)
    }

    func testAnchorsAreMonotonicAndCoverEverySortedRecord() throws {
        let tracks = (0..<40).map { index in
            let letter = String(UnicodeScalar(UInt8(65 + index % 26)))
            return track("Music/\(index).flac",
                         artist: "\(letter)rtist \(index)",
                         album: "Album \(index % 5)",
                         title: "Title \(index)",
                         hashValue: index)
        }
        let index = try parsed(tracks)

        // The anchors are contiguous in the artist order the device walks:
        // bucket 26 first, then A–Z. The skipped letters are empty buckets, and
        // an empty bucket's first is the next run's start.
        var expectedFirst: UInt32 = 0
        var total: UInt32 = 0
        for bucket in [26] + Array(0...25) {
            let anchor = index.anchor(bucket)
            XCTAssertEqual(anchor.first, expectedFirst,
                           "bucket \(bucket) does not follow its predecessor")
            expectedFirst += anchor.count
            total += anchor.count
        }
        XCTAssertEqual(total, UInt32(index.records))
        XCTAssertEqual(index.anchor(26).first, 0)
        XCTAssertEqual(index.anchor(26).count, 0,
                       "no non-letter artist here")
    }

    // MARK: - empty library

    func testEmptyLibraryIsStillAValidIndex() throws {
        let index = try parsed([])

        XCTAssertEqual(index.magic, 0x5849_4E44)
        XCTAssertEqual(index.records, 0)
        XCTAssertEqual(index.recordsBytes, 0)
        XCTAssertEqual(index.ordersBytes, 0)
        XCTAssertEqual(index.anchorsBytes, 27 * 8)
        XCTAssertEqual(index.textBytes, 1, "the table is just the empty string")
        XCTAssertEqual(index.textByte(at: 0), 0)

        for letter in 0..<27 {
            XCTAssertEqual(index.anchor(letter).first, 0, "letter \(letter)")
            XCTAssertEqual(index.anchor(letter).count, 0, "letter \(letter)")
        }
        XCTAssertEqual(index.data.count, index.seekDataOffset)
        // Contract A on an empty library: the flag is set and every v1.1
        // region is empty at the one shared page-aligned offset.
        XCTAssertEqual(index.flags, DenPodIndexWriter.headerFlagDirs)
        XCTAssertEqual(index.artistCount, 0)
        XCTAssertEqual(index.albumCount, 0)
        XCTAssertEqual(index.artistDirBytes, 0)
        XCTAssertEqual(index.albumDirBytes, 0)
        XCTAssertEqual(index.artistAlbumsBytes, 0)
        XCTAssertEqual(index.hashIndexBytes, 0)
        XCTAssertEqual(index.artistDirOffset % 4096, 0)
        XCTAssertEqual(index.hashIndexOffset, index.seekDataOffset)
    }

    // MARK: - writing and reading back

    func testWriteIsAtomicAndReadsBack() throws {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodIndexTests-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }

        let url = directory.appendingPathComponent(DenPodIndexWriter.fileName)
        let tracks = [
            track("Music/a.flac", artist: "Artist", album: "Album",
                  title: "One", hashValue: 1),
            track("Music/b.flac", artist: "Artist", album: "Album",
                  title: "Two", hashValue: 2),
        ]

        let summary = try DenPodIndexWriter.write(tracks, to: url)
        XCTAssertEqual(summary.records, 2)
        let attributes = try FileManager.default.attributesOfItem(atPath: url.path)
        XCTAssertEqual((attributes[.size] as? NSNumber)?.intValue, summary.bytes)

        let written = try Data(contentsOf: url)
        XCTAssertEqual(Parsed(data: written).magic, 0x5849_4E44)

        let readBack = try DenPodIndexWriter.readTracks(at: url)
        XCTAssertEqual(readBack.map(\.path), ["Music/a.flac", "Music/b.flac"])
        XCTAssertEqual(readBack.map(\.title), ["One", "Two"])
        XCTAssertEqual(readBack[0].contentHashLow, tracks[0].contentHashLow)
        XCTAssertEqual(readBack[1].contentHashLow, tracks[1].contentHashLow)

        // A second write replaces the first one rather than appending to it.
        let second = try DenPodIndexWriter.write([tracks[0]], to: url)
        XCTAssertEqual(second.records, 1)
        XCTAssertEqual(try DenPodIndexWriter.readTracks(at: url).count, 1)
        let leftovers = try FileManager.default.contentsOfDirectory(atPath: directory.path)
            .filter { $0.hasSuffix(".tmp") }
        XCTAssertTrue(leftovers.isEmpty, "the temporary file is gone: \(leftovers)")
    }

    func testReadRefusesSomethingThatIsNotAnIndex() throws {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodIndexTests-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }

        let url = directory.appendingPathComponent("not-an-index")
        try Data(repeating: 0xAA, count: 1024).write(to: url)
        XCTAssertThrowsError(try DenPodIndexWriter.readTracks(at: url))
    }

    func testReadTracksRefusesOverflowingHeaderOffsetsWithoutTrapping() throws {
        let base = try DenPodIndexWriter.encode([])
        let fields = [24, 32, 56, 64, 80, 88, 112, 120]

        for offset in fields {
            var corrupted = base
            corrupted.replaceSubrange(offset..<(offset + 8),
                                      with: [UInt8](repeating: 0xFF, count: 8))
            XCTAssertThrowsError(try DenPodIndexWriter.readTracks(from: corrupted)) { error in
                guard case DenPodIndexWriter.IndexError.inconsistentHeader = error else {
                    XCTFail("expected inconsistentHeader for offset \(offset), got \(error)")
                    return
                }
            }
        }

        // Near-Int.max offset paired with valid length must throw instead of trapping on +.
        var sumOverflow = base
        let nearMax = UInt64(Int.max) - 8
        let nearMaxBytes = withUnsafeBytes(of: nearMax.littleEndian) { Array($0) }
        sumOverflow.replaceSubrange(32..<40, with: nearMaxBytes)
        let textLenBytes = withUnsafeBytes(of: UInt64(16).littleEndian) { Array($0) }
        sumOverflow.replaceSubrange(88..<96, with: textLenBytes)
        XCTAssertThrowsError(try DenPodIndexWriter.readTracks(from: sumOverflow)) { error in
            guard case DenPodIndexWriter.IndexError.inconsistentHeader = error else {
                XCTFail("expected inconsistentHeader on sum overflow, got \(error)")
                return
            }
        }
    }

    func testClampingKeepsTheFormatWidths() throws {
        let long = DenPodIndexTrack(contentHash: hash(1),
                                    path: "Music/a.flac",
                                    lengthBytes: UInt64(UInt32.max) + 10,
                                    durationMilliseconds: UInt64(UInt32.max) + 10,
                                    bitrateKilobits: 4000)
        let index = try parsed([long])
        XCTAssertEqual(index.record(0).lengthBytes, UInt32.max)
        XCTAssertEqual(index.record(0).durationMilliseconds, UInt32.max)
        XCTAssertEqual(index.record(0).bitrate, 255)
    }

    // MARK: - track and disc numbers, from the file's own tags
    //
    // The record's two number fields are extracted from the container's own tag
    // rather than from AVFoundation's common metadata, which has no key for any
    // of them. Each fixture below is the smallest legal file of its kind, built
    // byte by byte so the offsets under test are the format's, not a helper's.

    private func id3v2(_ major: UInt8,
                       frames: [(id: String, text: String)]) -> Data {
        var body: [UInt8] = []
        for frame in frames {
            let payload = [UInt8(3)] + Array(frame.text.utf8)   // UTF-8 text
            if major == 2 {
                body += Array(frame.id.utf8)
                body += [UInt8((payload.count >> 16) & 0xFF),
                         UInt8((payload.count >> 8) & 0xFF),
                         UInt8(payload.count & 0xFF)]
            } else {
                body += Array(frame.id.utf8)
                if major == 4 {
                    body += syncsafeBytes(payload.count)
                } else {
                    body += [UInt8((payload.count >> 24) & 0xFF),
                             UInt8((payload.count >> 16) & 0xFF),
                             UInt8((payload.count >> 8) & 0xFF),
                             UInt8(payload.count & 0xFF)]
                }
                body += [0, 0]                                   // frame flags
            }
            body += payload
        }
        let header: [UInt8] = [0x49, 0x44, 0x33, major, 0, 0]
            + syncsafeBytes(body.count)
        return Data(header + body)
    }

    private func syncsafeBytes(_ value: Int) -> [UInt8] {
        [UInt8((value >> 21) & 0x7F), UInt8((value >> 14) & 0x7F),
         UInt8((value >> 7) & 0x7F), UInt8(value & 0x7F)]
    }

    private func flac(comments: [String]) -> Data {
        var file: [UInt8] = Array("fLaC".utf8)
        // One STREAMINFO block (type 0, 34 bytes), then the comment block last.
        file += [0x00, 0x00, 0x00, 34]
        file += [UInt8](repeating: 0, count: 34)

        var comment: [UInt8] = []
        let vendor = Array("DenPodTests".utf8)
        comment += [UInt8(vendor.count & 0xFF),
                    UInt8((vendor.count >> 8) & 0xFF), 0, 0]
        comment += vendor
        comment += [UInt8(comments.count & 0xFF),
                    UInt8((comments.count >> 8) & 0xFF), 0, 0]
        for entry in comments {
            let bytes = Array(entry.utf8)
            comment += [UInt8(bytes.count & 0xFF),
                        UInt8((bytes.count >> 8) & 0xFF), 0, 0]
            comment += bytes
        }
        file += [0x80 | 0x04,                                  // last, type 4
                 UInt8((comment.count >> 16) & 0xFF),
                 UInt8((comment.count >> 8) & 0xFF),
                 UInt8(comment.count & 0xFF)]
        file += comment
        return Data(file)
    }

    private func atom(_ type: String, _ body: [UInt8]) -> [UInt8] {
        let size = body.count + 8
        return [UInt8((size >> 24) & 0xFF), UInt8((size >> 16) & 0xFF),
                UInt8((size >> 8) & 0xFF), UInt8(size & 0xFF)]
            + Array(type.utf8) + body
    }

    private func mp4(track: UInt16?, disc: UInt16?,
                     asText: Bool = false) -> Data {
        func binaryItem(_ number: UInt16) -> [UInt8] {
            atom("data", [0, 0, 0, 0, 0, 0, 0, 0,
                          0, 0,
                          UInt8((number >> 8) & 0xFF), UInt8(number & 0xFF),
                          0, 0, 0, 0])
        }
        func textItem(_ text: String) -> [UInt8] {
            atom("data", [0, 0, 0, 1, 0, 0, 0, 0] + Array(text.utf8))
        }

        var ilst: [UInt8] = []
        if let track {
            ilst += atom("trkn", asText ? textItem("\(track)/12")
                                        : binaryItem(track))
        }
        if let disc {
            ilst += atom("disk", asText ? textItem("\(disc)/2")
                                        : binaryItem(disc))
        }
        let meta = atom("meta", [0, 0, 0, 0] + atom("ilst", ilst))
        let moov = atom("moov", atom("udta", meta))
        let ftyp = atom("ftyp", Array("M4A ".utf8) + [0, 0, 0, 0]
                                 + Array("M4A ".utf8))
        return Data(ftyp + moov)
    }

    func testTrackAndDiscComeFromID3v23() {
        let data = id3v2(3, frames: [("TRCK", "3/12"), ("TPOS", "2/2")])
        let numbers = DenPodIndexWriter.numbers(in: data)
        XCTAssertEqual(numbers.track, 3, "\"3/12\" is track 3")
        XCTAssertEqual(numbers.disc, 2)
    }

    func testTrackAndDiscComeFromID3v24AndUTF16() {
        var body: [UInt8] = [1, 0xFF, 0xFE]            // UTF-16 LE with BOM
        for unit in "07".utf16 { body += [UInt8(unit & 0xFF), UInt8(unit >> 8)] }
        let frame: [UInt8] = Array("TRCK".utf8)
            + syncsafeBytes(body.count) + [0, 0] + body
        let tag: [UInt8] = [0x49, 0x44, 0x33, 4, 0, 0]
            + syncsafeBytes(frame.count)
        let data = Data(tag + frame)
        XCTAssertEqual(DenPodIndexWriter.numbers(in: data).track, 7)
        XCTAssertEqual(DenPodIndexWriter.numbers(in: data).disc, 0)
    }

    func testTrackNumberComesFromID3v22() {
        let data = id3v2(2, frames: [("TRK", "5"), ("TPA", "1")])
        let numbers = DenPodIndexWriter.numbers(in: data)
        XCTAssertEqual(numbers.track, 5)
        XCTAssertEqual(numbers.disc, 1)
    }

    func testTrackAndDiscComeFromFLACVorbisComments() {
        let data = flac(comments: ["ARTIST=Someone", "TRACKNUMBER=9",
                                   "DISCNUMBER=2", "TITLE=Something"])
        let numbers = DenPodIndexWriter.numbers(in: data)
        XCTAssertEqual(numbers.track, 9)
        XCTAssertEqual(numbers.disc, 2)
    }

    func testTrackAndDiscComeFromTheMP4BinaryTuple() {
        let numbers = DenPodIndexWriter.numbers(in: mp4(track: 4, disc: 2))
        XCTAssertEqual(numbers.track, 4)
        XCTAssertEqual(numbers.disc, 2)
    }

    func testTrackAndDiscComeFromAnMP4StringTuple() {
        let numbers = DenPodIndexWriter.numbers(in: mp4(track: 4, disc: 1,
                                                       asText: true))
        XCTAssertEqual(numbers.track, 4, "\"4/12\" is track 4")
        XCTAssertEqual(numbers.disc, 1)
    }

    func testTagTextParsingTakesTheNumberBeforeTheSeparator() {
        let cases: [(String, UInt16)] = [
            ("3/12", 3), ("07", 7), (" 3 ", 3), ("0", 0), ("", 0),
            ("abc", 0), ("12/3", 12), ("65535", 65_535), ("65536", 0),
            ("3 of 12", 3),
        ]
        for (text, expected) in cases {
            XCTAssertEqual(DenPodIndexWriter.number(fromTagText: text), expected,
                           "\(text.debugDescription)")
        }
    }

    func testAFileWithoutTheTagsCarriesZeroAndNeverAGuess() {
        XCTAssertEqual(DenPodIndexWriter.numbers(in: Data()), .none)
        XCTAssertEqual(DenPodIndexWriter.numbers(in: Data(repeating: 0xAA,
                                                          count: 64)), .none)
        XCTAssertEqual(DenPodIndexWriter.numbers(in: flac(comments: [])), .none)
        XCTAssertEqual(DenPodIndexWriter.numbers(in: mp4(track: nil, disc: nil)), .none)
        XCTAssertEqual(DenPodIndexWriter.numbers(in: id3v2(3, frames: [])), .none)
    }

    func testTheContainerIsRecognisedByItsMagicNotItsExtension() throws {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodTagTests-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }

        // A file named `.flac` whose bytes are an MP3 tag: the magic decides.
        let misnamed = directory.appendingPathComponent("taged.flac")
        try id3v2(3, frames: [("TRCK", "11/13")]).write(to: misnamed)
        let numbers = DenPodIndexWriter.numbers(at: misnamed)
        XCTAssertEqual(numbers.track, 11)
        XCTAssertEqual(numbers.disc, 0)
    }

    // MARK: - the album artist, from the file's own tags

    /// The album artist is container-specific like the numbers (ID3 `TPE2`,
    /// MP4 `aART`, Vorbis `ALBUMARTIST`); AVFoundation's common-key
    /// vocabulary has no key for it.
    func testAlbumArtistComesFromID3TPE2() {
        XCTAssertEqual(
            DenPodIndexWriter.albumArtist(
                in: id3v2(3, frames: [("TPE1", "Track Artist"),
                                      ("TPE2", "Album Artist")])),
            "Album Artist")
        XCTAssertEqual(
            DenPodIndexWriter.albumArtist(
                in: id3v2(2, frames: [("TP2", "Old Album Artist")])),
            "Old Album Artist")
        XCTAssertEqual(
            DenPodIndexWriter.albumArtist(
                in: id3v2(3, frames: [("TPE1", "Track Artist")])),
            "")
    }

    func testAlbumArtistComesFromFLACVorbisComment() {
        XCTAssertEqual(
            DenPodIndexWriter.albumArtist(
                in: flac(comments: ["ARTIST=Track Artist",
                                    "ALBUMARTIST=Album Artist"])),
            "Album Artist")
        XCTAssertEqual(
            DenPodIndexWriter.albumArtist(
                in: flac(comments: ["albumartist=lower case key"])),
            "lower case key")
        XCTAssertEqual(
            DenPodIndexWriter.albumArtist(
                in: flac(comments: ["ARTIST=Track Artist"])),
            "")
    }

    func testAlbumArtistComesFromMP4AARTAtom() {
        func mp4(albumArtist: String?) -> Data {
            var ilst: [UInt8] = []
            if let albumArtist {
                ilst += atom("aART", atom("data", [0, 0, 0, 1, 0, 0, 0, 0]
                                          + Array(albumArtist.utf8)))
            }
            let meta = atom("meta", [0, 0, 0, 0] + atom("ilst", ilst))
            let moov = atom("moov", atom("udta", meta))
            let ftyp = atom("ftyp", Array("M4A ".utf8) + [0, 0, 0, 0]
                                     + Array("M4A ".utf8))
            return Data(ftyp + moov)
        }

        XCTAssertEqual(DenPodIndexWriter.albumArtist(in: mp4(albumArtist: "Album Artist")),
                       "Album Artist")
        XCTAssertEqual(DenPodIndexWriter.albumArtist(in: mp4(albumArtist: nil)), "")
        XCTAssertEqual(DenPodIndexWriter.albumArtist(in: Data()), "")
        XCTAssertEqual(DenPodIndexWriter.albumArtist(in: flac(comments: [])), "")
    }

    // MARK: - NUL-separated tag values (COMP-10)

    /// ID3 multi-value frames separate values with NUL: the album artist
    /// must come back joined with ", ", with no 0x00 surviving.
    func testNULSeparatedID3AlbumArtistIsJoined() {
        let data = id3v2(3, frames: [("TPE2", "Alpha\u{0}Beta\u{0}")])
        XCTAssertEqual(DenPodIndexWriter.albumArtist(in: data), "Alpha, Beta")
        let spaced = id3v2(3, frames: [("TPE2", " Alpha \u{0} Beta\u{0}\u{0}")])
        XCTAssertEqual(DenPodIndexWriter.albumArtist(in: spaced), "Alpha, Beta")
    }

    /// A hand-built record carrying NULs loses them at the boundary, and a
    /// written index read back carries no NUL in its text fields.
    func testIndexTrackStripsEmbeddedNULs() throws {
        let hash = ContentHash(String(repeating: "cd", count: 32))!
        let track = DenPodIndexTrack(contentHash: hash, path: "Music/a\u{0}b.flac",
                                     artist: "A\u{0}B", album: "X\u{0}",
                                     title: "\u{0}Title", lengthBytes: 10,
                                     format: .flac)
        XCTAssertEqual(track.artist, "AB")
        XCTAssertEqual(track.album, "X")
        XCTAssertEqual(track.title, "Title")
        XCTAssertEqual(track.path, "Music/ab.flac")

        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodNul-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let url = dir.appendingPathComponent(DenPodIndexWriter.fileName)
        _ = try DenPodIndexWriter.write([track], to: url)
        let readBack = try DenPodIndexWriter.readTracks(at: url)
        XCTAssertEqual(readBack.first?.artist, "AB")
        XCTAssertFalse(readBack.first?.artist.contains("\u{0}") ?? true)
    }

    // MARK: - pre-replace verification (COMP-08)

    /// `verifyWrittenIndex` accepts a file `write` produced, and refuses a
    /// truncated one and a wrong-magic one — the refusal `write` runs on
    /// its temporary file BEFORE replacing the previous index.
    func testVerifyWrittenIndexAcceptsGoodAndRefusesBadFiles() throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodVerify-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let url = dir.appendingPathComponent(DenPodIndexWriter.fileName)
        let hash = ContentHash(String(repeating: "ab", count: 32))!
        let summary = try DenPodIndexWriter.write(
            [DenPodIndexTrack(contentHash: hash, path: "Music/a.flac",
                              artist: "A", title: "T", lengthBytes: 1,
                              format: .flac)], to: url)
        XCTAssertNoThrow(try DenPodIndexWriter.verifyWrittenIndex(
            at: url, expectedBytes: summary.bytes))

        let truncated = dir.appendingPathComponent("truncated.bin")
        try Data("DNIX".utf8).write(to: truncated)
        XCTAssertThrowsError(try DenPodIndexWriter.verifyWrittenIndex(
            at: truncated, expectedBytes: summary.bytes)) { error in
            guard case DenPodIndexWriter.IndexError.verificationFailed = error
            else { XCTFail("expected verificationFailed, got \(error)"); return }
        }

        let wrongMagic = dir.appendingPathComponent("wrong.bin")
        var bytes = try Data(contentsOf: url)
        bytes[0] = 0x58
        try bytes.write(to: wrongMagic)
        XCTAssertThrowsError(try DenPodIndexWriter.verifyWrittenIndex(
            at: wrongMagic, expectedBytes: summary.bytes)) { error in
            guard case DenPodIndexWriter.IndexError.verificationFailed = error
            else { XCTFail("expected verificationFailed, got \(error)"); return }
        }
        XCTAssertThrowsError(try DenPodIndexWriter.verifyWrittenIndex(
            at: url, expectedBytes: summary.bytes + 64))
    }
}
