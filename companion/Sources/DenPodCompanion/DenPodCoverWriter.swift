// DenPod companion — cover art as the device's two sizes, and the files §9.10
// says they are.
//
// §9.10: "**Covers are files** beside the music, because they are large, because
// they are optional, and because a missing cover should cost one failed open and
// not a corrupt index." So a cover is never in the index and never in the
// record: it is a file under `Covers/`, named by the record's own
// `content_hash`, which is the one identity both ends already agree on (§9.9).
//
// The two sizes are the screens' own, not a preference:
//
//   * 68 × 68 for §4.3's Albums grid, §4.8's covers density and the playlist
//     tiles — `den_ui_albums.h`'s `DEN_UI_ALBUMS_COVER_SIZE`;
//   * 112 × 112 for §4.4's Now Playing — `den_ui_now_playing.h`'s
//     `DEN_UI_NP_COVER_SIZE`.
//
// A cover is stored as the frame buffer's own type, `uint16_t` RGB565, with the
// low byte first: the device copies the file straight into the rectangle it
// draws, so the file's byte order is the panel's and there is no second
// conversion to get wrong. 68 × 68 × 2 = 9,248 bytes and 112 × 112 × 2 = 25,088
// bytes are therefore exact lengths, and a file of any other length is not a
// cover of that size.
//
// The image is **aspect-filled and centre-cropped**, never stretched: a square
// drawn from a non-square original distorts faces, and a stretched cover is a
// wrong cover. Everything here is a resample of what the file or the person
// supplied; nothing is invented, and a file with no art is a missing file rather
// than a generated tile (§7.5: the database, not this module, is asked next).
//
// CoreGraphics and ImageIO are the decoders: they are the system's, they handle
// every container macOS can open, and this is the Mac side (§7.2). Nothing in
// this file runs on the device.

import Foundation
import CoreGraphics
import ImageIO

/// The two files one cover becomes. Both are already RGB565 little-endian, at
/// the exact lengths the screens read.
public struct DenPodCoverImages: Equatable, Sendable {
    public let cover68: Data
    public let cover112: Data

    public init(cover68: Data, cover112: Data) {
        self.cover68 = cover68
        self.cover112 = cover112
    }
}

/// Cover art: conversion to the device's frames, and the files under `Covers/`.
public enum DenPodCoverWriter {

    /// `DEN_UI_ALBUMS_COVER_SIZE` (§4.3's grid tile).
    public static let size68 = 68
    /// `DEN_UI_NP_COVER_SIZE` (§4.4's Now Playing).
    public static let size112 = 112

    /// 68 × 68 × 2 and 112 × 112 × 2: the exact byte lengths of the two files.
    public static let bytes68 = size68 * size68 * 2      // 9,248
    public static let bytes112 = size112 * size112 * 2   // 25,088

    /// §9.10's directory, beside the music at the volume's root.
    public static let directoryName = "Covers"

    public enum CoverError: Error, Equatable, LocalizedError {
        case notAnImage
        case wrongLength(String)
        case writeFailed(String)

        public var errorDescription: String? {
            switch self {
            case .notAnImage:
                return "the data is not an image"
            case .wrongLength(let detail):
                return "the cover file has the wrong length: \(detail)"
            case .writeFailed(let detail):
                return "the cover could not be written: \(detail)"
            }
        }
    }

    // MARK: - RGB565

    /// The frame's pixel, as `den_ui_frame.h`'s `den_rgb565` carries it:
    /// five red bits at the top, six green, five blue.
    public static func rgb565(red: UInt8, green: UInt8, blue: UInt8) -> UInt16 {
        (UInt16(red >> 3) << 11) | (UInt16(green >> 2) << 5) | UInt16(blue >> 3)
    }

    // MARK: - rendering

    /// One image at one size, aspect-filled, centre-cropped and in RGB565
    /// little-endian. Returns nil only when CoreGraphics refuses the bitmap,
    /// which is a machine problem rather than the image's.
    public static func render(_ image: CGImage, size: Int) -> Data? {
        guard size > 0 else { return nil }
        let bytesPerRow = size * 4
        let info = CGImageAlphaInfo.premultipliedLast.rawValue
            | CGBitmapInfo.byteOrder32Big.rawValue
        // sRGB is what a tag's artwork is tagged with and what the panel's
        // numbers mean; a wide-gamut cover is converted to it rather than
        // copied, so the tile a person sees is the one the Mac showed.
        let space = CGColorSpace(name: CGColorSpace.sRGB)
            ?? CGColorSpaceCreateDeviceRGB()
        guard let context = CGContext(data: nil,
                                      width: size,
                                      height: size,
                                      bitsPerComponent: 8,
                                      bytesPerRow: bytesPerRow,
                                      space: space,
                                      bitmapInfo: info),
              let base = context.data else {
            return nil
        }

        context.interpolationQuality = .high
        let sourceWidth = CGFloat(image.width)
        let sourceHeight = CGFloat(image.height)
        guard sourceWidth > 0, sourceHeight > 0 else { return nil }

        // Fill, not fit: scale by the larger ratio so the shorter side reaches
        // the canvas edge, then centre what overflows.
        let scale = max(CGFloat(size) / sourceWidth, CGFloat(size) / sourceHeight)
        let drawnWidth = sourceWidth * scale
        let drawnHeight = sourceHeight * scale
        context.draw(image, in: CGRect(x: (CGFloat(size) - drawnWidth) / 2,
                                       y: (CGFloat(size) - drawnHeight) / 2,
                                       width: drawnWidth,
                                       height: drawnHeight))

        let rgba = base.bindMemory(to: UInt8.self,
                                   capacity: bytesPerRow * size)
        var out = [UInt8](repeating: 0, count: size * size * 2)
        for pixel in 0..<(size * size) {
            let value = rgb565(red: rgba[pixel * 4],
                               green: rgba[pixel * 4 + 1],
                               blue: rgba[pixel * 4 + 2])
            out[pixel * 2] = UInt8(value & 0xFF)
            out[pixel * 2 + 1] = UInt8((value >> 8) & 0xFF)
        }
        return Data(out)
    }

    /// Both sizes from one file or embedded image's bytes. ImageIO decodes
    /// PNG, JPEG, HEIF, GIF, TIFF and BMP, which is every art a tag carries or
    /// a person drops beside an album.
    public static func coverData(from imageData: Data) -> DenPodCoverImages? {
        guard !imageData.isEmpty,
              let source = CGImageSourceCreateWithData(imageData as CFData, nil),
              CGImageSourceGetCount(source) > 0,
              let image = CGImageSourceCreateImageAtIndex(source, 0, nil),
              let cover68 = render(image, size: size68),
              let cover112 = render(image, size: size112) else {
            return nil
        }
        return DenPodCoverImages(cover68: cover68, cover112: cover112)
    }

    // MARK: - the files

    /// `<16 lowercase hex of the record's content_hash>.rgb68` and `.rgb112`.
    ///
    /// The number is the low eight bytes of the digest as the record stores
    /// them, little-endian (§9.9) — not a second hash and not the record's file
    /// offset, so the device finds a cover from the record it is already
    /// holding.
    public static func fileName(hash64: UInt64, size: Int) -> String {
        String(format: "%016llx", hash64) + ".rgb\(size)"
    }

    /// The directory §9.10 puts the covers in, under a mounted music volume.
    public static func directory(in mountURL: URL) -> URL {
        mountURL.appendingPathComponent(directoryName, isDirectory: true)
    }

    /// Write both sizes for one record, as one pair.
    ///
    /// A file already present with the same bytes is left alone: a sync that
    /// transfers nothing new must not rewrite a library's covers. A file with
    /// the right name and the wrong bytes is replaced, because the record's
    /// hash is what the device looks the cover up by.
    ///
    /// The two lengths are validated exactly at this boundary before anything
    /// is written — §9.10's files are exactly 68×68×2 and 112×112×2 bytes,
    /// and a file of any other length is not a cover of that size — and the
    /// pair is published as one act: both temporaries are written first, then
    /// each destination is replaced, and if the second publish fails the
    /// first is rolled back to the bytes it held before. A reader never sees
    /// a new 68 beside an old 112 because a write failed halfway. A hard
    /// power cut between the two renames remains a window; closing it would
    /// need a generation marker the device reads, which is a format decision
    /// and not this writer's to make.
    @discardableResult
    public static func write(_ images: DenPodCoverImages,
                             hash64: UInt64,
                             to mountURL: URL) throws -> [URL] {
        try write(images, hash64: hash64, to: mountURL, publishGuard: nil)
    }

    /// The pair write with an injectable guard consulted before each publish,
    /// so the suite can fail the second file deterministically and prove the
    /// rollback. Nil in the app.
    @discardableResult
    static func write(_ images: DenPodCoverImages,
                      hash64: UInt64,
                      to mountURL: URL,
                      publishGuard: ((URL) throws -> Void)?) throws -> [URL] {
        guard images.cover68.count == bytes68 else {
            throw CoverError.wrongLength(
                "cover68 is \(images.cover68.count) bytes, not \(bytes68)")
        }
        guard images.cover112.count == bytes112 else {
            throw CoverError.wrongLength(
                "cover112 is \(images.cover112.count) bytes, not \(bytes112)")
        }

        // The Covers directory is created only through the verified helper:
        // a `Covers` symlink — or any symlink component between the mount and
        // the directory — is refused before AND after creation, so no cover is
        // ever written outside the mounted volume (C2/CC7 class).
        let directory: URL
        do {
            directory = try SafeMountPath.createVerifiedDirectory(
                Self.directory(in: mountURL), relativeTo: mountURL)
        } catch {
            throw CoverError.writeFailed(error.localizedDescription)
        }

        let files = [
            (data: images.cover68,
             url: directory.appendingPathComponent(fileName(hash64: hash64, size: size68))),
            (data: images.cover112,
             url: directory.appendingPathComponent(fileName(hash64: hash64, size: size112))),
        ]

        // What each destination held before this run, for the rollback.
        var rollbackStack: [(url: URL, prior: Data?, existed: Bool)] = []
        do {
            for file in files {
                // Refuse a symlinked destination before anything reads or
                // writes through it; the verified standardized URL is what
                // every operation below uses.
                let verifiedFile: URL
                do {
                    verifiedFile = try SafeMountPath.verifiedFileURL(file.url,
                                                                     relativeTo: mountURL)
                } catch {
                    throw CoverError.writeFailed(error.localizedDescription)
                }
                if isAlreadyWritten(file.data, at: verifiedFile) {
                    continue
                }
                // The prior generation is read through the same verified path,
                // capped at the larger cover size, so a symlinked or oversized
                // pre-existing file is never loaded (and never rolled back
                // through).
                let prior = try? SafeMountPath.readVerifiedFile(
                    verifiedFile, relativeTo: mountURL,
                    maximumBytes: max(bytes68, bytes112))
                let existed = FileManager.default.fileExists(atPath: verifiedFile.path)
                let temporary = try writeTemporary(file.data, for: verifiedFile,
                                                   in: directory)
                do {
                    try publishGuard?(verifiedFile)
                    try publish(temporary, to: verifiedFile)
                    // The published file must read back at the exact length.
                    guard let attributes = try? FileManager.default.attributesOfItem(
                              atPath: verifiedFile.path),
                          let size = attributes[.size] as? NSNumber,
                          size.intValue == file.data.count else {
                        throw CoverError.wrongLength(
                            "\(verifiedFile.lastPathComponent) is not \(file.data.count) bytes")
                    }
                } catch {
                    try? FileManager.default.removeItem(at: temporary)
                    throw error
                }
                rollbackStack.append((verifiedFile, prior, existed))
            }
        } catch {
            // Roll back every publish this run made, newest first, so the
            // pair returns to the generation it held before the failure.
            for entry in rollbackStack.reversed() {
                if !entry.existed {
                    try? FileManager.default.removeItem(at: entry.url)
                } else if let prior = entry.prior {
                    try? prior.write(to: entry.url, options: .atomic)
                }
                // Existed but unreadable before: leave the new bytes rather
                // than delete a file this run did not create.
            }
            throw error
        }
        return files.map(\.url)
    }

    private static func isAlreadyWritten(_ data: Data, at url: URL) -> Bool {
        guard let attributes = try? FileManager.default.attributesOfItem(
                  atPath: url.path),
              let size = attributes[.size] as? NSNumber,
              size.intValue == data.count else {
            return false
        }
        return (try? Data(contentsOf: url)) == data
    }

    /// Temporary file in the same directory, then a rename. Same volume, so the
    /// replace is atomic; a reader sees the old cover or the new one and never a
    /// half-written tile, which is §9.10's "one failed open and not a corrupt
    /// index" applied to the cover's own file.
    private static func writeTemporary(_ data: Data, for url: URL,
                                       in directory: URL) throws -> URL {
        let temporary = directory.appendingPathComponent(
            ".\(url.lastPathComponent).\(UUID().uuidString).tmp")
        do {
            try data.write(to: temporary, options: .withoutOverwriting)
        } catch {
            throw CoverError.writeFailed(error.localizedDescription)
        }
        return temporary
    }

    private static func publish(_ temporary: URL, to url: URL) throws {
        do {
            if FileManager.default.fileExists(atPath: url.path) {
                _ = try FileManager.default.replaceItemAt(url,
                                                          withItemAt: temporary)
            } else {
                try FileManager.default.moveItem(at: temporary, to: url)
            }
        } catch {
            try? FileManager.default.removeItem(at: temporary)
            throw CoverError.writeFailed(error.localizedDescription)
        }
    }
}
