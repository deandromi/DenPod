// DenPod companion tests — smart library archive & museum PDF booklet exporter.
//
// Covers the mixtape and time-capsule entry points end to end: folder
// contents, the extended M3U, the SHA-256 manifest, symlink and traversal
// refusal, missing-audio accounting, option toggles, and the PDF booklet
// itself — verified as genuine `%PDF-` bytes, opened through CGPDFDocument,
// paginated for 40 tracks, and rasterized back to pixels to prove the museum
// palette, the cover-art orientation and the page footers actually render.

import CoreGraphics
import CoreText
import Foundation
import ImageIO
import XCTest
@testable import DenPodCompanion

final class ArchiveExporterTests: XCTestCase {

    // MARK: - fixtures

    private func makeTempDirectory(_ label: String) throws -> URL {
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent("ArchiveExporterTests-\(label)-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
        return url
    }

    /// Deterministic pseudo-audio bytes; the exporter copies but never decodes.
    private func writeAudioFile(in directory: URL, name: String,
                                byteCount: Int = 1024) throws -> URL {
        let seed = name.utf8.reduce(0) { ($0 &* 31) &+ UInt8($1) }
        var data = Data()
        data.reserveCapacity(byteCount)
        for index in 0..<byteCount {
            data.append(UInt8(truncatingIfNeeded: index &* 17 &+ Int(seed)))
        }
        let url = directory.appendingPathComponent(name, isDirectory: false)
        try data.write(to: url)
        return url
    }

    /// A 64×64 PNG whose top half is pure red and bottom half pure blue, so a
    /// rasterized booklet page proves the cover was drawn the right way up.
    private func makeCoverPNG() throws -> Data {
        let size = 64
        let space = CGColorSpace(name: CGColorSpace.sRGB)
            ?? CGColorSpaceCreateDeviceRGB()
        let info = CGImageAlphaInfo.premultipliedLast.rawValue
            | CGBitmapInfo.byteOrder32Big.rawValue
        guard let context = CGContext(data: nil, width: size, height: size,
                                      bitsPerComponent: 8, bytesPerRow: size * 4,
                                      space: space, bitmapInfo: info) else {
            throw NSError(domain: "ArchiveExporterTests", code: 1,
                          userInfo: [NSLocalizedDescriptionKey: "no bitmap context"])
        }
        // Quartz user space is y-up: the high half is the image's top half.
        context.setFillColor(CGColor(colorSpace: space, components: [1, 0, 0, 1])!)
        context.fill(CGRect(x: 0, y: size / 2, width: size, height: size / 2))
        context.setFillColor(CGColor(colorSpace: space, components: [0, 0, 1, 1])!)
        context.fill(CGRect(x: 0, y: 0, width: size, height: size / 2))
        guard let image = context.makeImage() else {
            throw NSError(domain: "ArchiveExporterTests", code: 2,
                          userInfo: [NSLocalizedDescriptionKey: "no image"])
        }
        let data = NSMutableData()
        guard let destination = CGImageDestinationCreateWithData(
            data, "public.png" as CFString, 1, nil) else {
            throw NSError(domain: "ArchiveExporterTests", code: 3,
                          userInfo: [NSLocalizedDescriptionKey: "no PNG destination"])
        }
        CGImageDestinationAddImage(destination, image, nil)
        guard CGImageDestinationFinalize(destination) else {
            throw NSError(domain: "ArchiveExporterTests", code: 4,
                          userInfo: [NSLocalizedDescriptionKey: "PNG finalize failed"])
        }
        return data as Data
    }

    private func hashHex(_ character: Character) -> String {
        String(repeating: String(character), count: 64)
    }

    private func lowEightBytes(_ hex: String) -> UInt64 {
        ContentHash(hex)!.contentHashLow
    }

    private func directoryBytes(_ directory: URL) -> UInt64 {
        var total: UInt64 = 0
        guard let enumerator = FileManager.default.enumerator(
            at: directory, includingPropertiesForKeys: [.isRegularFileKey, .fileSizeKey],
            options: [.skipsHiddenFiles]) else { return 0 }
        for case let url as URL in enumerator {
            let values = try? url.resourceValues(forKeys: [.isRegularFileKey, .fileSizeKey])
            if values?.isRegularFile == true, let size = values?.fileSize {
                total += UInt64(max(0, size))
            }
        }
        return total
    }

    // MARK: - manifest decoding (mirrors the exported format)

    private struct TestManifestFile: Codable {
        let path: String
        let bytes: UInt64
        let sha256: String
    }

    private struct TestManifestTrack: Codable {
        let number: Int
        let title: String
        let artist: String
        let durationSeconds: Int
        let file: String?
        let missingAudio: Bool
    }

    private struct TestManifestPlaylist: Codable {
        let name: String
        let trackCount: Int
    }

    private struct TestManifest: Codable {
        let formatVersion: Int
        let kind: String
        let title: String
        let audioMode: String
        let trackCount: Int
        let exportedTrackCount: Int
        let skippedMissingAudioCount: Int
        let files: [TestManifestFile]
        let tracks: [TestManifestTrack]
        let playlists: [TestManifestPlaylist]
        let linerNoteCount: Int
        let transitionCueCount: Int
    }

    private func decodeManifest(at url: URL) throws -> TestManifest {
        try JSONDecoder().decode(TestManifest.self, from: Data(contentsOf: url))
    }

    // MARK: - PDF rasterization

    /// A PDF page rasterized at 1:1 into an sRGB bitmap. Bitmap memory is
    /// top-row-first, so PDF y maps to memory row `height - 1 - y`.
    private final class RasterizedPage {
        let context: CGContext
        let width: Int
        let height: Int
        let bytes: UnsafeMutablePointer<UInt8>

        init?(page: CGPDFPage) {
            let box = page.getBoxRect(.mediaBox)
            let width = Int(box.width)
            let height = Int(box.height)
            let space = CGColorSpace(name: CGColorSpace.sRGB)
                ?? CGColorSpaceCreateDeviceRGB()
            let info = CGImageAlphaInfo.premultipliedLast.rawValue
                | CGBitmapInfo.byteOrder32Big.rawValue
            guard let context = CGContext(data: nil, width: width, height: height,
                                          bitsPerComponent: 8, bytesPerRow: width * 4,
                                          space: space, bitmapInfo: info),
                  let base = context.data else {
                return nil
            }
            context.drawPDFPage(page)
            self.context = context
            self.width = width
            self.height = height
            self.bytes = base.bindMemory(to: UInt8.self, capacity: width * height * 4)
        }

        func pixel(pdfX: Int, pdfY: Int) -> (Int, Int, Int) {
            let row = height - 1 - pdfY
            guard pdfX >= 0 && pdfX < width && row >= 0 && row < height else {
                return (-1, -1, -1)
            }
            let index = (row * width + pdfX) * 4
            return (Int(bytes[index]), Int(bytes[index + 1]), Int(bytes[index + 2]))
        }

        /// Calls `body(red, green, blue, pdfX, pdfY)` for every pixel.
        func scan(_ body: (Int, Int, Int, Int, Int) -> Void) {
            for row in 0..<height {
                let pdfY = height - 1 - row
                for column in 0..<width {
                    let index = (row * width + column) * 4
                    body(Int(bytes[index]), Int(bytes[index + 1]),
                         Int(bytes[index + 2]), column, pdfY)
                }
            }
        }
    }

    private func assertColorNear(_ color: (Int, Int, Int),
                                 _ expected: (Int, Int, Int),
                                 tolerance: Int,
                                 _ message: String,
                                 file: StaticString = #filePath, line: UInt = #line) {
        XCTAssertTrue(abs(color.0 - expected.0) <= tolerance
            && abs(color.1 - expected.1) <= tolerance
            && abs(color.2 - expected.2) <= tolerance,
            "\(message): got \(color), expected \(expected) ±\(tolerance)",
            file: file, line: line)
    }

    // MARK: - mixtape export

    func testMixtapeExportProducesSelfContainedFolder() throws {
        let temp = try makeTempDirectory("mixtape")
        defer { try? FileManager.default.removeItem(at: temp) }
        let sources = temp.appendingPathComponent("sources", isDirectory: true)
        try FileManager.default.createDirectory(at: sources, withIntermediateDirectories: true)

        let hashA1 = hashHex("a")
        let hashA2 = hashHex("b")
        let hashB1 = hashHex("c")
        let hashB2 = hashHex("d")
        let fileA1 = try writeAudioFile(in: sources, name: "a1.mp3", byteCount: 2048)
        let fileA2 = try writeAudioFile(in: sources, name: "a2.mp3", byteCount: 1024)
        let fileB1 = try writeAudioFile(in: sources, name: "b1.mp3", byteCount: 4096)
        let fileB2 = try writeAudioFile(in: sources, name: "b2.mp3", byteCount: 512)
        let cover = try makeCoverPNG()

        let mixtape = MixtapeDocument(
            id: "tape-1",
            title: "Rainy Sunday",
            personalMessage: "For the drive home.\nPlay it loud.",
            theme: .terracotta,
            length: .c60,
            sideA: [
                MixtapeTrackSpec(title: "First Light", artist: "The Cartographers",
                                 album: "Meridian", durationSeconds: 214,
                                 contentHashHex: hashA1,
                                 transitionNote: "let the tail ring out"),
                MixtapeTrackSpec(title: "Paper Boats", artist: "The Cartographers",
                                 album: "Meridian", durationSeconds: 187,
                                 contentHashHex: hashA2),
            ],
            sideB: [
                MixtapeTrackSpec(title: "Northbound", artist: "Aster",
                                 album: "Long Way Down", durationSeconds: 243,
                                 contentHashHex: hashB1),
                MixtapeTrackSpec(title: "Last Stop", artist: "Aster",
                                 album: "Long Way Down", durationSeconds: 201,
                                 contentHashHex: hashB2),
            ])
        let inputs = [
            ArchiveTrackInput(year: 1998, trackNote: "the one that started it",
                              sourceURL: fileA1, coverImageData: cover,
                              sonicLabel: "Energetic"),
            ArchiveTrackInput(year: 1998, sourceURL: fileA2),
            ArchiveTrackInput(year: 2003, trackNote: "for M.", sourceURL: fileB1),
            ArchiveTrackInput(year: 2003, sourceURL: fileB2),
        ]
        let cue = TransitionCue(fromHash: lowEightBytes(hashA1),
                                toHash: lowEightBytes(hashA2),
                                style: .softCrossfade, crossfadeMS: 1200,
                                reason: "gentle overlap")

        let destination = temp.appendingPathComponent("Rainy Sunday Archive",
                                                      isDirectory: true)
        let result = try ArchiveExporter().export(mixtape: mixtape, tracks: inputs,
                                                  transitionCues: [cue],
                                                  to: destination)

        // Counts and locations.
        XCTAssertEqual(result.exportedTrackCount, 4)
        XCTAssertEqual(result.skippedMissingAudioCount, 0)
        XCTAssertEqual(result.outputDirectory.standardizedFileURL,
                       destination.standardizedFileURL)
        XCTAssertNotNil(result.pdfURL)
        XCTAssertNotNil(result.m3uURL)
        XCTAssertNotNil(result.manifestURL)

        // Folder contents.
        let manager = FileManager.default
        let rootItems = try manager.contentsOfDirectory(atPath: destination.path).sorted()
        XCTAssertEqual(rootItems, ["Audio", "Booklet.pdf", "archive-manifest.json",
                                   "liner-notes.txt", "playlist.m3u",
                                   "transitions.json"])
        let audioDirectory = destination.appendingPathComponent("Audio", isDirectory: true)
        let audioItems = try manager.contentsOfDirectory(atPath: audioDirectory.path).sorted()
        XCTAssertEqual(audioItems, [
            "01 - The Cartographers - First Light.mp3",
            "02 - The Cartographers - Paper Boats.mp3",
            "03 - Aster - Northbound.mp3",
            "04 - Aster - Last Stop.mp3",
        ])
        // Copied bytes are the source bytes.
        XCTAssertEqual(
            try Data(contentsOf: audioDirectory
                .appendingPathComponent("01 - The Cartographers - First Light.mp3")),
            try Data(contentsOf: fileA1))

        // The extended M3U.
        let m3u = try String(contentsOf: result.m3uURL!, encoding: .utf8)
        XCTAssertTrue(m3u.hasPrefix("#EXTM3U\n"))
        XCTAssertTrue(m3u.contains("#EXT-X-VERSION:3"))
        XCTAssertTrue(m3u.contains("#PLAYLIST:Rainy Sunday"))
        XCTAssertTrue(m3u.contains("# Side A"))
        XCTAssertTrue(m3u.contains("# Side B"))
        XCTAssertTrue(m3u.contains("#EXTINF:214,The Cartographers - First Light"))
        XCTAssertTrue(m3u.contains("#EXTINF:201,Aster - Last Stop"))
        XCTAssertTrue(m3u.contains("Audio/01 - The Cartographers - First Light.mp3"))
        // Every path line resolves to a real file inside the archive.
        for line in m3u.split(separator: "\n") where !line.hasPrefix("#") {
            let resolved = destination.appendingPathComponent(String(line))
                .standardizedFileURL
            XCTAssertTrue(resolved.path.hasPrefix(
                destination.standardizedFileURL.path + "/"),
                "path \(line) escapes the archive")
            XCTAssertTrue(manager.fileExists(atPath: resolved.path),
                          "path \(line) does not exist")
        }

        // Liner notes text.
        let notes = try String(contentsOf: destination
            .appendingPathComponent("liner-notes.txt"), encoding: .utf8)
        XCTAssertTrue(notes.contains("Rainy Sunday"))
        XCTAssertTrue(notes.contains("For the drive home."))
        XCTAssertTrue(notes.contains("Side A"))
        XCTAssertTrue(notes.contains("Side B"))
        XCTAssertTrue(notes.contains("the one that started it"))
        XCTAssertTrue(notes.contains("let the tail ring out"))
        XCTAssertTrue(notes.contains("cue: → soft crossfade 1200 ms — gentle overlap"))
        XCTAssertTrue(notes.contains("Audio/01 - The Cartographers - First Light.mp3"))

        // transitions.json carries the plan, versioned.
        let transitionsData = try Data(contentsOf: destination
            .appendingPathComponent("transitions.json"))
        let transitions = try JSONSerialization.jsonObject(with: transitionsData)
            as? [String: Any]
        XCTAssertEqual(transitions?["formatVersion"] as? Int, 1)
        let cues = transitions?["cues"] as? [[String: Any]]
        XCTAssertEqual(cues?.count, 1)
        XCTAssertEqual(cues?.first?["style"] as? String, "softCrossfade")
        XCTAssertEqual(cues?.first?["crossfadeMS"] as? Int, 1200)
        XCTAssertEqual(cues?.first?["reason"] as? String, "gentle overlap")

        // The manifest: versioned, checksummed, and truthful.
        let manifest = try decodeManifest(at: result.manifestURL!)
        XCTAssertEqual(manifest.formatVersion, 1)
        XCTAssertEqual(manifest.kind, "mixtape")
        XCTAssertEqual(manifest.title, "Rainy Sunday")
        XCTAssertEqual(manifest.audioMode, "copyAudio")
        XCTAssertEqual(manifest.trackCount, 4)
        XCTAssertEqual(manifest.exportedTrackCount, 4)
        XCTAssertEqual(manifest.skippedMissingAudioCount, 0)
        XCTAssertEqual(manifest.transitionCueCount, 1)
        XCTAssertEqual(manifest.files.count, 8) // 4 audio + m3u + notes + transitions + pdf
        for file in manifest.files {
            let url = destination.appendingPathComponent(file.path)
            XCTAssertEqual(try ContentHash.of(fileAt: url).hex, file.sha256,
                           "checksum mismatch for \(file.path)")
            let size = (try? url.resourceValues(forKeys: [URLResourceKey.fileSizeKey]))?
                .fileSize ?? 0
            XCTAssertEqual(UInt64(max(0, size)), file.bytes,
                           "byte count mismatch for \(file.path)")
        }
        XCTAssertEqual(manifest.tracks.count, 4)
        XCTAssertEqual(manifest.tracks[0].number, 1)
        XCTAssertEqual(manifest.tracks[0].file,
                       "Audio/01 - The Cartographers - First Light.mp3")
        XCTAssertFalse(manifest.tracks[0].missingAudio)
        XCTAssertEqual(manifest.tracks[0].durationSeconds, 214)

        // totalBytes is every byte in the folder, manifest included.
        XCTAssertEqual(result.totalBytes, directoryBytes(destination))

        // The booklet: genuine PDF bytes, opens cleanly, cover + tracklist.
        let pdfData = try Data(contentsOf: result.pdfURL!)
        XCTAssertTrue(pdfData.prefix(5) == Data("%PDF-".utf8))
        guard let document = CGPDFDocument(result.pdfURL! as CFURL) else {
            return XCTFail("Booklet.pdf does not open via CGPDFDocument")
        }
        XCTAssertGreaterThanOrEqual(document.numberOfPages, 2)
    }

    func testPDFBookletPaginatesForManyTracks() throws {
        let temp = try makeTempDirectory("many")
        defer { try? FileManager.default.removeItem(at: temp) }

        var sideA: [MixtapeTrackSpec] = []
        var sideB: [MixtapeTrackSpec] = []
        for index in 0..<40 {
            let spec = MixtapeTrackSpec(
                title: "Track \(index + 1)", artist: "Artist \(index % 5)",
                album: "The Long Player", durationSeconds: 180 + index,
                contentHashHex: hashHex("a"))
            if index < 20 { sideA.append(spec) } else { sideB.append(spec) }
        }
        let mixtape = MixtapeDocument(title: "Long Player", sideA: sideA, sideB: sideB)
        let inputs = (0..<40).map { index in
            ArchiveTrackInput(year: 1990 + index % 10,
                              trackNote: "note number \(index + 1) for the booklet")
        }

        let destination = temp.appendingPathComponent("archive", isDirectory: true)
        let result = try ArchiveExporter().export(
            mixtape: mixtape, tracks: inputs, to: destination,
            options: ArchiveExportOptions(audioMode: .noAudio))

        XCTAssertEqual(result.exportedTrackCount, 0)
        XCTAssertEqual(result.skippedMissingAudioCount, 0)
        XCTAssertNil(result.m3uURL)
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: destination.appendingPathComponent("playlist.m3u").path))
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: destination.appendingPathComponent("Audio").path))

        let pdfData = try Data(contentsOf: result.pdfURL!)
        XCTAssertTrue(pdfData.prefix(5) == Data("%PDF-".utf8))
        guard let document = CGPDFDocument(result.pdfURL! as CFURL) else {
            return XCTFail("Booklet.pdf does not open via CGPDFDocument")
        }
        // 40 noted tracks cannot fit one tracklist page: cover + several body
        // pages, each a genuine A4 page.
        XCTAssertGreaterThanOrEqual(document.numberOfPages, 3)
        for pageNumber in 1...document.numberOfPages {
            guard let page = document.page(at: pageNumber) else {
                return XCTFail("page \(pageNumber) missing")
            }
            let box = page.getBoxRect(.mediaBox)
            XCTAssertEqual(box.width, 595.28, accuracy: 0.5)
            XCTAssertEqual(box.height, 841.89, accuracy: 0.5)
        }
        // The manifest still counts every track even with no audio plan.
        let manifest = try decodeManifest(at: result.manifestURL!)
        XCTAssertEqual(manifest.trackCount, 40)
        XCTAssertEqual(manifest.audioMode, "noAudio")
    }

    // MARK: - destination safety

    func testSymlinkDestinationIsRefused() throws {
        let temp = try makeTempDirectory("symlink")
        defer { try? FileManager.default.removeItem(at: temp) }
        let manager = FileManager.default

        let real = temp.appendingPathComponent("real", isDirectory: true)
        try manager.createDirectory(at: real, withIntermediateDirectories: true)
        let link = temp.appendingPathComponent("link", isDirectory: true)
        try manager.createSymbolicLink(at: link, withDestinationURL: real)

        let mixtape = MixtapeDocument(title: "T", sideA: [
            MixtapeTrackSpec(title: "A", artist: "B", durationSeconds: 60),
        ])
        XCTAssertThrowsError(try ArchiveExporter().export(mixtape: mixtape,
                                                          tracks: [], to: link)) { error in
            XCTAssertEqual(error as? ArchiveExporterError,
                           .symlinkRefused(link.standardizedFileURL.path))
        }
        // Nothing was written through the link.
        XCTAssertEqual(try manager.contentsOfDirectory(atPath: real.path), [])

        // A dangling symlink is refused too, not treated as absent.
        let dangling = temp.appendingPathComponent("dangling", isDirectory: true)
        try manager.createSymbolicLink(at: dangling,
                                       withDestinationURL: temp
            .appendingPathComponent("nowhere", isDirectory: true))
        XCTAssertThrowsError(try ArchiveExporter().export(mixtape: mixtape,
                                                          tracks: [], to: dangling)) { error in
            guard case ArchiveExporterError.symlinkRefused = error else {
                return XCTFail("expected symlinkRefused, got \(error)")
            }
        }
    }

    func testExistingDestinationIsRefused() throws {
        let temp = try makeTempDirectory("existing")
        defer { try? FileManager.default.removeItem(at: temp) }
        let manager = FileManager.default
        let mixtape = MixtapeDocument(title: "T", sideA: [
            MixtapeTrackSpec(title: "A", artist: "B", durationSeconds: 60),
        ])

        let existingDirectory = temp.appendingPathComponent("dir", isDirectory: true)
        try manager.createDirectory(at: existingDirectory, withIntermediateDirectories: true)
        XCTAssertThrowsError(try ArchiveExporter().export(mixtape: mixtape, tracks: [],
                                                          to: existingDirectory)) { error in
            XCTAssertEqual(error as? ArchiveExporterError,
                           .destinationExistsOrInvalid(
                            existingDirectory.standardizedFileURL.path))
        }

        let existingFile = temp.appendingPathComponent("file", isDirectory: false)
        try Data("x".utf8).write(to: existingFile)
        XCTAssertThrowsError(try ArchiveExporter().export(mixtape: mixtape, tracks: [],
                                                          to: existingFile)) { error in
            XCTAssertEqual(error as? ArchiveExporterError,
                           .destinationExistsOrInvalid(
                            existingFile.standardizedFileURL.path))
        }
    }

    func testEmptyArchiveIsRefusedAndLeavesNoDirectory() throws {
        let temp = try makeTempDirectory("empty")
        defer { try? FileManager.default.removeItem(at: temp) }
        let destination = temp.appendingPathComponent("archive", isDirectory: true)

        let emptyMixtape = MixtapeDocument(title: "Nothing")
        XCTAssertThrowsError(try ArchiveExporter().export(mixtape: emptyMixtape,
                                                          tracks: [], to: destination)) { error in
            XCTAssertEqual(error as? ArchiveExporterError, .emptyArchive)
        }
        XCTAssertFalse(FileManager.default.fileExists(atPath: destination.path))

        let emptyCapsule = TimeCapsuleSnapshot(
            id: "cap", label: "Empty", capturedAtUnixSeconds: 1_700_000_000,
            tracks: [], playlists: [], listeningPlayCount: 0, notes: [])
        XCTAssertThrowsError(try ArchiveExporter().export(timeCapsule: emptyCapsule,
                                                          tracks: [], to: destination)) { error in
            XCTAssertEqual(error as? ArchiveExporterError, .emptyArchive)
        }
        XCTAssertFalse(FileManager.default.fileExists(atPath: destination.path))
    }

    // MARK: - filename sanitization

    func testFilenameSanitizationRefusesTraversal() throws {
        let temp = try makeTempDirectory("sanitize")
        defer { try? FileManager.default.removeItem(at: temp) }
        let sources = temp.appendingPathComponent("sources", isDirectory: true)
        try FileManager.default.createDirectory(at: sources, withIntermediateDirectories: true)
        let audio = try writeAudioFile(in: sources, name: "evil.mp3", byteCount: 256)

        let mixtape = MixtapeDocument(title: "T", sideA: [
            MixtapeTrackSpec(title: "../evil", artist: "../../etc", durationSeconds: 60),
            MixtapeTrackSpec(title: "..", artist: "a/b\\c:d", durationSeconds: 60),
            MixtapeTrackSpec(title: "Normal Song", artist: "Art\nist", durationSeconds: 60),
            MixtapeTrackSpec(title: "Vol. 1 .. Mix", artist: "DJ", durationSeconds: 60),
        ])
        let inputs = (0..<4).map { _ in ArchiveTrackInput(sourceURL: audio) }
        let destination = temp.appendingPathComponent("archive", isDirectory: true)
        let result = try ArchiveExporter().export(
            mixtape: mixtape, tracks: inputs, to: destination,
            options: ArchiveExportOptions(includePDFBooklet: false))

        let audioDirectory = destination.appendingPathComponent("Audio", isDirectory: true)
        let names = try FileManager.default.contentsOfDirectory(atPath: audioDirectory.path)
            .sorted()
        XCTAssertEqual(names.count, 4)
        for name in names {
            XCTAssertFalse(name.contains("/"), "separator survived in \(name)")
            XCTAssertFalse(name.contains("\\"), "backslash survived in \(name)")
            XCTAssertFalse(name.contains(".."), "dot-dot survived in \(name)")
            XCTAssertFalse(name.hasPrefix("."), "hidden file produced: \(name)")
            XCTAssertFalse(name == "." || name == "..")
        }
        // Deterministic numbering keeps every name unique and sorted in order.
        XCTAssertEqual(names[0].prefix(2), "01")
        XCTAssertEqual(names[1].prefix(2), "02")
        XCTAssertEqual(names[2].prefix(2), "03")
        XCTAssertEqual(names[3].prefix(2), "04")
        // Single dots in ordinary names survive; only runs collapse (".." → ".").
        XCTAssertTrue(names.contains { $0.contains("Vol. 1 . Mix") },
                      "single dots should survive and dot runs collapse: \(names)")
        // Nothing escaped the archive: the temp root holds only what we made.
        let rootItems = try FileManager.default.contentsOfDirectory(atPath: temp.path)
            .sorted()
        XCTAssertEqual(rootItems, ["archive", "sources"])
        // The M3U path lines carry no traversal and resolve inside the archive.
        // (The #EXTINF display metadata keeps the real, human-readable names,
        // exactly as MixtapeStudio.renderM3U writes them.)
        let m3u = try String(contentsOf: result.m3uURL!, encoding: .utf8)
        for line in m3u.split(separator: "\n") where !line.hasPrefix("#") {
            XCTAssertTrue(line.hasPrefix("Audio/"), "unexpected path \(line)")
            XCTAssertFalse(line.contains(".."), "path \(line) traverses")
            let resolved = destination.appendingPathComponent(String(line))
                .standardizedFileURL
            XCTAssertTrue(resolved.path.hasPrefix(
                destination.standardizedFileURL.path + "/"))
            XCTAssertTrue(FileManager.default.fileExists(atPath: resolved.path))
        }
    }

    // MARK: - audio modes and missing audio

    func testMissingAudioIsSkippedAndCounted() throws {
        let temp = try makeTempDirectory("missing")
        defer { try? FileManager.default.removeItem(at: temp) }
        let sources = temp.appendingPathComponent("sources", isDirectory: true)
        try FileManager.default.createDirectory(at: sources, withIntermediateDirectories: true)
        let present = try writeAudioFile(in: sources, name: "present.mp3")

        let mixtape = MixtapeDocument(title: "T", sideA: [
            MixtapeTrackSpec(title: "Here", artist: "A", durationSeconds: 60),
            MixtapeTrackSpec(title: "No Source", artist: "A", durationSeconds: 60),
            MixtapeTrackSpec(title: "Gone", artist: "A", durationSeconds: 60),
        ])
        let inputs = [
            ArchiveTrackInput(sourceURL: present),
            ArchiveTrackInput(), // no sourceURL at all
            ArchiveTrackInput(sourceURL: sources.appendingPathComponent("gone.mp3")),
        ]
        let destination = temp.appendingPathComponent("archive", isDirectory: true)
        let result = try ArchiveExporter().export(
            mixtape: mixtape, tracks: inputs, to: destination,
            options: ArchiveExportOptions(includePDFBooklet: false))

        XCTAssertEqual(result.exportedTrackCount, 1)
        XCTAssertEqual(result.skippedMissingAudioCount, 2)

        let audioDirectory = destination.appendingPathComponent("Audio", isDirectory: true)
        let names = try FileManager.default.contentsOfDirectory(atPath: audioDirectory.path)
        XCTAssertEqual(names, ["01 - A - Here.mp3"])

        let m3u = try String(contentsOf: result.m3uURL!, encoding: .utf8)
        XCTAssertEqual(m3u.filter { $0 == "\n" }.count > 0, true)
        XCTAssertTrue(m3u.contains("#EXTINF:60,A - Here"))
        XCTAssertFalse(m3u.contains("No Source"))
        XCTAssertFalse(m3u.contains("Gone"))

        let manifest = try decodeManifest(at: result.manifestURL!)
        XCTAssertEqual(manifest.trackCount, 3)
        XCTAssertEqual(manifest.exportedTrackCount, 1)
        XCTAssertEqual(manifest.skippedMissingAudioCount, 2)
        XCTAssertEqual(manifest.tracks[0].missingAudio, false)
        XCTAssertEqual(manifest.tracks[1].missingAudio, true)
        XCTAssertNil(manifest.tracks[1].file)
        XCTAssertEqual(manifest.tracks[2].missingAudio, true)

        let notes = try String(contentsOf: destination
            .appendingPathComponent("liner-notes.txt"), encoding: .utf8)
        XCTAssertTrue(notes.contains("[audio not included]"))
    }

    func testM3URelativePathsOnlyModeReferencesSources() throws {
        let temp = try makeTempDirectory("relative")
        defer { try? FileManager.default.removeItem(at: temp) }
        let sources = temp.appendingPathComponent("sources", isDirectory: true)
        try FileManager.default.createDirectory(at: sources, withIntermediateDirectories: true)
        let fileA = try writeAudioFile(in: sources, name: "a.flac")
        let fileB = try writeAudioFile(in: sources, name: "b.flac")

        let mixtape = MixtapeDocument(title: "T", sideA: [
            MixtapeTrackSpec(title: "One", artist: "A", durationSeconds: 61),
            MixtapeTrackSpec(title: "Two", artist: "A", durationSeconds: 62),
            MixtapeTrackSpec(title: "Three", artist: "A", durationSeconds: 63),
        ])
        let inputs = [
            ArchiveTrackInput(sourceURL: fileA),
            ArchiveTrackInput(sourceURL: fileB),
            ArchiveTrackInput(), // no source: skipped in this mode too
        ]
        let destination = temp.appendingPathComponent("archive", isDirectory: true)
        let result = try ArchiveExporter().export(
            mixtape: mixtape, tracks: inputs, to: destination,
            options: ArchiveExportOptions(audioMode: .m3uRelativePathsOnly,
                                          includePDFBooklet: false))

        XCTAssertEqual(result.exportedTrackCount, 2)
        XCTAssertEqual(result.skippedMissingAudioCount, 1)
        // No audio was copied.
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: destination.appendingPathComponent("Audio").path))

        let m3u = try String(contentsOf: result.m3uURL!, encoding: .utf8)
        XCTAssertTrue(m3u.contains("#EXTINF:61,A - One"))
        XCTAssertTrue(m3u.contains("#EXTINF:62,A - Two"))
        XCTAssertFalse(m3u.contains("Three"))
        // The relative paths resolve back to the source files.
        var pathLines: [String] = []
        for line in m3u.split(separator: "\n") where !line.hasPrefix("#") {
            pathLines.append(String(line))
        }
        XCTAssertEqual(pathLines.count, 2)
        let resolvedA = destination.appendingPathComponent(pathLines[0]).standardizedFileURL
        XCTAssertEqual(resolvedA, fileA.standardizedFileURL)
        let resolvedB = destination.appendingPathComponent(pathLines[1]).standardizedFileURL
        XCTAssertEqual(resolvedB, fileB.standardizedFileURL)

        // The manifest lists no audio files: nothing was copied.
        let manifest = try decodeManifest(at: result.manifestURL!)
        XCTAssertEqual(manifest.audioMode, "m3uRelativePathsOnly")
        XCTAssertTrue(manifest.files.allSatisfy { !$0.path.hasPrefix("Audio/") })
    }

    /// L14: in `.m3uRelativePathsOnly` mode, a vanished source file must be
    /// counted as skipped rather than writing a broken path into the M3U.
    func testM3URelativePathsOnlySkipsVanishedSource() throws {
        let temp = try makeTempDirectory("m3u-vanished")
        defer { try? FileManager.default.removeItem(at: temp) }
        let sources = temp.appendingPathComponent("sources", isDirectory: true)
        try FileManager.default.createDirectory(at: sources, withIntermediateDirectories: true)
        let present = try writeAudioFile(in: sources, name: "present.mp3")
        let vanished = sources.appendingPathComponent("vanished.mp3")

        let mixtape = MixtapeDocument(title: "T", sideA: [
            MixtapeTrackSpec(title: "Here", artist: "A", durationSeconds: 60),
            MixtapeTrackSpec(title: "Gone", artist: "A", durationSeconds: 60),
        ])
        let inputs = [
            ArchiveTrackInput(sourceURL: present),
            ArchiveTrackInput(sourceURL: vanished), // file does not exist
        ]
        let destination = temp.appendingPathComponent("archive", isDirectory: true)
        let result = try ArchiveExporter().export(
            mixtape: mixtape, tracks: inputs, to: destination,
            options: ArchiveExportOptions(audioMode: .m3uRelativePathsOnly,
                                          includePDFBooklet: false))

        XCTAssertEqual(result.exportedTrackCount, 1)
        XCTAssertEqual(result.skippedMissingAudioCount, 1)

        // The M3U must not contain a path line for the vanished file.
        let m3u = try String(contentsOf: result.m3uURL!, encoding: .utf8)
        XCTAssertTrue(m3u.contains("Here"))
        XCTAssertFalse(m3u.contains("Gone"))
        XCTAssertFalse(m3u.contains("vanished.mp3"))

        // The manifest marks the vanished track as missing audio.
        let manifest = try decodeManifest(at: result.manifestURL!)
        XCTAssertEqual(manifest.tracks[0].missingAudio, false)
        XCTAssertEqual(manifest.tracks[1].missingAudio, true)
        XCTAssertNil(manifest.tracks[1].file)
    }

    /// L14: in `.m3uRelativePathsOnly` mode, a symlinked source must be
    /// counted as skipped rather than followed into the M3U.
    func testM3URelativePathsOnlySkipsSymlinkedSource() throws {
        let temp = try makeTempDirectory("m3u-symlink")
        defer { try? FileManager.default.removeItem(at: temp) }
        let sources = temp.appendingPathComponent("sources", isDirectory: true)
        try FileManager.default.createDirectory(at: sources, withIntermediateDirectories: true)
        let real = try writeAudioFile(in: sources, name: "real.mp3")
        let link = sources.appendingPathComponent("link.mp3")
        try FileManager.default.createSymbolicLink(at: link,
                                                   withDestinationURL: real)

        let mixtape = MixtapeDocument(title: "T", sideA: [
            MixtapeTrackSpec(title: "Real", artist: "A", durationSeconds: 60),
            MixtapeTrackSpec(title: "Link", artist: "A", durationSeconds: 60),
        ])
        let inputs = [
            ArchiveTrackInput(sourceURL: real),
            ArchiveTrackInput(sourceURL: link),
        ]
        let destination = temp.appendingPathComponent("archive", isDirectory: true)
        let result = try ArchiveExporter().export(
            mixtape: mixtape, tracks: inputs, to: destination,
            options: ArchiveExportOptions(audioMode: .m3uRelativePathsOnly,
                                          includePDFBooklet: false))

        XCTAssertEqual(result.exportedTrackCount, 1)
        XCTAssertEqual(result.skippedMissingAudioCount, 1)

        let m3u = try String(contentsOf: result.m3uURL!, encoding: .utf8)
        XCTAssertTrue(m3u.contains("Real"))
        XCTAssertFalse(m3u.contains("Link"))
        XCTAssertFalse(m3u.contains("link.mp3"))

        let manifest = try decodeManifest(at: result.manifestURL!)
        XCTAssertEqual(manifest.tracks[0].missingAudio, false)
        XCTAssertEqual(manifest.tracks[1].missingAudio, true)
    }

    func testNoAudioModeWritesNoPlaylist() throws {
        let temp = try makeTempDirectory("noaudio")
        defer { try? FileManager.default.removeItem(at: temp) }
        let mixtape = MixtapeDocument(title: "T", sideA: [
            MixtapeTrackSpec(title: "One", artist: "A", durationSeconds: 61),
        ])
        let destination = temp.appendingPathComponent("archive", isDirectory: true)
        let result = try ArchiveExporter().export(
            mixtape: mixtape, tracks: [], to: destination,
            options: ArchiveExportOptions(audioMode: .noAudio))

        XCTAssertNil(result.m3uURL)
        XCTAssertEqual(result.exportedTrackCount, 0)
        XCTAssertEqual(result.skippedMissingAudioCount, 0)
        XCTAssertNotNil(result.pdfURL)
        XCTAssertNotNil(result.manifestURL)
        let items = try FileManager.default.contentsOfDirectory(atPath: destination.path)
            .sorted()
        XCTAssertEqual(items, ["Booklet.pdf", "archive-manifest.json", "liner-notes.txt"])
        let manifest = try decodeManifest(at: result.manifestURL!)
        XCTAssertEqual(manifest.audioMode, "noAudio")
        XCTAssertEqual(manifest.trackCount, 1)
    }

    // MARK: - options

    func testOptionsToggleEveryOutput() throws {
        let temp = try makeTempDirectory("options")
        defer { try? FileManager.default.removeItem(at: temp) }
        let mixtape = MixtapeDocument(title: "T", sideA: [
            MixtapeTrackSpec(title: "One", artist: "A", durationSeconds: 61,
                             contentHashHex: hashHex("a")),
            MixtapeTrackSpec(title: "Two", artist: "A", durationSeconds: 62,
                             contentHashHex: hashHex("b")),
        ])
        let cue = TransitionCue(fromHash: lowEightBytes(hashHex("a")),
                                toHash: lowEightBytes(hashHex("b")),
                                style: .gaplessPreserve, reason: "clean edges")

        // Everything off: the export is an empty (but valid) folder.
        let bareDestination = temp.appendingPathComponent("bare", isDirectory: true)
        let bare = try ArchiveExporter().export(
            mixtape: mixtape, tracks: [], transitionCues: [cue], to: bareDestination,
            options: ArchiveExportOptions(audioMode: .noAudio,
                                          includePDFBooklet: false,
                                          includeLinerNotesText: false,
                                          includeTransitionsJSON: false,
                                          includeManifestJSON: false))
        XCTAssertNil(bare.pdfURL)
        XCTAssertNil(bare.m3uURL)
        XCTAssertNil(bare.manifestURL)
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(
            atPath: bareDestination.path), [])

        // Transitions off but notes on: the cue still appears as a note line,
        // just no transitions.json file.
        let notesDestination = temp.appendingPathComponent("notes", isDirectory: true)
        let noted = try ArchiveExporter().export(
            mixtape: mixtape, tracks: [], transitionCues: [cue], to: notesDestination,
            options: ArchiveExportOptions(audioMode: .noAudio,
                                          includePDFBooklet: false,
                                          includeTransitionsJSON: false,
                                          includeManifestJSON: false))
        XCTAssertNil(noted.manifestURL)
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: notesDestination.appendingPathComponent("transitions.json").path))
        let notes = try String(contentsOf: notesDestination
            .appendingPathComponent("liner-notes.txt"), encoding: .utf8)
        XCTAssertTrue(notes.contains("cue: → gapless join — clean edges"))
    }

    func testUnmatchedCueIsWrittenButNotAttached() throws {
        let temp = try makeTempDirectory("unmatched")
        defer { try? FileManager.default.removeItem(at: temp) }
        let mixtape = MixtapeDocument(title: "T", sideA: [
            MixtapeTrackSpec(title: "One", artist: "A", durationSeconds: 61,
                             contentHashHex: hashHex("a")),
            MixtapeTrackSpec(title: "Two", artist: "A", durationSeconds: 62,
                             contentHashHex: hashHex("b")),
        ])
        // Hashes that match no consecutive pair in the tape.
        let cue = TransitionCue(fromHash: 999, toHash: 888,
                                style: .trimSilence, reason: "nowhere")
        let destination = temp.appendingPathComponent("archive", isDirectory: true)
        _ = try ArchiveExporter().export(mixtape: mixtape, tracks: [],
                                         transitionCues: [cue], to: destination,
                                         options: ArchiveExportOptions(
                                            audioMode: .noAudio,
                                            includePDFBooklet: false))

        let transitionsData = try Data(contentsOf: destination
            .appendingPathComponent("transitions.json"))
        let transitions = try JSONSerialization.jsonObject(with: transitionsData)
            as? [String: Any]
        XCTAssertEqual((transitions?["cues"] as? [[String: Any]])?.count, 1)
        let notes = try String(contentsOf: destination
            .appendingPathComponent("liner-notes.txt"), encoding: .utf8)
        XCTAssertFalse(notes.contains("cue:"))
        let manifest = try decodeManifest(at: destination
            .appendingPathComponent("archive-manifest.json"))
        XCTAssertEqual(manifest.transitionCueCount, 1)
    }

    // MARK: - time capsule

    func testTimeCapsuleExport() throws {
        let temp = try makeTempDirectory("capsule")
        defer { try? FileManager.default.removeItem(at: temp) }
        let sources = temp.appendingPathComponent("sources", isDirectory: true)
        try FileManager.default.createDirectory(at: sources, withIntermediateDirectories: true)
        let fileA = try writeAudioFile(in: sources, name: "a.flac")
        let fileB = try writeAudioFile(in: sources, name: "b.flac")
        let fileC = try writeAudioFile(in: sources, name: "c.flac")

        let hash1 = hashHex("1")
        let hash2 = hashHex("2")
        let hash3 = hashHex("3")
        let snapshot = TimeCapsuleSnapshot(
            id: "cap-1",
            label: "Summer 2019",
            capturedAtUnixSeconds: 1_563_000_000,
            tracks: [
                TimeCapsuleTrack(contentHashHex: hash1, path: "Music/a.flac",
                                 title: "Sunroom", artist: "Aster",
                                 album: "Long Way Down", durationMS: 214_000),
                TimeCapsuleTrack(contentHashHex: hash2, path: "Music/b.flac",
                                 title: "Paper Boats", artist: "The Cartographers",
                                 album: "Meridian", durationMS: 187_500),
                TimeCapsuleTrack(contentHashHex: hash3, path: "Music/c.flac",
                                 title: "Northbound", artist: "Aster",
                                 album: "Long Way Down", durationMS: 243_000),
            ],
            playlists: [TimeCapsulePlaylist(name: "Drive Home",
                                            trackHashes: [hash1, hash3])],
            listeningPlayCount: 412,
            notes: [PersonalLinerNote(
                subject: .album(artist: "Aster", title: "Long Way Down"),
                story: "Bought on vinyl at Amoeba.",
                acquiredAt: "2019", introducedBy: "Dad")])
        // Years deliberately out of snapshot order: sections must be
        // chronological, and numbering follows the sections.
        let inputs = [
            ArchiveTrackInput(year: 2003, trackNote: "side one closer", sourceURL: fileA),
            ArchiveTrackInput(year: 1998, sourceURL: fileB),
            ArchiveTrackInput(year: 2003, sourceURL: fileC),
        ]

        let destination = temp.appendingPathComponent("capsule archive",
                                                      isDirectory: true)
        let result = try ArchiveExporter().export(timeCapsule: snapshot,
                                                  tracks: inputs, to: destination)

        XCTAssertEqual(result.exportedTrackCount, 3)
        XCTAssertEqual(result.skippedMissingAudioCount, 0)

        // Chronological sections renumber the tracks: 1998 first.
        let audioDirectory = destination.appendingPathComponent("Audio", isDirectory: true)
        let names = try FileManager.default.contentsOfDirectory(atPath: audioDirectory.path)
            .sorted()
        XCTAssertEqual(names, [
            "01 - The Cartographers - Paper Boats.flac",
            "02 - Aster - Sunroom.flac",
            "03 - Aster - Northbound.flac",
        ])

        let manifest = try decodeManifest(at: result.manifestURL!)
        XCTAssertEqual(manifest.kind, "timeCapsule")
        XCTAssertEqual(manifest.title, "Summer 2019")
        XCTAssertEqual(manifest.trackCount, 3)
        XCTAssertEqual(manifest.playlists.count, 1)
        XCTAssertEqual(manifest.playlists[0].name, "Drive Home")
        XCTAssertEqual(manifest.playlists[0].trackCount, 2)
        XCTAssertEqual(manifest.linerNoteCount, 1)
        XCTAssertEqual(manifest.transitionCueCount, 0)
        // Duration falls back to the snapshot's milliseconds, rounded.
        XCTAssertEqual(manifest.tracks[0].durationSeconds, 188) // 187_500 ms
        XCTAssertEqual(manifest.tracks[0].title, "Paper Boats")

        let notes = try String(contentsOf: destination
            .appendingPathComponent("liner-notes.txt"), encoding: .utf8)
        XCTAssertTrue(notes.contains("Summer 2019"))
        XCTAssertTrue(notes.contains("2019"))
        XCTAssertTrue(notes.contains("1998"))
        XCTAssertTrue(notes.contains("2003"))
        XCTAssertTrue(notes.contains("Drive Home"))
        XCTAssertTrue(notes.contains("Bought on vinyl at Amoeba."))
        XCTAssertTrue(notes.contains("introduced by Dad"))
        XCTAssertTrue(notes.contains("side one closer"))

        // No transitions.json: a capsule carries no transition plan.
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: destination.appendingPathComponent("transitions.json").path))

        let pdfData = try Data(contentsOf: result.pdfURL!)
        XCTAssertTrue(pdfData.prefix(5) == Data("%PDF-".utf8))
        guard let document = CGPDFDocument(result.pdfURL! as CFURL) else {
            return XCTFail("Booklet.pdf does not open via CGPDFDocument")
        }
        XCTAssertGreaterThanOrEqual(document.numberOfPages, 2)
    }

    // MARK: - codable surface

    func testCodableRoundTrips() throws {
        let input = ArchiveTrackInput(
            title: "T", artist: "A", album: "Al", durationSeconds: 42, year: 1999,
            trackNote: "n", sourceURL: URL(fileURLWithPath: "/tmp/x.mp3"),
            coverImageData: Data([1, 2, 3]), sonicLabel: "Calm")
        let inputData = try JSONEncoder().encode(input)
        XCTAssertEqual(try JSONDecoder().decode(ArchiveTrackInput.self,
                                                from: inputData), input)

        let options = ArchiveExportOptions(audioMode: .m3uRelativePathsOnly,
                                           includePDFBooklet: false,
                                           includeLinerNotesText: false,
                                           includeTransitionsJSON: false,
                                           includeManifestJSON: false)
        let optionsData = try JSONEncoder().encode(options)
        XCTAssertEqual(try JSONDecoder().decode(ArchiveExportOptions.self,
                                                from: optionsData), options)

        let defaults = ArchiveExportOptions()
        XCTAssertEqual(defaults.audioMode, .copyAudio)
        XCTAssertTrue(defaults.includePDFBooklet)
        XCTAssertTrue(defaults.includeLinerNotesText)
        XCTAssertTrue(defaults.includeTransitionsJSON)
        XCTAssertTrue(defaults.includeManifestJSON)

        let modeData = try JSONEncoder().encode(AudioExportMode.copyAudio)
        XCTAssertEqual(try JSONDecoder().decode(AudioExportMode.self, from: modeData),
                       .copyAudio)
    }

    // MARK: - the booklet, verified as pixels

    func testBookletRasterizesWithMuseumPaletteAndUprightCover() throws {
        let temp = try makeTempDirectory("raster")
        defer { try? FileManager.default.removeItem(at: temp) }
        let cover = try makeCoverPNG()
        let mixtape = MixtapeDocument(
            title: "Rainy Sunday",
            personalMessage: "For the drive home.",
            theme: .terracotta,
            sideA: [
                MixtapeTrackSpec(title: "First Light", artist: "The Cartographers",
                                 album: "Meridian", durationSeconds: 214,
                                 contentHashHex: hashHex("a")),
            ])
        let inputs = [ArchiveTrackInput(year: 1998,
                                        trackNote: "the one that started it",
                                        coverImageData: cover)]
        let destination = temp.appendingPathComponent("archive", isDirectory: true)
        let result = try ArchiveExporter().export(
            mixtape: mixtape, tracks: inputs, to: destination,
            options: ArchiveExportOptions(audioMode: .noAudio))

        guard let document = CGPDFDocument(result.pdfURL! as CFURL),
              let page = document.page(at: 1),
              let raster = RasterizedPage(page: page) else {
            return XCTFail("could not rasterize Booklet.pdf page 1")
        }

        // The paper ground covers the page, corners included.
        assertColorNear(raster.pixel(pdfX: 8, pdfY: 8), (250, 248, 244), tolerance: 8,
                        "bottom-left corner should be paper #FAF8F4")
        assertColorNear(raster.pixel(pdfX: 587, pdfY: 833), (250, 248, 244), tolerance: 8,
                        "top-right corner should be paper #FAF8F4")

        // Scan the page for the palette and the cover's two halves.
        var terracottaPixels = 0
        var inkPixels = 0
        var secondaryPixels = 0
        var redPixels = 0
        var bluePixels = 0
        var redYieldY = 0.0
        var blueYieldY = 0.0
        var footerBandSecondary = 0
        raster.scan { red, green, blue, _, pdfY in
            if abs(red - 181) <= 30 && abs(green - 87) <= 30 && abs(blue - 44) <= 30 {
                terracottaPixels += 1
            }
            if red < 80 && green < 80 && blue < 80 {
                inkPixels += 1
            }
            if abs(red - 110) <= 25 && abs(green - 101) <= 25 && abs(blue - 89) <= 25 {
                secondaryPixels += 1
                if pdfY >= 28 && pdfY <= 58 { footerBandSecondary += 1 }
            }
            if red > 200 && green < 70 && blue < 70 {
                redPixels += 1
                redYieldY += Double(pdfY)
            }
            if blue > 200 && red < 70 && green < 70 {
                bluePixels += 1
                blueYieldY += Double(pdfY)
            }
        }

        // The terracotta rule, eyebrow and cover frame render.
        XCTAssertGreaterThan(terracottaPixels, 200,
                             "expected the terracotta accents to render")
        // The title and tracklist ink render.
        XCTAssertGreaterThan(inkPixels, 200, "expected dark ink text to render")
        // Secondary text (subtitle, meta, stats) renders.
        XCTAssertGreaterThan(secondaryPixels, 50)
        // The footer band carries the footer text and hairline rule.
        XCTAssertGreaterThan(footerBandSecondary, 20,
                             "expected footer text near the bottom of the page")
        // The cover mosaic rendered both halves of the test image...
        XCTAssertGreaterThan(redPixels, 500, "cover top half (red) missing")
        XCTAssertGreaterThan(bluePixels, 500, "cover bottom half (blue) missing")
        // ...the right way up: the image's top (red) sits above its bottom.
        let redAverageY = redYieldY / Double(redPixels)
        let blueAverageY = blueYieldY / Double(bluePixels)
        XCTAssertGreaterThan(redAverageY, blueAverageY + 20,
                             "cover art appears vertically flipped: " +
                             "red avg y \(redAverageY), blue avg y \(blueAverageY)")
    }
}
