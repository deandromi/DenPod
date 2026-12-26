// DenPod companion tests — regression coverage for the index writer split and
// optimization pass.
//
// The golden digest pins byte-for-byte output for a fixture that exercises
// large multi-disc albums, Unicode/NFD names, repeated artist/album strings,
// every format byte and the `Unknown//Unsorted` tail. The parsed order checks
// spell out what each of the four precomputed orders must contain.

import XCTest
@testable import DenPodCompanion

final class DenPodIndexWriterRegressionTests: XCTestCase {

    // MARK: - fixture

    private func fixture() -> [DenPodIndexTrack] {
        var tracks: [DenPodIndexTrack] = []
        let artists = ["The Beatles", "Beatles", "Émile", "Zebra",
                       "3 Doors Down", "Björk", "A Perfect Circle"]
        let albums = ["Abbey Road", "Let It Be", "Café", "Jóga",
                      "Mer de Noms", "Lessons in Failure"]
        let formats: [AudioFormat] = [.flac, .alac, .mp3, .wav, .aiff, .aacLC, .unknown]
        for albumIndex in 0..<8 {
            let artist = artists[albumIndex % artists.count]
            let album = albums[albumIndex % albums.count]
            let year = UInt16(1990 + albumIndex)
            for trackInAlbum in 0..<50 {
                let i = albumIndex * 50 + trackInAlbum
                let disc = UInt16(trackInAlbum / 20 + 1)
                let number = UInt16(trackInAlbum % 20 + 1)
                let title: String
                if trackInAlbum == 0 {
                    title = "Été"
                } else if trackInAlbum == 19 {
                    title = "E\u{301}te\u{301}"
                } else {
                    title = "Track \(number)"
                }
                let path = "Music/\(artist)/\(album)/\(disc)-"
                    + String(format: "%02d", number) + " \(title).flac"
                let hash = ContentHash(
                    String(format: "%064x", (i + 1) * 2_654_435_761))!
                tracks.append(DenPodIndexTrack(
                    contentHash: hash,
                    path: path,
                    artist: artist,
                    album: album,
                    title: title,
                    lengthBytes: UInt64(1_000_000 + i * 137),
                    durationMilliseconds: UInt64(180_000 + i * 17),
                    track: number,
                    disc: disc,
                    year: year,
                    format: formats[i % formats.count],
                    bitrateKilobits: UInt16(128 + (i % 5) * 64)))
            }
        }
        for extra in 0..<4 {
            let i = 400 + extra
            let hash = ContentHash(
                String(format: "%064x", (i + 1) * 2_654_435_761))!
            tracks.append(DenPodIndexTrack(
                contentHash: hash,
                path: "Unknown//Unsorted/extra-\(extra).flac",
                artist: extra == 1 ? "   " : "",
                album: extra == 2 ? " \n " : "",
                title: "",
                lengthBytes: UInt64(900_000 + extra),
                durationMilliseconds: UInt64(100_000 + extra),
                track: 0, disc: 0, year: UInt16(2000 + extra),
                format: .flac,
                bitrateKilobits: 320))
        }
        return tracks
    }

    // MARK: - byte parsing helpers

    private struct Encoded {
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

        var records: Int { Int(u32(20)) }
        var recordsOffset: Int { Int(u64(24)) }
        var ordersOffset: Int { Int(u64(40)) }
        var artistDirOffset: Int { Int(u64(168)) }
        var albumDirOffset: Int { Int(u64(184)) }
        var hashIndexOffset: Int { Int(u64(216)) }
        var hashIndexBytes: UInt64 { u64(224) }

        func order(_ order: Int, _ position: Int) -> Int {
            Int(u32(ordersOffset + order * records * 4 + position * 4))
        }

        func orderValues(_ order: Int) -> [Int] {
            (0..<records).map { self.order(order, $0) }
        }

        func recordArtistOffset(_ number: Int) -> UInt32 {
            u32(recordsOffset + number * DenPodIndexWriter.recordBytes + 12)
        }

        func recordAlbumOffset(_ number: Int) -> UInt32 {
            u32(recordsOffset + number * DenPodIndexWriter.recordBytes + 16)
        }

        func artistDirEntry(_ index: Int) -> (first: UInt32, tracks: UInt32,
                                              artistID: UInt32,
                                              firstRecord: UInt32) {
            let at = artistDirOffset + index * DenPodIndexWriter.artistDirEntryBytes
            return (u32(at), u32(at + 4), u32(at + 8), u32(at + 12))
        }

        func albumDirEntry(_ index: Int) -> (first: UInt32, tracks: UInt32,
                                             albumID: UInt32, artistID: UInt32,
                                             firstRecord: UInt32) {
            let at = albumDirOffset + index * DenPodIndexWriter.albumDirEntryBytes
            return (u32(at), u32(at + 4), u32(at + 8), u32(at + 12), u32(at + 16))
        }
    }

    // MARK: - golden bytes and roundtrip

    func testEncodeIsByteIdenticalAndReadTracksRoundTripsOrders() throws {
        let tracks = fixture()
        let data = try DenPodIndexWriter.encode(tracks)
        let index = Encoded(data: data)

        XCTAssertEqual(index.records, 404)
        XCTAssertEqual(data.count, 84_288)
        XCTAssertEqual(ContentHash.of(data: data).hex,
                       "f52ca649c564db42c3b3afc9476b2ea4e7a911a909d48bb8a820bd61a5126c44",
                       "encoded bytes must stay byte-for-byte identical")
        XCTAssertEqual(try DenPodIndexWriter.decodedV11Header(from: data).artistCount, 7)
        XCTAssertEqual(try DenPodIndexWriter.decodedV11Header(from: data).albumCount, 12)

        // Every record reads back with the same facts (the stored hash has only
        // its low eight digest bytes, which is what contentHashLow exposes).
        let decoded = try DenPodIndexWriter.readTracks(from: data)
        XCTAssertEqual(decoded.count, tracks.count)
        for (number, (expected, actual)) in zip(tracks, decoded).enumerated() {
            XCTAssertEqual(actual.contentHashLow, expected.contentHashLow,
                           "record \(number) hash")
            XCTAssertEqual(actual.path, expected.path, "record \(number) path")
            XCTAssertEqual(actual.artist, expected.artist, "record \(number) artist")
            XCTAssertEqual(actual.album, expected.album, "record \(number) album")
            XCTAssertEqual(actual.title, expected.title, "record \(number) title")
            XCTAssertEqual(actual.lengthBytes, expected.lengthBytes)
            XCTAssertEqual(actual.durationMilliseconds, expected.durationMilliseconds)
            XCTAssertEqual(actual.track, expected.track)
            XCTAssertEqual(actual.disc, expected.disc)
            XCTAssertEqual(actual.year, expected.year)
            XCTAssertEqual(actual.format, expected.format)
            XCTAssertEqual(actual.bitrateKilobits, expected.bitrateKilobits)
        }

        // All four orders are permutations.
        for order in 0..<4 {
            let values = index.orderValues(order)
            XCTAssertEqual(Set(values).count, index.records, "order \(order)")
        }

        // Album order: eight 50-track multi-disc albums in artist/year/name
        // order, each group contiguous and internally sorted by disc then track,
        // followed by the four unsorted records.
        let albumGroupBases = [200, 0, 50, 350, 250, 100, 300, 150]
        var expectedAlbumOrder: [Int] = []
        for base in albumGroupBases {
            expectedAlbumOrder.append(contentsOf: base..<(base + 50))
        }
        expectedAlbumOrder.append(contentsOf: 400..<404)
        XCTAssertEqual(index.orderValues(1), expectedAlbumOrder)

        let albumDir = (0..<Int(index.u32(132))).map(index.albumDirEntry)
        XCTAssertEqual(albumDir.map { Int($0.tracks) },
                       [50, 50, 50, 50, 50, 50, 50, 50, 1, 1, 1, 1])

        // Artist order: digit-leading bucket first, then B, E, P, Z, with the
        // Unicode artist grouped by its decomposed base letter and unsorted last.
        var expectedArtistOrder: [Int] = []
        for range in [200..<250, 50..<100, 0..<50, 350..<400,
                      250..<300, 100..<150, 300..<350, 150..<200] {
            expectedArtistOrder.append(contentsOf: range)
        }
        expectedArtistOrder.append(contentsOf: 400..<404)
        XCTAssertEqual(index.orderValues(0), expectedArtistOrder)

        let artistDir = (0..<Int(index.u32(128))).map(index.artistDirEntry)
        XCTAssertEqual(artistDir.map { Int($0.tracks) },
                       [50, 150, 50, 50, 50, 50, 4])

        // Unsorted records trail title and path orders too.
        XCTAssertEqual(Array(index.orderValues(2).suffix(4)), [400, 401, 402, 403])
        XCTAssertEqual(Array(index.orderValues(3).suffix(4)), [400, 401, 402, 403])

        // Text-table deduplication: repeated artists and repeated album names
        // across different artists resolve to one offset.
        XCTAssertEqual(index.recordArtistOffset(0), index.recordArtistOffset(49))
        XCTAssertEqual(index.recordAlbumOffset(0), index.recordAlbumOffset(300),
                       "two artists' same-titled albums share the album text")
    }

    // MARK: - hash cache and hash index

    private func variedHash(_ seed: Int) -> (hash: ContentHash, low: UInt64) {
        var bytes: [UInt8] = []
        bytes.reserveCapacity(32)
        for position in 0..<32 {
            bytes.append(UInt8((seed * 37 + position * 11) & 0xFF))
        }
        let hex = bytes.map { String(format: "%02x", $0) }.joined()
        var low: UInt64 = 0
        for index in 0..<8 {
            low |= UInt64(bytes[index]) << (8 * UInt64(index))
        }
        return (ContentHash(hex)!, low)
    }

    func testContentHashLowAndHashIndexSortWithDistinctLeadingBytes() throws {
        let seeds = [3, 1, 2, 1, 9, 4, 0, 7, 2, 5]
        var tracks: [DenPodIndexTrack] = []
        var lows: [UInt64] = []
        for (index, seed) in seeds.enumerated() {
            let (hash, low) = variedHash(seed)
            lows.append(low)
            let track = DenPodIndexTrack(
                contentHash: hash,
                path: "Music/track-\(index).flac",
                artist: "Artist", album: "Album", title: "Title \(index)",
                lengthBytes: 1000, durationMilliseconds: 2000,
                track: UInt16(index + 1), disc: 1, year: 2020,
                format: .flac, bitrateKilobits: 320)
            XCTAssertEqual(track.contentHashLow, low,
                           "contentHashLow must parse the first digest bytes little-endian")
            tracks.append(track)
        }

        let data = try DenPodIndexWriter.encode(tracks)
        let encoded = Encoded(data: data)
        XCTAssertEqual(encoded.hashIndexBytes, UInt64(tracks.count * 16))

        let expected = tracks.enumerated()
            .map { (hash: $0.element.contentHashLow, record: $0.offset) }
            .sorted {
                if $0.hash != $1.hash { return $0.hash < $1.hash }
                return $0.record < $1.record
            }
        for (slot, want) in expected.enumerated() {
            let at = encoded.hashIndexOffset + slot * DenPodIndexWriter.hashIndexEntryBytes
            XCTAssertEqual(encoded.u64(at), want.hash, "hash index slot \(slot) hash")
            XCTAssertEqual(Int(encoded.u32(at + 8)), want.record,
                           "hash index slot \(slot) record")
            XCTAssertEqual(encoded.u32(at + 12), 0, "hash index reserved word")
        }

        let decoded = try DenPodIndexWriter.readTracks(from: data)
        XCTAssertEqual(decoded.map(\.contentHashLow), lows)
    }
}
