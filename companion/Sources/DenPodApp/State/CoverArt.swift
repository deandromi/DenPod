// DenPod companion — split from CompanionStore.swift.

import Foundation
import AVFoundation
import DenPodCompanion

// MARK: - §7.5's cover, in the order it prefers

/// Where a cover's bytes come from, before anything is rendered.
///
/// §7.5: "Cover art comes from the file's own metadata first, and only for files
/// that have none does the app look it up in a metadata database." The database
/// is not consulted here at all — it is a network call with its own decision —
/// so this is the first two rungs only: the file's own art, then a cover a person
/// put beside the album. A file with neither returns nil and §7.5's `lookUp`
/// stays available to the caller.
enum CoverArt {

    static func imageData(for url: URL) async -> Data? {
        if let embedded = await embeddedArtwork(for: url) { return embedded }
        return folderArtwork(beside: url)
    }

    /// APIC in ID3, `covr` in iTunes/MP4, `artwork` in QuickTime. The common
    /// `commonKeyArtwork` is tried first because it is the one key AVFoundation
    /// maps across containers; the per-container keys catch art it did not.
    private static func embeddedArtwork(for url: URL) async -> Data? {
        let asset = AVURLAsset(url: url)

        if let items = try? await asset.load(.commonMetadata) {
            for item in items where item.commonKey == .commonKeyArtwork {
                if let data = try? await item.load(.dataValue), !data.isEmpty {
                    return data
                }
            }
        }

        let formats: [AVMetadataFormat] = [
            .id3Metadata, .iTunesMetadata, .quickTimeMetadata,
        ]
        for format in formats {
            guard let items = try? await asset.loadMetadata(for: format) else {
                continue
            }
            for item in items {
                guard let data = try? await item.load(.dataValue),
                      isImage(data) else { continue }
                return data
            }
        }
        return nil
    }

    /// The formats' own metadata holds text and numbers too; only the artwork
    /// item's bytes are an image, and its signature is what says so. The three
    /// signatures cover what taggers write: JPEG, PNG and GIF, with BMP and TIFF
    /// as the two older ones still found on disk.
    private static func isImage(_ data: Data) -> Bool {
        guard data.count >= 4 else { return false }
        let b = [UInt8](data.prefix(4))
        return (b[0] == 0xFF && b[1] == 0xD8)                     // JPEG
            || (b[0] == 0x89 && b[1] == 0x50 && b[2] == 0x4E && b[3] == 0x47)
            || (b[0] == 0x47 && b[1] == 0x49 && b[2] == 0x46)     // GIF
            || (b[0] == 0x42 && b[1] == 0x4D)                     // BMP
            || (b[0] == 0x49 && b[1] == 0x49 && b[2] == 0x2A)     // TIFF LE
            || (b[0] == 0x4D && b[1] == 0x4D && b[2] == 0x00)     // TIFF BE
    }

    /// A cover a person put beside the album. The three names are the ones a
    /// folder of music actually uses; matching is case-insensitive so `Cover.PNG`
    /// from another machine still counts.
    private static func folderArtwork(beside url: URL) -> Data? {
        let directory = url.deletingLastPathComponent()
        guard let entries = try? FileManager.default.contentsOfDirectory(
                  atPath: directory.path) else {
            return nil
        }
        for wanted in ["cover.jpg", "cover.png", "folder.jpg"] {
            guard let match = entries.first(where: {
                $0.lowercased() == wanted
            }) else { continue }
            if let data = try? Data(contentsOf: directory
                .appendingPathComponent(match)), !data.isEmpty {
                return data
            }
        }
        return nil
    }
}
