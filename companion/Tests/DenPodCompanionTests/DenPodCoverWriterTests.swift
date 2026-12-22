// DenPod companion — cover art, held to the two screens that read it.
//
// The claims:
//
//   * the pixel is `den_ui_frame.h`'s `den_rgb565`: red, green, blue, white and
//     black convert to the exact words the panel's own code uses;
//   * the files are 9,248 and 25,088 bytes, little-endian, and nothing else;
//   * a cover is aspect-filled and centre-cropped, never stretched;
//   * the file name is the record's `content_hash` low eight bytes, sixteen
//     lowercase hex characters, as §9.9 stores it;
//   * a write is atomic: the two files appear whole and no temporary survives.

import XCTest
import CoreGraphics
import ImageIO
@testable import DenPodCompanion

final class DenPodCoverWriterTests: XCTestCase {

    // MARK: - helpers

    /// A bitmap with a known layout: the same premultiplied RGBA the cover
    /// writer renders into, and tagged sRGB so a colour is the colour a panel
    /// would be given rather than a device-space approximation of it.
    private func image(width: Int, height: Int,
                       draw: (CGContext) -> Void) -> CGImage {
        let context = CGContext(
            data: nil,
            width: width,
            height: height,
            bitsPerComponent: 8,
            bytesPerRow: width * 4,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
                | CGBitmapInfo.byteOrder32Big.rawValue)!
        context.setFillColor(srgb(0, 0, 0))
        context.fill(CGRect(x: 0, y: 0, width: width, height: height))
        draw(context)
        return context.makeImage()!
    }

    private func srgb(_ red: CGFloat, _ green: CGFloat,
                      _ blue: CGFloat) -> CGColor {
        CGColor(colorSpace: CGColorSpace(name: CGColorSpace.sRGB)!,
                components: [red, green, blue, 1])!
    }

    private func solid(width: Int, height: Int,
                       red: CGFloat, green: CGFloat, blue: CGFloat) -> CGImage {
        image(width: width, height: height) { context in
            context.setFillColor(srgb(red, green, blue))
            context.fill(CGRect(x: 0, y: 0, width: width, height: height))
        }
    }

    /// One pixel of a rendered frame, read as the panel reads it: low byte
    /// first, then the high byte.
    private func pixel(_ data: Data, x: Int, y: Int, size: Int) -> UInt16 {
        let index = (y * size + x) * 2
        return UInt16(data[data.startIndex + index])
            | (UInt16(data[data.startIndex + index + 1]) << 8)
    }

    private func temporaryDirectory() throws -> URL {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodCoverTests-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        return directory
    }

    // MARK: - the pixel

    func testRGB565IsTheFramesOwnWord() {
        XCTAssertEqual(DenPodCoverWriter.rgb565(red: 255, green: 0, blue: 0),
                       0xF800)
        XCTAssertEqual(DenPodCoverWriter.rgb565(red: 0, green: 255, blue: 0),
                       0x07E0)
        XCTAssertEqual(DenPodCoverWriter.rgb565(red: 0, green: 0, blue: 255),
                       0x001F)
        XCTAssertEqual(DenPodCoverWriter.rgb565(red: 255, green: 255, blue: 255),
                       0xFFFF)
        XCTAssertEqual(DenPodCoverWriter.rgb565(red: 0, green: 0, blue: 0),
                       0x0000)
        // The channel widths are five, six and five, so the low three bits of
        // red and blue and the low two of green are the only loss.
        XCTAssertEqual(DenPodCoverWriter.rgb565(red: 7, green: 3, blue: 7),
                       0x0000)
        XCTAssertEqual(DenPodCoverWriter.rgb565(red: 8, green: 4, blue: 8),
                       0x0821)
    }

    func testSolidColoursRenderToTheirExactWord() {
        let cases: [(CGFloat, CGFloat, CGFloat, UInt16, String)] = [
            (1, 0, 0, 0xF800, "red"),
            (0, 1, 0, 0x07E0, "green"),
            (0, 0, 1, 0x001F, "blue"),
            (1, 1, 1, 0xFFFF, "white"),
            (0, 0, 0, 0x0000, "black"),
        ]
        for (red, green, blue, expected, name) in cases {
            for size in [DenPodCoverWriter.size68, DenPodCoverWriter.size112] {
                let source = solid(width: size, height: size,
                                   red: red, green: green, blue: blue)
                guard let rendered = DenPodCoverWriter.render(source, size: size) else {
                    XCTFail("\(name) at \(size) did not render")
                    continue
                }
                XCTAssertEqual(rendered.count, size * size * 2, name)
                for y in [0, size / 2, size - 1] {
                    for x in [0, size / 2, size - 1] {
                        XCTAssertEqual(pixel(rendered, x: x, y: y, size: size),
                                       expected, "\(name) at \(x),\(y) @\(size)")
                    }
                }
            }
        }
    }

    func testTheFilesAreTheScreensExactLengths() {
        XCTAssertEqual(DenPodCoverWriter.bytes68, 9_248)
        XCTAssertEqual(DenPodCoverWriter.bytes112, 25_088)
        XCTAssertEqual(DenPodCoverWriter.bytes68, 68 * 68 * 2)
        XCTAssertEqual(DenPodCoverWriter.bytes112, 112 * 112 * 2)

        let source = solid(width: 300, height: 300, red: 0.5, green: 0.25,
                           blue: 0.75)
        let images = DenPodCoverWriter.coverData(
            from: pngData(source))
        XCTAssertNotNil(images)
        XCTAssertEqual(images?.cover68.count, 9_248)
        XCTAssertEqual(images?.cover112.count, 25_088)
    }

    // MARK: - aspect fill, not stretch

    func testACoverIsAspectFilledAndCentreCropped() {
        // 200 × 100: blue, with a 20-pixel red stripe from x = 90 to 109.
        // Filling 68 × 68 scales by 0.68 on both axes and keeps the middle 68 of
        // 136 source-scaled pixels: the stripe lands at x 27…40, about 14
        // columns wide, spanning the full height. A stretch would scale x by
        // 0.34 and the stripe would be about 7 columns wide — so the width is
        // what tells fill from stretch, and the position is what tells a centred
        // crop from a left-aligned one.
        let source = image(width: 200, height: 100) { context in
            context.setFillColor(self.srgb(0, 0, 1))
            context.fill(CGRect(x: 0, y: 0, width: 200, height: 100))
            context.setFillColor(self.srgb(1, 0, 0))
            context.fill(CGRect(x: 90, y: 0, width: 20, height: 100))
        }
        let size = DenPodCoverWriter.size68
        guard let rendered = DenPodCoverWriter.render(source, size: size) else {
            return XCTFail("the stripe image did not render")
        }
        XCTAssertEqual(rendered.count, DenPodCoverWriter.bytes68)

        func isRed(_ value: UInt16) -> Bool {
            // A resample's edge is blended; a pixel is red when its red channel
            // dominates, which no blue pixel can satisfy.
            (value >> 11) > 16 && (value & 0x07E0) < 0x0200
        }

        var firstRed = -1
        var lastRed = -1
        for x in 0..<size where isRed(pixel(rendered, x: x, y: size / 2,
                                            size: size)) {
            if firstRed < 0 { firstRed = x }
            lastRed = x
        }
        XCTAssertGreaterThanOrEqual(firstRed, 25, "the stripe is centred, not left")
        XCTAssertLessThanOrEqual(firstRed, 29)
        let width = lastRed - firstRed + 1
        XCTAssertGreaterThanOrEqual(width, 11, "0.68 × 20 ≈ 13.6 columns")
        XCTAssertLessThanOrEqual(width, 16)

        // The stripe runs the full height, so every row carries it.
        for y in [0, size / 2, size - 1] {
            XCTAssertTrue(isRed(pixel(rendered, x: firstRed, y: y, size: size)),
                          "row \(y)")
        }
        XCTAssertFalse(isRed(pixel(rendered, x: 0, y: 0, size: size)))
        XCTAssertFalse(isRed(pixel(rendered, x: size - 1, y: 0, size: size)))
    }

    // MARK: - the files

    func testTheNameIsTheRecordsContentHashLowBytes() {
        XCTAssertEqual(DenPodCoverWriter.fileName(hash64: 0x0123_4567_89AB_CDEF,
                                                  size: 68),
                       "0123456789abcdef.rgb68")
        XCTAssertEqual(DenPodCoverWriter.fileName(hash64: 0xDEAD_BEEF_0000_0001,
                                                  size: 112),
                       "deadbeef00000001.rgb112")
        XCTAssertEqual(DenPodCoverWriter.fileName(hash64: 0, size: 68),
                       "0000000000000000.rgb68")
    }

    func testWriteCreatesBothFilesAtomicallyAndWhole() throws {
        let mount = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: mount) }

        let source = solid(width: 90, height: 120, red: 1, green: 1, blue: 0)
        let images = try XCTUnwrap(DenPodCoverWriter.coverData(from: pngData(source)))

        let hash: UInt64 = 0x0123_4567_89AB_CDEF
        let urls = try DenPodCoverWriter.write(images, hash64: hash, to: mount)
        XCTAssertEqual(urls.map(\.lastPathComponent),
                       ["0123456789abcdef.rgb68", "0123456789abcdef.rgb112"])

        let directory = mount.appendingPathComponent("Covers", isDirectory: true)
        let names = try FileManager.default.contentsOfDirectory(
            atPath: directory.path).sorted()
        XCTAssertEqual(names, ["0123456789abcdef.rgb112",
                               "0123456789abcdef.rgb68"],
                       "no temporary file survives the write")

        let written68 = try Data(contentsOf: directory.appendingPathComponent(
            "0123456789abcdef.rgb68"))
        let written112 = try Data(contentsOf: directory.appendingPathComponent(
            "0123456789abcdef.rgb112"))
        XCTAssertEqual(written68, images.cover68)
        XCTAssertEqual(written112, images.cover112)
        XCTAssertEqual(written68.count, 9_248)
        XCTAssertEqual(written112.count, 25_088)
    }

    func testAStaleFileWithTheSameNameIsReplaced() throws {
        let mount = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: mount) }

        let directory = DenPodCoverWriter.directory(in: mount)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        let stale68 = directory.appendingPathComponent("0000000000000001.rgb68")
        try Data(repeating: 0xAA, count: 9_248).write(to: stale68)

        let images = try XCTUnwrap(DenPodCoverWriter.coverData(
            from: pngData(solid(width: 68, height: 68, red: 0, green: 0,
                                blue: 1))))
        try DenPodCoverWriter.write(images, hash64: 1, to: mount)

        XCTAssertEqual(try Data(contentsOf: stale68), images.cover68)
    }

    func testDataThatIsNotAnImageHasNoCover() {
        XCTAssertNil(DenPodCoverWriter.coverData(from: Data()))
        XCTAssertNil(DenPodCoverWriter.coverData(from: Data(repeating: 0xAA,
                                                            count: 4096)))
    }

    // MARK: - the pair write

    /// §9.10's lengths are exact, and the public write boundary refuses any
    /// other length before a byte is written.
    func testWriteRefusesACoverOfTheWrongLengthAtTheBoundary() throws {
        let mount = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: mount) }

        let bad68 = DenPodCoverImages(
            cover68: Data(repeating: 0, count: 100),
            cover112: Data(repeating: 0, count: DenPodCoverWriter.bytes112))
        XCTAssertThrowsError(try DenPodCoverWriter.write(bad68, hash64: 1, to: mount)) { error in
            guard case DenPodCoverWriter.CoverError.wrongLength = error else {
                return XCTFail("expected wrongLength, got \(error)")
            }
        }
        let bad112 = DenPodCoverImages(
            cover68: Data(repeating: 0, count: DenPodCoverWriter.bytes68),
            cover112: Data(repeating: 0, count: DenPodCoverWriter.bytes112 - 2))
        XCTAssertThrowsError(try DenPodCoverWriter.write(bad112, hash64: 1, to: mount)) { error in
            guard case DenPodCoverWriter.CoverError.wrongLength = error else {
                return XCTFail("expected wrongLength, got \(error)")
            }
        }
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: DenPodCoverWriter.directory(in: mount).path),
            "a refused write must not create the Covers directory")
    }

    /// Fault injection on the second file: the first publish is rolled back
    /// to the previous generation, so a reader never sees a new 68 beside an
    /// old 112.
    func testSecondFileFailureRollsBackThePairToThePreviousGeneration() throws {
        let mount = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: mount) }
        let directory = DenPodCoverWriter.directory(in: mount)
        let url68 = directory.appendingPathComponent(
            DenPodCoverWriter.fileName(hash64: 1, size: DenPodCoverWriter.size68))
        let url112 = directory.appendingPathComponent(
            DenPodCoverWriter.fileName(hash64: 1, size: DenPodCoverWriter.size112))

        let oldImages = DenPodCoverImages(
            cover68: Data(repeating: 0xAA, count: DenPodCoverWriter.bytes68),
            cover112: Data(repeating: 0xBB, count: DenPodCoverWriter.bytes112))
        try DenPodCoverWriter.write(oldImages, hash64: 1, to: mount)

        let newImages = DenPodCoverImages(
            cover68: Data(repeating: 0x11, count: DenPodCoverWriter.bytes68),
            cover112: Data(repeating: 0x22, count: DenPodCoverWriter.bytes112))
        XCTAssertThrowsError(try DenPodCoverWriter.write(
            newImages, hash64: 1, to: mount,
            publishGuard: { url in
                if url.lastPathComponent.hasSuffix(".rgb112") {
                    throw DenPodCoverWriter.CoverError.writeFailed(
                        "injected second-file failure")
                }
            }))

        XCTAssertEqual(try Data(contentsOf: url68), oldImages.cover68,
                       "the first file rolls back to the previous generation")
        XCTAssertEqual(try Data(contentsOf: url112), oldImages.cover112,
                       "the second file was never replaced")
        let names = try FileManager.default.contentsOfDirectory(
            atPath: directory.path).sorted()
        XCTAssertEqual(names, ["0000000000000001.rgb112", "0000000000000001.rgb68"],
                       "no temporary file survives the rolled-back write")
    }

    /// The same injection with no previous generation: the first file was
    /// newly published by this run, so the rollback removes it rather than
    /// leaving half a pair behind.
    func testSecondFileFailureRemovesANewlyPublishedFirstFile() throws {
        let mount = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: mount) }
        let directory = DenPodCoverWriter.directory(in: mount)
        let url68 = directory.appendingPathComponent(
            DenPodCoverWriter.fileName(hash64: 2, size: DenPodCoverWriter.size68))
        let url112 = directory.appendingPathComponent(
            DenPodCoverWriter.fileName(hash64: 2, size: DenPodCoverWriter.size112))

        let images = DenPodCoverImages(
            cover68: Data(repeating: 0x11, count: DenPodCoverWriter.bytes68),
            cover112: Data(repeating: 0x22, count: DenPodCoverWriter.bytes112))
        XCTAssertThrowsError(try DenPodCoverWriter.write(
            images, hash64: 2, to: mount,
            publishGuard: { url in
                if url.lastPathComponent.hasSuffix(".rgb112") {
                    throw DenPodCoverWriter.CoverError.writeFailed(
                        "injected second-file failure")
                }
            }))

        XCTAssertFalse(FileManager.default.fileExists(atPath: url68.path),
                       "a first file this run published is rolled back")
        XCTAssertFalse(FileManager.default.fileExists(atPath: url112.path))
        let names = try FileManager.default.contentsOfDirectory(atPath: directory.path)
        XCTAssertTrue(names.isEmpty, "no temporary file survives: \(names)")
    }

    // MARK: - fixture

    /// A PNG of the image, so the test goes through ImageIO the way a tag's
    /// artwork does rather than handing CoreGraphics a bitmap directly.
    private func pngData(_ image: CGImage) -> Data {
        let data = NSMutableData()
        let destination = CGImageDestinationCreateWithData(
            data as CFMutableData, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(destination, image, nil)
        XCTAssertTrue(CGImageDestinationFinalize(destination))
        return data as Data
    }
}
