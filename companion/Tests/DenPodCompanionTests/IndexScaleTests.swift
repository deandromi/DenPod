// DenPod companion — §3.9's library scale, written by Swift and read by the
// device's own C.
//
// `DenPodIndexInteropTests` proves the contract on a hand-sized fixture. This
// suite asks the other question: does the same contract hold at the size §3.9
// names — a 1 TB / 4 TB library, which is 200,000 tracks? It builds that library
// from the companion's own vocabulary (`DenPodIndexTrack`), writes the index
// with `DenPodIndexWriter.write`, and then compiles and runs the repository's
// real layer-4 and layer-5 C — `shared/formats/index/den_index.c`,
// `shared/formats/index/den_index_cache.c` and
// `shared/model/den_model_library.c` — exactly as the device would.
//
// The C verifier holds the index to a fixed 8-page cache and reads the file
// through a `FILE *` callback built on `fseeko` + `fread`. Nothing in the
// verifier mallocs: the index, the cache and the library all take caller-owned
// storage, so this is also the low-memory claim of §12.13 measured rather than
// asserted — opening a 200,000-record index must cost two bypass reads (the
// 512-byte header and the 27 anchors) and no more.
//
// The fixture spans what §3.9's libraries actually contain: 1,000 artists with
// leading articles, a digit-leading name and accented UTF-8 names; five albums
// per artist with disc and track numbers; all six formats the device decodes;
// 100 `Unknown//Unsorted` tail records; and a twelve-anchor seek table on every
// twentieth track, so the flagged records and the unflagged ones are both real.
//
// The verifier is built with `/usr/bin/cc -std=c99 -O2` on the host. That is
// deliberate: nothing here ends up in an image, so it is a format check, not a
// §13.11 image build.

import XCTest
@testable import DenPodCompanion

final class IndexScaleTests: XCTestCase {

    // MARK: - the scale

    private static let trackCount = 200_000
    private static let artistCount = 1_000
    private static let albumCount = 5          // albums per artist
    private static let unsortedCount = 100     // §7.5's tail
    private static let seekEvery = 20          // a flagged MP3 seek table
    private static let seekAnchors: [UInt64] = (0..<12).map { UInt64($0) * 1_000 }

    /// `<repo>/companion/Tests/DenPodCompanionTests/this file`.
    private var repositoryRoot: URL {
        URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent()   // DenPodCompanionTests
            .deletingLastPathComponent()   // Tests
            .deletingLastPathComponent()   // companion
            .deletingLastPathComponent()   // the repository
    }

    // MARK: - the fixture

    /// 1,000 distinct artists. Six are the awkward ones §4.9 and §6.2 care
    /// about; the rest are spread across the alphabet so the A–Z ladder has a
    /// non-empty run behind most letters.
    private static let artistNames: [String] = {
        var names: [String] = [
            "The Cure",                 // "The " is an article
            "A Perfect Circle",         // "A " is an article
            "An April March",           // "An " is an article
            "3 Doors Down",             // digit-leading: §6.2's non-letter bucket
            "Björk Guðmundsdóttir",     // accented UTF-8, ASCII initial
            "Ólafur Arnalds",           // accented UTF-8, non-ASCII initial
        ]
        let letters = Array("ABCDEFGHIJKLMNOPQRSTUVWXYZ")
        var seed = 0
        while names.count < artistCount {
            let letter = letters[seed % letters.count]
            names.append("\(letter) Avenue \(seed)")
            seed += 1
        }
        return names
    }()

    private static let formats: [AudioFormat] = [
        .flac, .alac, .wav, .aiff, .mp3, .aacLC,
    ]

    /// A 32-byte digest whose eight low bytes differ per record. Hex is built
    /// through a lookup table rather than `String(format:)`, because 200,000
    /// format calls are most of the fixture's cost.
    private static let hexPairs: [String] = (0..<256).map {
        String(format: "%02x", $0)
    }

    private static func hash(_ index: Int) -> ContentHash {
        var bytes: [UInt8] = []
        bytes.reserveCapacity(32)
        for position in 0..<32 {
            bytes.append(UInt8((index &* 37 &+ position &* 11) & 0xFF))
        }
        let hex = bytes.map { hexPairs[Int($0)] }.joined()
        return ContentHash(hex)!
    }

    private static func fileExtension(_ format: AudioFormat) -> String {
        switch format {
        case .flac: return "flac"
        case .alac: return "alac"
        case .wav: return "wav"
        case .aiff: return "aiff"
        case .mp3: return "mp3"
        case .aacLC: return "m4a"
        default: return "bin"
        }
    }

    private static func bitrate(_ format: AudioFormat) -> UInt16 {
        switch format {
        case .flac: return 1_000
        case .alac: return 900
        case .wav: return 1_411
        case .aiff: return 1_411
        case .mp3: return 192
        case .aacLC: return 256
        default: return 0
        }
    }

    private static func makeTracks() -> [DenPodIndexTrack] {
        var tracks: [DenPodIndexTrack] = []
        tracks.reserveCapacity(trackCount)

        let unsortedStart = trackCount - unsortedCount
        for number in 0..<trackCount {
            if number >= unsortedStart {
                // §7.5: a file with no tags at all. An ordinary record with
                // empty text, flagged UNSORTED, last in every order.
                tracks.append(DenPodIndexTrack(
                    contentHash: hash(number),
                    path: "Music/Unknown/track-\(number).flac",
                    lengthBytes: UInt64(1_000 + number),
                    durationMilliseconds: 2_000,
                    format: .flac))
                continue
            }

            let artistIndex = number % artistCount
            let albumIndex = (number / artistCount) % albumCount
            let artist = artistNames[artistIndex]
            let album = "Album \(artistIndex)-\(albumIndex)"
            let title = "Song \(number)"

            // Every twentieth track is a VBR MP3 with a twelve-anchor table;
            // the rest cycle through the six decodable formats.
            let isSeeked = number % seekEvery == 0
            let format = isSeeked ? .mp3 : formats[number % formats.count]
            let anchors: [UInt64]? = isSeeked ? seekAnchors : nil

            tracks.append(DenPodIndexTrack(
                contentHash: hash(number),
                path: "Music/\(artistIndex)/\(albumIndex)/\(number)"
                    + ".\(fileExtension(format))",
                artist: artist,
                album: album,
                title: title,
                lengthBytes: UInt64(3_000_000 + number * 7),
                durationMilliseconds: UInt64(120_000 + (number % 240) * 1_000),
                track: UInt16((number % 12) + 1),
                disc: UInt16((number / albumCount) % 2 + 1),
                year: UInt16(1990 + (artistIndex + albumIndex) % 30),
                format: format,
                bitrateKilobits: bitrate(format),
                seekAnchors: anchors))
        }
        return tracks
    }

    // MARK: - running a process

    private struct Run {
        let status: Int32
        let output: String
    }

    private func run(_ executable: URL, _ arguments: [String]) throws -> Run {
        let process = Process()
        process.executableURL = executable
        process.arguments = arguments
        let pipe = Pipe()
        process.standardOutput = pipe
        process.standardError = pipe
        try process.run()
        let data = pipe.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        return Run(status: process.terminationStatus,
                   output: String(decoding: data, as: UTF8.self))
    }

    // MARK: - the claim

    func testTwoHundredThousandTracksSurviveTheDeviceReader() throws {
        let root = repositoryRoot
        let indexSource = root.appendingPathComponent(
            "shared/formats/index/den_index.c")
        let cacheSource = root.appendingPathComponent(
            "shared/formats/index/den_index_cache.c")
        let modelSource = root.appendingPathComponent(
            "shared/model/den_model_library.c")
        let trackHeaderSource = root.appendingPathComponent(
            "shared/model/den_model_track.h")
        for source in [indexSource, cacheSource, modelSource, trackHeaderSource] {
            XCTAssertTrue(FileManager.default.fileExists(atPath: source.path),
                          "the repository's \(source.path) is missing")
        }
        guard FileManager.default.fileExists(atPath: indexSource.path),
              FileManager.default.fileExists(atPath: cacheSource.path),
              FileManager.default.fileExists(atPath: modelSource.path) else {
            return
        }

        // The library, built the way the sync builds it.
        let buildStart = Date()
        let tracks = Self.makeTracks()
        XCTAssertEqual(tracks.count, Self.trackCount)
        XCTAssertEqual(Set(Self.artistNames).count, Self.artistCount,
                       "the fixture must hold 1,000 distinct artist names")
        let buildSeconds = Date().timeIntervalSince(buildStart)
        let expectedSeeked = tracks.reduce(0) {
            $0 + ($1.seekAnchors == nil ? 0 : 1)
        }
        let seekRule = (0..<Self.trackCount - Self.unsortedCount)
            .filter { $0 % Self.seekEvery == 0 }.count
        XCTAssertEqual(expectedSeeked, seekRule,
                       "the flagged seek records are the fixture's")

        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodScale-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }

        let indexURL = directory.appendingPathComponent(
            DenPodIndexWriter.fileName)

        // The write: precompute every order, every anchor and every grouping,
        // then the bytes, then the atomic replace and the readback.
        let writeStart = Date()
        let summary = try DenPodIndexWriter.write(tracks, to: indexURL)
        let writeSeconds = Date().timeIntervalSince(writeStart)

        let size = (try FileManager.default.attributesOfItem(
            atPath: indexURL.path)[.size] as? NSNumber)?.intValue ?? -1
        XCTAssertEqual(summary.records, Self.trackCount)
        XCTAssertEqual(summary.bytes, size)
        XCTAssertGreaterThan(size, 0)
        XCTAssertGreaterThan(summary.textBytes, 0)

        print("SCALE fixture built in \(String(format: "%.1f", buildSeconds)) s;"
            + " index written in \(String(format: "%.1f", writeSeconds)) s;"
            + " \(size) bytes")

        // "Fast" is a bound a debug build can meet, not a benchmark: the
        // measurement is printed above, and this refuses only a write that has
        // fallen off a cliff rather than one that is merely slow.
        XCTAssertLessThan(writeSeconds, 300,
                          "writing 200,000 records took \(writeSeconds) s")

        // Contract A at scale, decoded from the written bytes at literal
        // offsets (never through the writer's helpers): the v1.1 header
        // counts and region bounds, and each directory region against the
        // runs reconstructed from the orders and records in the same file.
        // The device reader below still opens the file on its v1 regions —
        // that is the backward-compatibility claim, measured at 200,000.
        let written = try Data(contentsOf: indexURL)
        func w32(_ offset: Int) -> UInt32 {
            UInt32(written[offset])
                | (UInt32(written[offset + 1]) << 8)
                | (UInt32(written[offset + 2]) << 16)
                | (UInt32(written[offset + 3]) << 24)
        }
        func w64(_ offset: Int) -> UInt64 {
            UInt64(w32(offset)) | (UInt64(w32(offset + 4)) << 32)
        }
        let trackTotal = Int(w32(20))
        let recordsBase = Int(w64(24))
        let ordersBase = Int(w64(40))
        let artistTotal = Int(w32(128))
        let albumTotal = Int(w32(132))

        XCTAssertEqual(trackTotal, Self.trackCount)
        XCTAssertEqual(w32(76) & DenPodIndexWriter.headerFlagDirs,
                       DenPodIndexWriter.headerFlagDirs)
        XCTAssertEqual(w32(164), 0, "the v1.1 reserved word is zero")
        for byte in 232..<512 {
            XCTAssertEqual(written[byte], 0, "header padding byte \(byte)")
        }
        let formatTallies = (0..<7).map { w32(136 + $0 * 4) }
        XCTAssertEqual(formatTallies.reduce(UInt64(0)) { $0 + UInt64($1) },
                       UInt64(Self.trackCount),
                       "the format counts sum to the record count")
        XCTAssertEqual(formatTallies[0], 0, "no UNKNOWN records in the fixture")
        for format in 1...6 {
            XCTAssertGreaterThan(formatTallies[format], 0,
                                 "format \(format) is missing at scale")
        }

        let regionOffsets = [Int(w64(168)), Int(w64(184)),
                             Int(w64(200)), Int(w64(216))]
        let regionSizes: [UInt64] = [w64(176), w64(192), w64(208), w64(224)]
        XCTAssertEqual(regionSizes, [UInt64(artistTotal) * 16,
                                     UInt64(albumTotal) * 24,
                                     UInt64(albumTotal) * 8,
                                     UInt64(Self.trackCount) * 16])
        func pageAligned(_ value: Int) -> Int { (value + 4095) & ~4095 }
        var expectedRegion = pageAligned(Int(w64(64)) + Int(w64(120)))
        for (offset, size) in zip(regionOffsets, regionSizes) {
            XCTAssertEqual(offset % 4096, 0, "v1.1 region \(offset) is page-aligned")
            XCTAssertEqual(offset, expectedRegion,
                           "v1.1 regions are sequential after seekData")
            XCTAssertLessThanOrEqual(offset + Int(size), written.count)
            expectedRegion = pageAligned(offset + Int(size))
        }
        XCTAssertEqual(written.count, regionOffsets[3] + Int(regionSizes[3]),
                       "the file ends at the end of hash_index")

        func recordField(_ record: Int, _ field: Int) -> UInt32 {
            w32(recordsBase + record * 64 + field)
        }
        func orderRecord(_ order: Int, _ position: Int) -> Int {
            Int(w32(ordersBase + order * trackTotal * 4 + position * 4))
        }

        // artist_dir: the runs of one artist_id in the artist order.
        var runPosition = 0
        var dirIndex = 0
        while runPosition < trackTotal {
            let firstRecord = orderRecord(0, runPosition)
            let artistID = recordField(firstRecord, 48)
            var runEnd = runPosition + 1
            while runEnd < trackTotal,
                  recordField(orderRecord(0, runEnd), 48) == artistID {
                runEnd += 1
            }
            let at = regionOffsets[0] + dirIndex * 16
            XCTAssertEqual(Int(w32(at)), runPosition, "artist_dir \(dirIndex) first")
            XCTAssertEqual(Int(w32(at + 4)), runEnd - runPosition,
                           "artist_dir \(dirIndex) tracks")
            XCTAssertEqual(w32(at + 8), artistID, "artist_dir \(dirIndex) artistID")
            XCTAssertEqual(Int(w32(at + 12)), firstRecord,
                           "artist_dir \(dirIndex) firstRecord")
            runPosition = runEnd
            dirIndex += 1
        }
        XCTAssertEqual(dirIndex, artistTotal,
                       "artist_dir holds one entry per artist-order run")
        XCTAssertGreaterThanOrEqual(artistTotal, 1000)

        // album_dir: the runs of one album_id in the album order.
        runPosition = 0
        dirIndex = 0
        while runPosition < trackTotal {
            let firstRecord = orderRecord(1, runPosition)
            let albumID = recordField(firstRecord, 44)
            var runEnd = runPosition + 1
            while runEnd < trackTotal,
                  recordField(orderRecord(1, runEnd), 44) == albumID {
                runEnd += 1
            }
            let at = regionOffsets[1] + dirIndex * 24
            XCTAssertEqual(Int(w32(at)), runPosition, "album_dir \(dirIndex) first")
            XCTAssertEqual(Int(w32(at + 4)), runEnd - runPosition,
                           "album_dir \(dirIndex) tracks")
            XCTAssertEqual(w32(at + 8), albumID, "album_dir \(dirIndex) albumID")
            XCTAssertEqual(w32(at + 12), recordField(firstRecord, 48),
                           "album_dir \(dirIndex) artistID")
            XCTAssertEqual(Int(w32(at + 16)), firstRecord,
                           "album_dir \(dirIndex) firstRecord")
            XCTAssertEqual(w32(at + 20), 0, "album_dir \(dirIndex) reserved")
            runPosition = runEnd
            dirIndex += 1
        }
        XCTAssertEqual(dirIndex, albumTotal,
                       "album_dir holds one entry per album-order run")
        XCTAssertGreaterThanOrEqual(albumTotal, 5000)

        // artist_albums: sorted by (artistID, albumIndex), a permutation of
        // album_dir naming each album's artist.
        var seenAlbums = Set<UInt32>()
        seenAlbums.reserveCapacity(albumTotal)
        var previousAlbum: (artistID: UInt32, albumIndex: UInt32)?
        for entry in 0..<albumTotal {
            let at = regionOffsets[2] + entry * 8
            let artistID = w32(at)
            let albumIndex = w32(at + 4)
            XCTAssertEqual(artistID,
                           w32(regionOffsets[1] + Int(albumIndex) * 24 + 12),
                           "artist_albums \(entry) artistID")
            XCTAssertTrue(seenAlbums.insert(albumIndex).inserted,
                          "album \(albumIndex) listed twice at scale")
            if let previousAlbum {
                XCTAssertLessThanOrEqual(previousAlbum.artistID, artistID)
                if previousAlbum.artistID == artistID {
                    XCTAssertLessThan(previousAlbum.albumIndex, albumIndex)
                }
            }
            previousAlbum = (artistID, albumIndex)
        }

        // hash_index: sorted by (contentHash, record), a permutation of the
        // records, each entry carrying its record's hash.
        var seenHashRecords = Set<UInt32>()
        seenHashRecords.reserveCapacity(trackTotal)
        var previousHash: (hash: UInt64, record: UInt32)?
        for entry in 0..<trackTotal {
            let at = regionOffsets[3] + entry * 16
            let hash = w64(at)
            let record = w32(at + 8)
            XCTAssertEqual(w32(at + 12), 0, "hash_index \(entry) reserved")
            XCTAssertEqual(hash, w64(recordsBase + Int(record) * 64),
                           "hash_index \(entry) hash")
            XCTAssertTrue(seenHashRecords.insert(record).inserted,
                          "record \(record) listed twice in hash_index")
            if let previousHash {
                XCTAssertLessThanOrEqual(previousHash.hash, hash)
                if previousHash.hash == hash {
                    XCTAssertLessThan(previousHash.record, record)
                }
            }
            previousHash = (hash, record)
        }
        XCTAssertEqual(seenHashRecords.count, trackTotal)
        print("SCALE v1.1 verified: artists=\(artistTotal) "
            + "albums=\(albumTotal) regions=\(regionOffsets)")

        // The C verifier: layer 4 and layer 5, as the device compiles them.
        let verifierURL = directory.appendingPathComponent("scale-verify.c")
        try Data(Self.verifierSource.utf8).write(to: verifierURL)
        let executable = directory.appendingPathComponent("scale-verify")

        let compile = try run(URL(fileURLWithPath: "/usr/bin/cc"), [
            "-std=c99", "-O2", "-Wall", "-Wextra",
            "-I", indexSource.deletingLastPathComponent().path,
            "-I", modelSource.deletingLastPathComponent().path,
            "-o", executable.path,
            verifierURL.path,
            indexSource.path, cacheSource.path, modelSource.path,
        ])
        XCTAssertEqual(compile.status, 0,
                       "cc could not build the scale verifier:\n"
                       + compile.output)
        guard compile.status == 0 else { return }

        let verifyStart = Date()
        let verify = try run(executable,
                             [indexURL.path, "\(expectedSeeked)"])
        let verifySeconds = Date().timeIntervalSince(verifyStart)

        XCTAssertEqual(verify.status, 0,
                       "the device reader disagreed at 200,000 records:\n"
                       + verify.output)
        XCTAssertTrue(verify.output.contains("OK tracks=200000"),
                      "the verifier did not report its work: \(verify.output)")
        print("SCALE C verifier ran in "
            + "\(String(format: "%.1f", verifySeconds)) s: "
            + verify.output.trimmingCharacters(in: .whitespacesAndNewlines))
    }

    // MARK: - the verifier

    /// Layer 4 and layer 5, on the device's own terms: no heap, an 8-page
    /// cache, and a `FILE *` read callback that seeks and reads exactly the
    /// bytes asked for. `fseeko` + `fread` means the verifier never maps or
    /// loads the whole file: every byte the reader wants comes from a seek and
    /// a short read, so the paged path is measured rather than assumed.
    private static let verifierSource = #"""
    #define _POSIX_C_SOURCE 200809L

    #include <stddef.h>
    #include <stdint.h>
    #include <stdio.h>
    #include <stdlib.h>
    #include <sys/types.h>

    #include "den_index.h"
    #include "den_index_cache.h"
    #include "den_model_library.h"
    #include "den_model_track.h"

    #define SLOTS 8u

    static uint8_t g_pages[SLOTS * DEN_INDEX_PAGE_BYTES];
    static uint32_t g_tags[SLOTS];

    struct file_source
    {
        FILE *file;
        uint64_t length;
    };

    static int file_read(void *context, uint64_t offset, void *buffer,
                         size_t length)
    {
        struct file_source *source = (struct file_source *)context;
        if (source == NULL || source->file == NULL || buffer == NULL)
            return DEN_INDEX_ERR_ARGUMENT;
        if (offset > source->length ||
            source->length - (size_t)offset < length)
            return DEN_INDEX_ERR_IO;
        if (fseeko(source->file, (off_t)offset, SEEK_SET) != 0)
            return DEN_INDEX_ERR_IO;
        if (fread(buffer, 1, length, source->file) != length)
            return DEN_INDEX_ERR_IO;
        return DEN_INDEX_OK;
    }

    #define CHECK(condition, message)                                          \
        do                                                                     \
        {                                                                      \
            if (!(condition))                                                  \
            {                                                                  \
                fprintf(stderr, "scale-verify: %s (line %d)\n", (message),     \
                        __LINE__);                                             \
                return 1;                                                      \
            }                                                                  \
        } while (0)

    int main(int argc, char **argv)
    {
        struct file_source source;
        struct den_index index;
        struct den_index_cache cache;
        struct den_model_library library;
        struct den_model_library_counts counts;
        struct den_index_record record;
        struct den_index_anchor anchor;
        struct den_model_library_track_info info;
        den_model_track track;
        uint8_t text[512];
        uint64_t position;
        uint64_t flagged = 0;
        uint32_t previous = 0;
        uint32_t entry;
        uint32_t number;
        uint32_t bucket;
        uint32_t letter;
        unsigned int seek;
        unsigned long expected_flagged;
        int status;

        CHECK(argc == 3, "usage: scale-verify <index> <flagged-seek-records>");
        expected_flagged = strtoul(argv[2], NULL, 10);
        CHECK(expected_flagged > 0ul, "the expected seek count is zero");

        source.file = fopen(argv[1], "rb");
        CHECK(source.file != NULL, "the index could not be opened");
        CHECK(fseeko(source.file, 0, SEEK_END) == 0, "the index could not be seeked");
        {
            off_t end = ftello(source.file);
            CHECK(end > 0, "the index is empty");
            source.length = (uint64_t)end;
        }

        /* Layer 4: open with the bypass, then the caller-owned 8-page cache. */
        CHECK(den_index_open(&index, file_read, &source, source.length) ==
              DEN_INDEX_OK, "den_index_open refused the index");
        CHECK(den_index_cache_init(&cache, g_pages, g_tags, SLOTS) ==
              DEN_INDEX_OK, "den_index_cache_init refused the buffers");

        /* §12.13: opening costs the header and the anchors, nothing else. */
        {
            const struct den_index_counters *counters =
                den_index_counters(&index);
            CHECK(counters != NULL, "the counters are missing");
            CHECK(counters->bypass_reads == 2u,
                  "open used more than the two bypass reads");
            CHECK(counters->bypass_bytes ==
                  DEN_INDEX_HEADER_BYTES + DEN_INDEX_ANCHOR_COUNT * 8u,
                  "open read more than the header and the anchors");
        }

        /* Layer 5: the counts and the ladder, from one walk of each order. */
        CHECK(den_model_library_open(&library, &index, &cache) ==
              DEN_MODEL_LIBRARY_OK, "den_model_library_open refused the index");
        CHECK(den_model_library_counts(&library, &counts) ==
              DEN_MODEL_LIBRARY_OK, "den_model_library_counts refused");
        CHECK(counts.tracks == 200000u, "the track count is not 200,000");
        CHECK(counts.artists > 900u, "fewer than 900 artists survived");
        CHECK(counts.albums > 1000u, "fewer than 1,000 albums survived");
        CHECK(counts.formats[DEN_INDEX_FORMAT_MP3] >= 10000u,
              "the flagged MP3 records are missing");
        CHECK(counts.formats[DEN_INDEX_FORMAT_FLAC] > 0u,
              "the FLAC records are missing");
        CHECK(counts.formats[DEN_INDEX_FORMAT_ALAC] > 0u,
              "the ALAC records are missing");
        CHECK(counts.formats[DEN_INDEX_FORMAT_WAV] > 0u,
              "the WAV records are missing");
        CHECK(counts.formats[DEN_INDEX_FORMAT_AIFF] > 0u,
              "the AIFF records are missing");
        CHECK(counts.formats[DEN_INDEX_FORMAT_AAC] > 0u,
              "the AAC records are missing");

        /* All 27 anchors: inside the records region. §6.2's ladder order is
         * A-Z (0..25); bucket 26 is "not a letter" and carries no ladder
         * letter, so it is bounds-checked only, exactly as den_index.c does. */
        for (bucket = 0; bucket < DEN_INDEX_ANCHOR_COUNT; ++bucket)
        {
            CHECK(den_index_anchor(&index, bucket, &anchor) == DEN_INDEX_OK,
                  "an anchor could not be read");
            CHECK((uint64_t)anchor.first + (uint64_t)anchor.count <=
                  (uint64_t)counts.tracks,
                  "an anchor run leaves the records region");
            if (bucket > 0u && bucket < DEN_INDEX_ANCHOR_COUNT - 1u)
            {
                CHECK(anchor.first >= previous,
                      "the A-Z anchors are not monotonic");
                previous = anchor.first;
            }
        }
        CHECK(den_index_anchor(&index, 26u, &anchor) == DEN_INDEX_OK,
              "the non-letter anchor could not be read");
        CHECK(anchor.count >= 100u,
              "the non-letter bucket does not hold the Unknown//Unsorted tail");

        /* Sampled records at the head, the middle and the tail. */
        {
            static const uint32_t samples[3] = {0u, 99999u, 199999u};
            unsigned int sample;

            for (sample = 0u; sample < 3u; ++sample)
            {
                number = samples[sample];
                CHECK(den_index_record(&index, &cache, number, &record) ==
                      DEN_INDEX_OK, "a sampled record could not be read");
                CHECK(den_index_text(&index, &cache, record.path_offset,
                                     (char *)text, sizeof text) == DEN_INDEX_OK,
                      "a sampled path could not be read");
                CHECK(text[0] != '\0', "a sampled path is empty");
                CHECK(record.format < DEN_MODEL_LIBRARY_FORMAT_COUNT,
                      "a sampled format is outside the vocabulary");
            }

            /* Record 0 is the first flagged MP3; its tags are the fixture's. */
            CHECK(den_index_record(&index, &cache, 0u, &record) == DEN_INDEX_OK,
                  "record 0 could not be read");
            CHECK(record.format == DEN_INDEX_FORMAT_MP3,
                  "record 0 is not the flagged MP3");
            CHECK((record.flags & DEN_INDEX_FLAG_SEEK_TABLE) != 0u,
                  "record 0 has no seek-table flag");
            CHECK(record.track == 1u && record.disc == 1u && record.year == 1990u,
                  "record 0's tags do not decode");

            /* The tail is §7.5's Unknown//Unsorted. */
            CHECK(den_index_record(&index, &cache, 199999u, &record) ==
                  DEN_INDEX_OK, "the last record could not be read");
            CHECK((record.flags & DEN_INDEX_FLAG_UNSORTED) != 0u,
                  "the last record is not Unsorted");
            CHECK(den_index_text(&index, &cache, record.artist_offset,
                                 (char *)text, sizeof text) == DEN_INDEX_OK,
                  "the last record's artist could not be read");
            CHECK(text[0] == '\0', "the last record's artist is not empty");
        }

        /* §6.2's ladder: a sample of letters, and the whole order monotonic. */
        {
            static const char sampled[4] = {'A', 'M', 'T', 'Z'};
            unsigned int at;
            uint32_t last = 0;

            for (letter = 0u; letter < 26u; ++letter)
            {
                CHECK(den_model_library_letter_entry(
                          &library, (char)('A' + (int)letter), &entry) ==
                      DEN_MODEL_LIBRARY_OK, "a ladder letter was refused");
                CHECK(entry < counts.artists,
                      "a ladder entry is past the artist list");
                CHECK(entry >= last, "the ladder goes backwards");
                last = entry;
            }
            for (at = 0u; at < 4u; ++at)
            {
                CHECK(den_model_library_letter_entry(
                          &library, sampled[at], &entry) ==
                      DEN_MODEL_LIBRARY_OK,
                      "a sampled ladder letter was refused");
                CHECK(entry < counts.artists,
                      "a sampled ladder entry is past the artist list");
            }
        }

        /* The four orders are permutations: both ends of each are readable. */
        for (letter = 0u; letter < DEN_MODEL_LIBRARY_ORDER_PATH + 1u; ++letter)
        {
            CHECK(den_model_library_order_track(&library,
                                                (den_model_library_order)letter,
                                                0u, &track) ==
                  DEN_MODEL_LIBRARY_OK, "an order has no first track");
            CHECK(den_model_library_order_track(&library,
                                                (den_model_library_order)letter,
                                                counts.tracks - 1u, &track) ==
                  DEN_MODEL_LIBRARY_OK, "an order has no last track");
        }

        /* One track through layer 5, the way §4.4's now-playing asks. */
        CHECK(den_model_library_reference(&library, 99999u, &track) ==
              DEN_MODEL_LIBRARY_OK, "a reference could not be made");
        CHECK(den_model_library_track(&library, track, &info) ==
              DEN_MODEL_LIBRARY_OK, "a track's metadata could not be read");
        CHECK(info.duration_ms > 0u, "a sampled track has no duration");
        CHECK(den_index_record(&index, &cache, 99999u, &record) == DEN_INDEX_OK,
              "the sampled record could not be re-read");
        CHECK(info.format == record.format,
              "a sampled track's format is wrong");
        CHECK(den_model_library_title(&library, track, (char *)text,
                                      sizeof text) == DEN_MODEL_LIBRARY_OK,
              "a sampled title could not be read");
        CHECK(text[0] != '\0', "a sampled title is empty");

        /* Every flagged record's twelve anchors, and the refusal for one that
         * was never given a table. The scan also counts the flagged records,
         * so the seek region is held to the fixture that wrote it. */
        for (number = 0u; number < counts.tracks; ++number)
        {
            CHECK(den_index_record(&index, &cache, number, &record) ==
                  DEN_INDEX_OK, "a record could not be read during the scan");
            if ((record.flags & DEN_INDEX_FLAG_SEEK_TABLE) == 0u)
                continue;
            ++flagged;
            for (seek = 0u; seek < DEN_INDEX_SEEK_ANCHORS; ++seek)
            {
                CHECK(den_index_seek_anchor(&index, &cache, number, seek,
                                            &position) == DEN_INDEX_OK,
                      "a flagged track's anchor was refused");
                CHECK(position == (uint64_t)seek * 1000u,
                      "a flagged track's anchor offset is wrong");
            }
        }
        CHECK(flagged == (uint64_t)expected_flagged,
              "the flagged seek-table records are not the number written");

        /* Records that were written without a table answer with the named
         * refusal, which is an answer and not a failure (§11.9). */
        {
            static const uint32_t plain[3] = {1u, 99999u, 199999u};
            unsigned int at;

            for (at = 0u; at < 3u; ++at)
            {
                CHECK(den_index_seek_anchor(&index, &cache, plain[at], 0u,
                                            &position) ==
                      DEN_INDEX_ERR_NO_SEEK_TABLE,
                      "an unflagged record did not answer NO_SEEK_TABLE");
            }
        }

        /* A record beyond the file is refused, not clamped. */
        CHECK(den_index_record(&index, &cache, counts.tracks, &record) ==
              DEN_INDEX_ERR_NO_RECORD, "a record past the end was accepted");

        status = fclose(source.file);
        CHECK(status == 0, "the index could not be closed");

        printf("OK tracks=%u artists=%u albums=%u flagged_seek=%llu/%lu "
               "bypass_reads=%llu cache_miss_permille=%u\n",
               counts.tracks, counts.artists, counts.albums,
               (unsigned long long)flagged, expected_flagged,
               (unsigned long long)den_index_counters(&index)->bypass_reads,
               den_index_cache_miss_permille(&cache));
        return 0;
    }
    """#
}
