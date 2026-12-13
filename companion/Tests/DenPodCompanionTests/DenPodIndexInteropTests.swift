// DenPod companion — the Swift writer checked by the device's own C reader.
//
// `DenPodIndexWriterTests` decodes the file with literal offsets, which proves
// the writer agrees with this test's reading of `den_index.h`. It cannot prove
// the file is one the *device* reads, because the literal offsets are still
// written by the same hand that wrote the writer. This suite closes that gap the
// only way it can be closed on a Mac: it compiles the repository's real layer-4
// and layer-5 C — `shared/formats/index/den_index.c`,
// `shared/formats/index/den_index_cache.c` and
// `shared/model/den_model_library.c` — and runs it against the file
// `DenPodIndexWriter` just wrote.
//
// The comparison is not "it parsed". Swift states, from the tracks it handed
// the writer, the exact text the C reader must produce: the header's counts, the
// per-format tally, every field of every record in file order, and all 27
// anchors. The C verifier decodes the index through `den_index_open`,
// `den_index_cache_init` and `den_model_library_open`, then compares its own
// canonical text byte-for-byte. A single wrong offset, width, byte order or
// anchor value anywhere in the contract fails the test with the first differing
// line.
//
// The verifier is built with `/usr/bin/cc -std=c99` — not the pinned ARM
// compiler, because this is a host check of the format, not of an image
// (§13.11: nothing here ends up in a byte on the device). The verifier also
// walks the artist and album lists the way a screen does and holds the A–Z
// ladder to §6.2's rule, so the grouping ids and the anchor table are checked
// as a reader uses them rather than as bytes.
//
// The fixture is deliberately awkward: two spellings of one artist through
// "The ", a multi-disc album, a digit-leading artist, a non-ASCII initial,
// every one of the six formats plus one the device refuses, and two files with
// no tags at all — §7.5's `Unknown//Unsorted`.

import XCTest
@testable import DenPodCompanion

final class DenPodIndexInteropTests: XCTestCase {

    // MARK: - the repository the C comes from

    /// `<repo>/companion/Tests/DenPodCompanionTests/this file`.
    private var repositoryRoot: URL {
        URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent()   // DenPodCompanionTests
            .deletingLastPathComponent()   // Tests
            .deletingLastPathComponent()   // companion
            .deletingLastPathComponent()   // the repository
    }

    // MARK: - fixtures

    private struct Fixture {
        let path: String
        let artist: String
        let album: String
        let title: String
        let length: UInt64
        let duration: UInt64
        let number: UInt16
        let disc: UInt16
        let year: UInt16
        let format: AudioFormat
        let bitrate: UInt16
        let hashIndex: Int

        var track: DenPodIndexTrack {
            DenPodIndexTrack(contentHash: Self.hash(hashIndex),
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

        /// A 32-byte digest whose eight low bytes differ per fixture, so a
        /// byte-order mistake in `content_hash` cannot pass by symmetry.
        static func hash(_ index: Int) -> ContentHash {
            var bytes: [UInt8] = []
            bytes.reserveCapacity(32)
            for position in 0..<32 {
                bytes.append(UInt8((index * 37 + position * 11) & 0xFF))
            }
            let hex = bytes.map { String(format: "%02x", $0) }.joined()
            return ContentHash(hex)!
        }
    }

    private static let fixtures: [Fixture] = [
        // One artist under two spellings, and one album across two discs.
        Fixture(path: "Music/The Beatles/Abbey Road/01 Come Together.flac",
                artist: "The Beatles", album: "Abbey Road",
                title: "Come Together", length: 30_000_000, duration: 259_000,
                number: 1, disc: 1, year: 1969, format: .flac,
                bitrate: 1411, hashIndex: 1),
        Fixture(path: "Music/The Beatles/Abbey Road/05 Something.flac",
                artist: "Beatles", album: "Abbey Road",
                title: "Something", length: 31_000_000, duration: 182_000,
                number: 5, disc: 2, year: 1969, format: .flac,
                bitrate: 1411, hashIndex: 2),
        Fixture(path: "Music/The Beatles/Let It Be/01 Across the Universe.alac",
                artist: "The Beatles", album: "Let It Be",
                title: "Across the Universe", length: 40_000_000,
                duration: 228_000, number: 1, disc: 1, year: 1970,
                format: .alac, bitrate: 900, hashIndex: 3),
        // "A " is an article; the name files under P.
        Fixture(path: "Music/A Perfect Circle/Mer de Noms/02 Judith.mp3",
                artist: "A Perfect Circle", album: "Mer de Noms",
                title: "Judith", length: 6_000_000, duration: 247_000,
                number: 2, disc: 1, year: 2000, format: .mp3,
                bitrate: 320, hashIndex: 4),
        // "An " is an article too.
        Fixture(path: "Music/An April March/Lessons in Failure/03 Scarlet.m4a",
                artist: "An April March", album: "Lessons in Failure",
                title: "Scarlet", length: 8_000_000, duration: 190_000,
                number: 3, disc: 1, year: 1997, format: .aacLC,
                bitrate: 256, hashIndex: 5),
        // A digit-leading artist is §6.2's non-letter bucket, above the A.
        Fixture(path: "Music/3 Doors Down/The Better Life/04 Kryptonite.wav",
                artist: "3 Doors Down", album: "The Better Life",
                title: "Kryptonite", length: 50_000_000, duration: 233_000,
                number: 4, disc: 1, year: 2000, format: .wav,
                bitrate: 1411, hashIndex: 6),
        // A non-ASCII initial is the same non-letter bucket, not a letter.
        Fixture(path: "Music/Björk/Homogenic/05 Jóga.aiff",
                artist: "Björk", album: "Homogenic",
                title: "Jóga", length: 45_000_000, duration: 305_000,
                number: 5, disc: 1, year: 1997, format: .aiff,
                bitrate: 1411, hashIndex: 7),
        Fixture(path: "Music/Daft Punk/Discovery/01 One More Time.alac",
                artist: "Daft Punk", album: "Discovery",
                title: "One More Time", length: 38_000_000, duration: 320_000,
                number: 1, disc: 1, year: 2001, format: .alac,
                bitrate: 900, hashIndex: 8),
        Fixture(path: "Music/Nine Inch Nails/The Downward Spiral/05 Closer.m4a",
                artist: "Nine Inch Nails", album: "The Downward Spiral",
                title: "Closer", length: 9_000_000, duration: 373_000,
                number: 5, disc: 1, year: 1994, format: .aacLC,
                bitrate: 256, hashIndex: 9),
        Fixture(path: "Music/Queens of the Stone Age/Songs for the Deaf/"
                + "01 No One Knows.flac",
                artist: "Queens of the Stone Age",
                album: "Songs for the Deaf", title: "No One Knows",
                length: 33_000_000, duration: 278_000, number: 1, disc: 1,
                year: 2002, format: .flac, bitrate: 1000, hashIndex: 10),
        Fixture(path: "Music/Zebra/Zebra/07 Who's Behind the Door.mp3",
                artist: "Zebra", album: "Zebra",
                title: "Who's Behind the Door", length: 7_000_000,
                duration: 245_000, number: 7, disc: 1, year: 1983,
                format: .mp3, bitrate: 192, hashIndex: 11),
        // A compilation keeps one artist id and one album id across two tracks.
        Fixture(path: "Music/Various Artists/Compilation/01 First.flac",
                artist: "Various Artists", album: "Compilation",
                title: "First", length: 20_000_000, duration: 200_000,
                number: 1, disc: 1, year: 2010, format: .flac,
                bitrate: 700, hashIndex: 12),
        Fixture(path: "Music/Various Artists/Compilation/02 Second.flac",
                artist: "Various Artists", album: "Compilation",
                title: "Second", length: 21_000_000, duration: 210_000,
                number: 2, disc: 1, year: 2010, format: .flac,
                bitrate: 700, hashIndex: 13),
        // A refused container: format byte 0 and the unplayable flag.
        Fixture(path: "Music/Ogg Only/Track One.ogg",
                artist: "Ogg Only", album: "Track One",
                title: "Track One", length: 5_000_000, duration: 240_000,
                number: 1, disc: 1, year: 2015, format: .vorbis,
                bitrate: 160, hashIndex: 14),
        // §7.5's Unknown//Unsorted: no text at all, last everywhere.
        Fixture(path: "Music/Unknown/track-01.flac", artist: "", album: "",
                title: "", length: 1_000, duration: 2_000, number: 0,
                disc: 0, year: 0, format: .flac, bitrate: 0, hashIndex: 15),
        Fixture(path: "Music/Unknown/track-02.mp3", artist: "", album: "",
                title: "", length: 2_000, duration: 3_000, number: 0,
                disc: 0, year: 0, format: .mp3, bitrate: 0, hashIndex: 16),
    ]

    // MARK: - the expectation, stated independently of the writer

    /// §4.9's sort key: case folded, with one leading *The*, *A* or *An*
    /// ignored. Spelled here rather than called from the writer, so the count
    /// below is this test's claim and not the implementation's echo.
    private func sortKey(_ artist: String) -> String {
        var key = artist.trimmingCharacters(in: .whitespacesAndNewlines)
            .lowercased()
        for article in ["the ", "an ", "a "] where key.hasPrefix(article) {
            key.removeFirst(article.count)
            break
        }
        return key.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    /// §6.2's bucket for an artist that has text: A–Z, or the non-letter bucket.
    /// `Unknown//Unsorted` is bucket 27 and carries no anchor; it is excluded by
    /// the caller, which is exactly what the writer does.
    private func bucket(_ artist: String) -> Int {
        let key = sortKey(artist)
        guard let first = key.utf8.first, first >= 0x61, first <= 0x7A else {
            return 26
        }
        return Int(first - 0x61)
    }

    private func expectation(for fixtures: [Fixture]) -> String {
        expectation(forTracks: fixtures.map(\.track))
    }

    private func expectation(forTracks tracks: [DenPodIndexTrack]) -> String {
        var lines: [String] = []

        lines.append("TRACKS \(tracks.count)")

        let artists = Set(tracks.map { sortKey($0.artist) })
        lines.append("ARTISTS \(artists.count)")

        let albums = Set(tracks.map {
            "\(sortKey($0.artist))\u{0}\($0.album.lowercased())\u{0}\($0.year)"
        })
        lines.append("ALBUMS \(albums.count)")

        var formats = [Int](repeating: 0, count: 7)
        for track in tracks {
            formats[Int(DenPodIndexWriter.formatByte(track.format))] += 1
        }
        lines.append("FORMATS " + formats.map(String.init).joined(separator: " "))

        for (number, track) in tracks.enumerated() {
            // The path text is the NFD spelling the writer stores (HFS+'s
            // bytes on the volume); the display texts are stored as given.
            lines.append("REC \(number)|\(track.path.decomposedStringWithCanonicalMapping)|\(track.artist)"
                + "|\(track.album)|\(track.title)"
                + "|\(track.track)|\(track.disc)|\(track.year)"
                + "|\(track.durationMilliseconds)"
                + "|\(DenPodIndexWriter.formatByte(track.format))"
                + "|\(track.bitrateKilobits / 8)"
                + "|\(String(format: "%016llx", track.contentHashLow))")
            if let anchors = track.seekAnchors,
               anchors.count == DenPodIndexWriter.seekAnchorCount {
                lines.append("SEEK \(number)|"
                    + anchors.map(String.init).joined(separator: "|"))
            }
        }

        // The anchors: bucket 26 first (a digit sorts above the A, §6.2), then
        // A–Z, each run starting where the previous one ended. They are printed
        // in bucket order because that is the table's own indexing; the order
        // they *cover* the artist order in is the ladder's, computed here.
        var counts = [Int](repeating: 0, count: 27)
        for track in tracks where !track.isUnsorted {
            counts[bucket(track.artist)] += 1
        }
        var firsts = [Int](repeating: 0, count: 27)
        var running = 0
        for value in [26] + Array(0...25) {
            firsts[value] = running
            running += counts[value]
        }
        for value in 0...26 {
            lines.append("ANCHOR \(value)|\(firsts[value])|\(counts[value])")
        }

        lines.append("END")
        return lines.joined(separator: "\n") + "\n"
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
        // One pipe for both streams: a single reader cannot deadlock against a
        // writer that fills the other stream.
        let pipe = Pipe()
        process.standardOutput = pipe
        process.standardError = pipe
        try process.run()
        let data = pipe.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        return Run(status: process.terminationStatus,
                   output: String(decoding: data, as: UTF8.self))
    }

    func testSeekTablesForMP3MatchCReaderAnchors() throws {
        let root = repositoryRoot
        let indexSource = root.appendingPathComponent("shared/formats/index/den_index.c")
        let cacheSource = root.appendingPathComponent("shared/formats/index/den_index_cache.c")
        let modelSource = root.appendingPathComponent("shared/model/den_model_library.c")
        guard FileManager.default.fileExists(atPath: indexSource.path) else { return }

        let (mp3Data, _) = MP3SeekTableTests.syntheticMP3Data(id3PayloadBytes: 24, frameCount: 36)
        guard let mp3Anchors = MP3SeekTableBuilder.anchors(from: mp3Data) else {
            XCTFail("expected MP3 seek anchors")
            return
        }

        let tracks = [
            DenPodIndexTrack(
                contentHash: Fixture.hash(1),
                path: "Music/Boards of Canada/Geogaddi/01 Ready Lets Go.flac",
                artist: "Boards of Canada",
                album: "Geogaddi",
                title: "Ready Lets Go",
                lengthBytes: 12_000_000,
                durationMilliseconds: 59_000,
                track: 1, disc: 1, year: 2002,
                format: .flac, bitrateKilobits: 900,
                seekAnchors: nil
            ),
            DenPodIndexTrack(
                contentHash: Fixture.hash(2),
                path: "Music/Boards of Canada/Geogaddi/02 Music Is Math.mp3",
                artist: "Boards of Canada",
                album: "Geogaddi",
                title: "Music Is Math",
                lengthBytes: UInt64(mp3Data.count),
                durationMilliseconds: 321_000,
                track: 2, disc: 1, year: 2002,
                format: .mp3, bitrateKilobits: 160,
                seekAnchors: mp3Anchors
            ),
            DenPodIndexTrack(
                contentHash: Fixture.hash(3),
                path: "Music/Burial/Untrue/03 Archangel.mp3",
                artist: "Burial",
                album: "Untrue",
                title: "Archangel",
                lengthBytes: UInt64(mp3Data.count),
                durationMilliseconds: 238_000,
                track: 3, disc: 1, year: 2007,
                format: .mp3, bitrateKilobits: 192,
                seekAnchors: mp3Anchors
            ),
        ]

        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodSeekInterop-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }

        let indexURL = directory.appendingPathComponent(DenPodIndexWriter.fileName)
        _ = try DenPodIndexWriter.write(tracks, to: indexURL)

        let roundTripped = try DenPodIndexWriter.readTracks(at: indexURL)
        XCTAssertEqual(roundTripped[0].seekAnchors, nil)
        XCTAssertEqual(roundTripped[1].seekAnchors, mp3Anchors)
        XCTAssertEqual(roundTripped[2].seekAnchors, mp3Anchors)

        let expectedURL = directory.appendingPathComponent("expected.txt")
        try Data(expectation(forTracks: tracks).utf8).write(to: expectedURL)

        let verifierURL = directory.appendingPathComponent("verify.c")
        try Data(Self.verifierSource.utf8).write(to: verifierURL)
        let executable = directory.appendingPathComponent("verify")

        let compile = try run(URL(fileURLWithPath: "/usr/bin/cc"), [
            "-std=c99", "-Wall", "-Wextra", "-O1",
            "-I", indexSource.deletingLastPathComponent().path,
            "-I", modelSource.deletingLastPathComponent().path,
            "-o", executable.path,
            verifierURL.path,
            indexSource.path, cacheSource.path, modelSource.path,
        ])
        XCTAssertEqual(compile.status, 0, "cc failed:\n\(compile.output)")
        guard compile.status == 0 else { return }

        let verify = try run(executable, [indexURL.path, expectedURL.path])
        XCTAssertEqual(verify.status, 0, "C reader disagreed on seek tables:\n\(verify.output)")
    }

    // MARK: - the claim

    func testTheDeviceReaderAgreesWithTheSwiftWriter() throws {
        let root = repositoryRoot
        let indexSource = root.appendingPathComponent(
            "shared/formats/index/den_index.c")
        let cacheSource = root.appendingPathComponent(
            "shared/formats/index/den_index_cache.c")
        let modelSource = root.appendingPathComponent(
            "shared/model/den_model_library.c")
        for source in [indexSource, cacheSource, modelSource] {
            XCTAssertTrue(FileManager.default.fileExists(atPath: source.path),
                          "the repository's \(source.path) is missing")
        }
        guard FileManager.default.fileExists(atPath: indexSource.path),
              FileManager.default.fileExists(atPath: cacheSource.path),
              FileManager.default.fileExists(atPath: modelSource.path) else {
            return
        }

        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodInterop-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }

        let fixtures = Self.fixtures
        let indexURL = directory.appendingPathComponent(
            DenPodIndexWriter.fileName)
        _ = try DenPodIndexWriter.write(fixtures.map(\.track), to: indexURL)

        let expectedURL = directory.appendingPathComponent("expected.txt")
        try Data(expectation(for: fixtures).utf8).write(to: expectedURL)

        let verifierURL = directory.appendingPathComponent("verify.c")
        try Data(Self.verifierSource.utf8).write(to: verifierURL)
        let executable = directory.appendingPathComponent("verify")

        let compile = try run(URL(fileURLWithPath: "/usr/bin/cc"), [
            "-std=c99", "-Wall", "-Wextra", "-O1",
            "-I", indexSource.deletingLastPathComponent().path,
            "-I", modelSource.deletingLastPathComponent().path,
            "-o", executable.path,
            verifierURL.path,
            indexSource.path, cacheSource.path, modelSource.path,
        ])
        XCTAssertEqual(compile.status, 0,
                       "cc could not build the verifier:\n\(compile.output)")
        guard compile.status == 0 else { return }

        let verify = try run(executable,
                             [indexURL.path, expectedURL.path])
        XCTAssertEqual(verify.status, 0,
                       "the C reader disagreed with the Swift writer:\n"
                       + verify.output)
        XCTAssertTrue(verify.output.contains("OK \(fixtures.count) records"),
                      "the verifier did not report its work: \(verify.output)")

        // The same verifier must refuse the same file once a byte of its anchor
        // table is wrong, or the green above proves only that a program exited
        // zero. The last anchor's count is doubled past the record count, which
        // `den_index_open` refuses before a record is read.
        let contents = try Data(contentsOf: indexURL)
        var anchorsOffset: UInt64 = 0
        for byte in 0..<8 {
            anchorsOffset |= UInt64(contents[48 + byte]) << (8 * UInt64(byte))
        }
        XCTAssertGreaterThan(anchorsOffset, 0)
        var corruptedBytes = contents
        corruptedBytes[Int(anchorsOffset) + 27 * 8 - 2] = 0x7F
        let corrupted = directory.appendingPathComponent("corrupted-index")
        try corruptedBytes.write(to: corrupted)

        let refused = try run(executable,
                              [corrupted.path, expectedURL.path])
        XCTAssertNotEqual(refused.status, 0,
                          "a corrupted anchor table was accepted:\n"
                          + refused.output)
    }

    // MARK: - the verifier

    /// Layer 4 and layer 5, as the device compiles them. It reads the index
    /// through the same two paths a device does — the bypass at open, the page
    /// cache for everything after — and asks the library the questions a screen
    /// asks, so the records, the groupings and the ladder are all covered.
    private static let verifierSource = #"""
    #include <stdarg.h>
    #include <stddef.h>
    #include <stdint.h>
    #include <stdio.h>
    #include <stdlib.h>
    #include <string.h>

    #include "den_index.h"
    #include "den_index_cache.h"
    #include "den_model_library.h"

    struct memory
    {
        const unsigned char *bytes;
        size_t length;
    };

    static int memory_read(void *context, uint64_t offset, void *buffer,
                           size_t length)
    {
        struct memory *memory = (struct memory *)context;
        if (memory == NULL || buffer == NULL)
            return DEN_INDEX_ERR_ARGUMENT;
        if (offset > memory->length || memory->length - (size_t)offset < length)
            return DEN_INDEX_ERR_IO;
        memcpy(buffer, memory->bytes + (size_t)offset, length);
        return DEN_INDEX_OK;
    }

    struct text
    {
        char *bytes;
        size_t used;
        size_t capacity;
        int failed;
    };

    static void appendf(struct text *text, const char *format, ...)
    {
        va_list arguments;
        int written;

        if (text->failed != 0)
            return;
        va_start(arguments, format);
        written = vsnprintf(text->bytes + text->used,
                            text->capacity - text->used, format, arguments);
        va_end(arguments);
        if (written < 0 || (size_t)written >= text->capacity - text->used)
        {
            text->failed = 1;
            return;
        }
        text->used += (size_t)written;
    }

    static char *read_file(const char *path, size_t *length)
    {
        FILE *file;
        long size;
        char *data;

        *length = 0;
        file = fopen(path, "rb");
        if (file == NULL)
            return NULL;
        if (fseek(file, 0, SEEK_END) != 0)
        {
            fclose(file);
            return NULL;
        }
        size = ftell(file);
        if (size < 0)
        {
            fclose(file);
            return NULL;
        }
        rewind(file);
        data = (char *)malloc((size_t)size + 1u);
        if (data == NULL)
        {
            fclose(file);
            return NULL;
        }
        if (fread(data, 1, (size_t)size, file) != (size_t)size)
        {
            free(data);
            fclose(file);
            return NULL;
        }
        data[size] = '\0';
        fclose(file);
        *length = (size_t)size;
        return data;
    }

    static int failure(const char *what)
    {
        fprintf(stderr, "verify: %s\n", what);
        return 1;
    }

    int main(int argc, char **argv)
    {
        static uint8_t pages[8u * DEN_INDEX_PAGE_BYTES];
        static uint32_t tags[8u];
        struct memory memory;
        struct den_index index;
        struct den_index_cache cache;
        struct den_model_library library;
        struct den_model_library_counts counts;
        struct den_index_record record;
        struct den_index_anchor anchor;
        struct den_model_library_view view;
        struct den_model_library_entry entry;
        struct text out;
        char *bytes;
        char *expected;
        char path[1024];
        char artist[1024];
        char album[1024];
        char title[1024];
        size_t length = 0;
        size_t expected_length = 0;
        size_t at;
        uint32_t number;
        uint32_t bucket;
        uint32_t format;
        uint32_t letter;
        uint32_t entry_index;
        int rc;
        int status;

        if (argc != 3)
            return failure("usage: verify <index> <expected>");

        bytes = read_file(argv[1], &length);
        expected = read_file(argv[2], &expected_length);
        if (bytes == NULL || expected == NULL)
            return failure("an input file could not be read");

        memory.bytes = (const unsigned char *)bytes;
        memory.length = length;
        if (den_index_open(&index, memory_read, &memory,
                           (uint64_t)length) != DEN_INDEX_OK)
            return failure("den_index_open refused the index");
        if (den_index_cache_init(&cache, pages, tags, 8u) != DEN_INDEX_OK)
            return failure("den_index_cache_init refused the buffers");
        if (den_model_library_open(&library, &index, &cache) !=
            DEN_MODEL_LIBRARY_OK)
            return failure("den_model_library_open refused the index");
        if (den_model_library_counts(&library, &counts) != DEN_MODEL_LIBRARY_OK)
            return failure("den_model_library_counts refused");

        out.capacity = expected_length + 4096u;
        out.bytes = (char *)malloc(out.capacity);
        out.used = 0;
        out.failed = 0;
        if (out.bytes == NULL)
            return failure("the canonical text buffer could not be allocated");

        appendf(&out, "TRACKS %u\n", counts.tracks);
        appendf(&out, "ARTISTS %u\n", counts.artists);
        appendf(&out, "ALBUMS %u\n", counts.albums);
        appendf(&out, "FORMATS");
        for (format = 0; format < DEN_MODEL_LIBRARY_FORMAT_COUNT; ++format)
            appendf(&out, " %u", counts.formats[format]);
        appendf(&out, "\n");

        for (number = 0; number < counts.tracks; ++number)
        {
            rc = den_index_record(&index, &cache, number, &record);
            if (rc != DEN_INDEX_OK)
                return failure("a record could not be read");
            if (den_index_text(&index, &cache, record.path_offset, path,
                               sizeof path) != DEN_INDEX_OK ||
                den_index_text(&index, &cache, record.artist_offset, artist,
                               sizeof artist) != DEN_INDEX_OK ||
                den_index_text(&index, &cache, record.album_offset, album,
                               sizeof album) != DEN_INDEX_OK ||
                den_index_text(&index, &cache, record.title_offset, title,
                               sizeof title) != DEN_INDEX_OK)
                return failure("a record's text could not be read");
            appendf(&out, "REC %u|%s|%s|%s|%s|%u|%u|%u|%u|%u|%u|%016llx\n",
                    number, path, artist, album, title,
                    (unsigned)record.track, (unsigned)record.disc,
                    (unsigned)record.year, (unsigned)record.duration_ms,
                    (unsigned)record.format, (unsigned)record.bitrate,
                    (unsigned long long)record.content_hash);
            if ((record.flags & DEN_INDEX_FLAG_SEEK_TABLE) != 0u)
            {
                uint64_t seek_pos[DEN_INDEX_SEEK_ANCHORS];
                unsigned int ai;
                for (ai = 0u; ai < DEN_INDEX_SEEK_ANCHORS; ++ai)
                {
                    rc = den_index_seek_anchor(&index, &cache, number, ai,
                                               &seek_pos[ai]);
                    if (rc != DEN_INDEX_OK)
                        return failure("den_index_seek_anchor refused a flagged track");
                }
                appendf(&out, "SEEK %u", number);
                for (ai = 0u; ai < DEN_INDEX_SEEK_ANCHORS; ++ai)
                    appendf(&out, "|%llu", (unsigned long long)seek_pos[ai]);
                appendf(&out, "\n");
            }
            else
            {
                uint64_t unused = 0u;
                if (den_index_seek_anchor(&index, &cache, number, 0u, &unused) !=
                    DEN_INDEX_ERR_NO_SEEK_TABLE)
                    return failure("expected DEN_INDEX_ERR_NO_SEEK_TABLE");
            }
        }

        for (bucket = 0; bucket < DEN_INDEX_ANCHOR_COUNT; ++bucket)
        {
            rc = den_index_anchor(&index, bucket, &anchor);
            if (rc != DEN_INDEX_OK)
                return failure("an anchor could not be read");
            appendf(&out, "ANCHOR %u|%u|%u\n", bucket,
                    (unsigned)anchor.first, (unsigned)anchor.count);
        }
        appendf(&out, "END\n");

        if (out.failed != 0)
            return failure("the canonical text did not fit its buffer");

        /* The artist walk, as §4.3's Artists screen makes it: every entry is a
         * run of one artist id, the runs are contiguous and they cover every
         * record. The ladder is then held to §6.2's rule against the same runs. */
        {
            uint32_t *firsts = (uint32_t *)malloc(
                sizeof(uint32_t) * (counts.artists + 1u));
            uint32_t previous = 0;
            uint32_t total = 0;
            uint32_t seen = 0;

            if (firsts == NULL)
                return failure("the artist run buffer could not be allocated");

            status = den_model_library_begin(&library, DEN_MODEL_LIBRARY_ARTISTS,
                                             &view);
            if (status != DEN_MODEL_LIBRARY_OK)
                return failure("the artist list did not begin");

            while ((status = den_model_library_next(&library, &view,
                                                    &entry)) == 1)
            {
                if (seen >= counts.artists)
                    return failure("more artist entries than the counted runs");
                if (entry.first != previous)
                    return failure("artist entries are not contiguous");
                if (entry.tracks == 0u)
                    return failure("an artist entry holds no tracks");
                firsts[seen] = entry.first;
                previous = entry.first + entry.tracks;
                total += entry.tracks;
                ++seen;
            }
            if (status != 0)
                return failure("the artist walk failed");
            if (seen != counts.artists)
                return failure("fewer artist entries than the counted runs");
            if (total != counts.tracks)
                return failure("the artist runs do not cover every record");

            for (letter = 0; letter < 26u; ++letter)
            {
                uint32_t wanted = 0;

                rc = den_index_anchor(&index, letter, &anchor);
                if (rc != DEN_INDEX_OK)
                    return failure("a letter anchor could not be read");
                while (wanted < counts.artists &&
                       firsts[wanted] < anchor.first)
                    ++wanted;
                if (wanted == counts.artists)
                {
                    if (counts.artists == 0u)
                        return failure("the ladder has no artist to answer with");
                    wanted = counts.artists - 1u;
                }
                rc = den_model_library_letter_entry(
                    &library, (char)('A' + (int)letter), &entry_index);
                if (rc != DEN_MODEL_LIBRARY_OK)
                    return failure("letter_entry refused a letter");
                if (entry_index != wanted)
                {
                    fprintf(stderr,
                            "verify: ladder %c is %u, expected %u\n",
                            (char)('A' + (int)letter), (unsigned)entry_index,
                            (unsigned)wanted);
                    return 1;
                }
            }
            free(firsts);
        }

        /* The album walk, as §4.3's Albums screen makes it: one entry per album
         * id, contiguous, covering every record. A multi-disc album is one entry
         * because the writer gave its discs one album id (§4.9). */
        {
            uint32_t previous = 0;
            uint32_t total = 0;
            uint32_t seen = 0;

            status = den_model_library_begin(&library, DEN_MODEL_LIBRARY_ALBUMS,
                                             &view);
            if (status != DEN_MODEL_LIBRARY_OK)
                return failure("the album list did not begin");

            while ((status = den_model_library_next(&library, &view,
                                                    &entry)) == 1)
            {
                if (seen >= counts.albums)
                    return failure("more album entries than the counted runs");
                if (entry.first != previous)
                    return failure("album entries are not contiguous");
                if (entry.tracks == 0u)
                    return failure("an album entry holds no tracks");
                previous = entry.first + entry.tracks;
                total += entry.tracks;
                ++seen;
            }
            if (status != 0)
                return failure("the album walk failed");
            if (seen != counts.albums)
                return failure("fewer album entries than the counted runs");
            if (total != counts.tracks)
                return failure("the album runs do not cover every record");
        }

        /* Byte-for-byte against what Swift said the tracks would decode to. */
        at = 0;
        while (at < out.used && at < expected_length &&
               out.bytes[at] == expected[at])
            ++at;
        if (at != out.used || out.used != expected_length)
        {
            size_t start = 0;
            size_t line = 0;
            size_t index_byte;

            for (index_byte = 0; index_byte < at; ++index_byte)
            {
                if (expected[index_byte] == '\n')
                {
                    ++line;
                    start = index_byte + 1u;
                }
            }
            fprintf(stderr, "verify: mismatch at line %zu, byte %zu\n",
                    line + 1u, at);
            fprintf(stderr, "  expected: %.*s\n", 100, expected + start);
            fprintf(stderr, "  decoded:  %.*s\n", 100, out.bytes + start);
            return 1;
        }

        printf("OK %u records, %u artists, %u albums\n",
               counts.tracks, counts.artists, counts.albums);
        free(out.bytes);
        free(bytes);
        free(expected);
        return 0;
    }
    """#
}
