// DenPod companion — split from CompanionStore.swift.

import Foundation
import AVFoundation
import CoreMedia
import AudioToolbox
import DenPodCompanion

// MARK: - reading a Mac file

/// One file's facts, as the scan measured them.
struct InspectedFile: Sendable {
    let hash: ContentHash
    let bytes: UInt64
    let format: AudioFormat
    let sampleRate: UInt32
    let bitDepth: UInt16
    /// Measured beside the rate, for the transcoder's automatic AAC
    /// bitrate cap (mono 160 kbps, stereo 320 kbps). Two when the file
    /// carries no readable description — the same neutral default the
    /// rate and depth fall back to above.
    let channels: UInt32
}

/// What §9.9's record takes from a Mac file's own tags and duration.
///
/// A field the file does not carry is empty or zero, never inferred: §9.9's
/// `Unknown//Unsorted` exists for exactly the file whose tags are absent, and a
/// made-up artist would put it in the wrong list.
struct IndexFacts: Sendable {
    let title: String
    let artist: String
    let albumArtist: String
    let album: String
    let year: UInt16
    let track: UInt16
    let disc: UInt16
    let durationMilliseconds: UInt64

    /// The artist §9.9's record carries: the album artist when the file
    /// names one (a compilation's tracks credit their own performers, but
    /// the album belongs to its album artist), else the track artist.
    var displayArtist: String {
        let albumArtist = albumArtist.trimmingCharacters(in: .whitespacesAndNewlines)
        return albumArtist.isEmpty ? artist : albumArtist
    }
}

/// What a Mac file is, for the staged track.
///
/// The hash is the file's identity (§7.7), so it is computed from the same
/// streaming `ContentHash` the planner and executor use. The format, rate and
/// depth come from CoreAudio's own description when one is available; the
/// extension is the fallback, not the truth. A file CoreAudio cannot open is
/// still added with the extension's format, because §7.7 would rather convert a
/// file it can read later than refuse a file whose tag is missing.
enum AudioInspection {

    static func inspect(_ url: URL) async -> InspectedFile? {
        await Task.detached(priority: .utility) {
            // A symlink is staged through its target: libraries on external
            // volumes, and a staged file that itself lives on the device
            // volume, are commonly links. What must hold is that the link
            // (or the file itself) resolves to a regular, non-empty file —
            // a dangling link, a link to a directory, or a link to a
            // non-regular file is still refused, exactly as the file itself
            // would be.
            let resolved = url.standardizedFileURL.resolvingSymlinksInPath()
            let keys: Set<URLResourceKey> = [
                .isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey,
            ]
            guard let values = try? resolved.resourceValues(forKeys: keys),
                  values.isRegularFile == true,
                  values.isSymbolicLink != true,
                  let size = values.fileSize, size > 0,
                  let hash = try? ContentHash.of(fileAt: resolved) else {
                return nil
            }

            let technical = await technicalFacts(for: url)
            return InspectedFile(hash: hash,
                                 bytes: UInt64(size),
                                 format: technical.format,
                                 sampleRate: technical.sampleRate,
                                 bitDepth: technical.bitDepth,
                                 channels: technical.channels)
        }.value
    }

    /// The codec the file at `url` actually is, from its own audio stream
    /// description (`kAudioFormatAppleLossless` vs `kAudioFormatMPEG4AAC`
    /// and friends) — or nil when the file has no readable audio track, in
    /// which case callers fall back to extension/source inference. This is
    /// what stops an ALAC `.m4a` on the device being labelled AAC-LC just
    /// because the blanket toggle is currently on.
    static func actualFormat(for url: URL) async -> AudioFormat? {
        let asset = AVURLAsset(url: url)
        guard let tracks = try? await asset.loadTracks(withMediaType: .audio),
              let track = tracks.first,
              let descriptions = try? await track.load(.formatDescriptions),
              let description = descriptions.first,
              let asbd = CMAudioFormatDescriptionGetStreamBasicDescription(
                  description)?.pointee else {
            return nil
        }
        switch asbd.mFormatID {
        case kAudioFormatAppleLossless:
            return .alac
        case kAudioFormatMPEG4AAC:
            return .aacLC
        case kAudioFormatMPEG4AAC_HE, kAudioFormatMPEG4AAC_HE_V2:
            return .heAAC
        case kAudioFormatFLAC:
            return .flac
        case kAudioFormatMPEGLayer3:
            return .mp3
        case kAudioFormatOpus:
            return .opus
        case kAudioFormatLinearPCM:
            return format(forExtension: url.pathExtension) == .aiff
                ? .aiff : .wav
        default:
            return nil
        }
    }

    private static func technicalFacts(for url: URL)
        async -> (format: AudioFormat, sampleRate: UInt32, bitDepth: UInt16,
                  channels: UInt32)
    {
        var format = format(forExtension: url.pathExtension)
        var sampleRate: UInt32 = 44_100
        var bitDepth: UInt16 = 16
        var channels: UInt32 = 2

        let asset = AVURLAsset(url: url)
        if let tracks = try? await asset.loadTracks(withMediaType: .audio),
           let track = tracks.first,
           let descriptions = try? await track.load(.formatDescriptions),
           let description = descriptions.first,
           let asbd = CMAudioFormatDescriptionGetStreamBasicDescription(description)?
            .pointee {

            let rounded = asbd.mSampleRate.rounded()
            if rounded.isFinite, rounded >= 8_000,
               rounded <= Double(UInt32.max) {
                sampleRate = UInt32(rounded)
            }
            if asbd.mBitsPerChannel > 0 {
                bitDepth = UInt16(clamping: asbd.mBitsPerChannel)
            }
            if asbd.mChannelsPerFrame > 0 {
                channels = UInt32(asbd.mChannelsPerFrame)
            }

            switch asbd.mFormatID {
            case kAudioFormatAppleLossless:
                format = .alac
            case kAudioFormatMPEG4AAC:
                format = .aacLC
            case kAudioFormatMPEG4AAC_HE, kAudioFormatMPEG4AAC_HE_V2:
                format = .heAAC
            case kAudioFormatFLAC:
                format = .flac
            case kAudioFormatMPEGLayer3:
                format = .mp3
            case kAudioFormatOpus:
                format = .opus
            default:
                break
            }
        }

        return (format, sampleRate, bitDepth, channels)
    }

    /// §9.9's record fields as the file's own tags state them.
    ///
    /// Common metadata covers title, artist and album across the containers the
    /// device plays. Track and disc numbers, and the album artist, are
    /// container-specific tags that AVFoundation's `commonKey` vocabulary has
    /// no key for — ID3's `TRCK`/`TPOS`/`TPE2`, MP4's `trkn`/`disk`/`aART` and
    /// FLAC's `TRACKNUMBER`/`DISCNUMBER`/`ALBUMARTIST` — so they are read from
    /// the file's own bytes by `DenPodIndexWriter`, which is where the
    /// record's two number fields are defined. A file that does not carry them
    /// is zero, never a guess: a wrong number decides an album's order, and a
    /// missing one falls back to the path.
    ///
    /// The duration is the asset's own, in milliseconds.
    static func indexFacts(for url: URL) async -> IndexFacts {
        await Task.detached(priority: .utility) {
            let asset = AVURLAsset(url: url)

            var title = ""
            var artist = ""
            var album = ""
            var year: UInt16 = 0
            var durationMilliseconds: UInt64 = 0
            let numbers = DenPodIndexWriter.numbers(at: url)
            // AVFoundation's common-key vocabulary has no album-artist key
            // either (no `commonKeyAlbumArtist` exists): the tag lives in
            // the container — ID3 `TPE2`, MP4 `aART`, Vorbis `ALBUMARTIST`
            // — so it is read from the file's own bytes beside the track
            // and disc numbers, by the same parser.
            let albumArtist = DenPodIndexWriter.albumArtist(at: url)

            if let duration = try? await asset.load(.duration) {
                let seconds = duration.seconds
                if seconds.isFinite, seconds > 0 {
                    durationMilliseconds = UInt64((seconds * 1000).rounded())
                }
            }

            if let items = try? await asset.load(.commonMetadata) {
                for item in items {
                    guard let key = item.commonKey,
                          let text = try? await item.load(.stringValue) else {
                        continue
                    }
                    switch key {
                    case .commonKeyTitle:
                        title = text
                    case .commonKeyArtist:
                        artist = text
                    case .commonKeyAlbumName:
                        album = text
                    case .commonKeyCreationDate:
                        let digits = text.prefix(4)
                        if digits.count == 4 { year = UInt16(digits) ?? 0 }
                    default:
                        break
                    }
                }
            }

            return IndexFacts(title: title,
                              artist: artist,
                              albumArtist: albumArtist,
                              album: album,
                              year: year,
                              track: numbers.track,
                              disc: numbers.disc,
                              durationMilliseconds: durationMilliseconds)
        }.value
    }

    static func format(forExtension pathExtension: String) -> AudioFormat {
        switch pathExtension.lowercased() {
        case "flac": return .flac
        case "alac": return .alac
        case "m4a", "m4b", "mp4", "aac": return .aacLC
        case "wav", "wave": return .wav
        case "aif", "aiff", "aifc": return .aiff
        case "mp3": return .mp3
        case "ogg", "oga": return .vorbis
        case "opus": return .opus
        case "wma": return .wma
        case "ape": return .ape
        case "dsf", "dff": return .dsd
        default: return .unknown
        }
    }

    /// SHA-256 of the file's embedded cover art, or nil when the file carries
    /// none or is unreachable. Two tracks in one album with different cover
    /// hashes have different images attached (the archaeology mismatched-cover
    /// check, BA2); the hash is of the raw artwork bytes, not a re-encode.
    static func coverHash(for url: URL) async -> ContentHash? {
        await Task.detached(priority: .utility) {
            let asset = AVURLAsset(url: url)
            guard let items = try? await asset.load(.commonMetadata) else {
                return nil
            }
            for item in items {
                let isArtwork = item.commonKey == .commonKeyArtwork
                    || item.identifier == .iTunesMetadataCoverArt
                    || item.identifier == .id3MetadataAttachedPicture
                guard isArtwork,
                      let data = try? await item.load(.dataValue),
                      !data.isEmpty else { continue }
                return ContentHash.of(data: data)
            }
            return nil
        }.value
    }
}
