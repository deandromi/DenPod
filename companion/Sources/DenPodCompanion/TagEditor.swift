// DenPod companion — the Tag & Cover Editor and the Library Archaeology
// auto-fixer (roadmap #13's repair half).
//
// `LibraryArchaeology` looks and reports; this file repairs. `TagEditor`
// rewrites a track's tags in place — losslessly: the audio payload is copied
// byte-for-byte into a temporary file, verified against the original, and only
// then atomically renamed over the source, so a failed edit never corrupts a
// single audio frame and never leaves the original touched.
// `ArchaeologyFixPlanner` turns an `ArchaeologyReport` into deterministic
// one-click repair actions for the two findings that have a safe automatic
// answer — mismatched covers and inconsistent disc numbering — and never
// deletes a file or touches a sample.
//
// The tag vocabulary matches `DenPodIndexTags` and `MusicalXRay` exactly:
// ID3v2's `TIT2`/`TPE1`/`TALB`/`TPE2`/`TCON`/`TDRC`/`TRCK`/`TPOS`/`TCOM`/
// `COMM`/`TIPL`/`APIC`, FLAC's Vorbis comments and `METADATA_BLOCK_PICTURE`,
// MP4's `moov/udta/meta/ilst` items (`©nam`, `aART`, `trkn`, `disk`, `covr`,
// `----`), WAV's `LIST/INFO` plus an `id3 ` chunk, and AIFF's `ID3 ` chunk.
// Credits are written as standard `TIPL` pairs, Vorbis role comments, or
// iTunes freeform atoms, so `MusicalXRayIndex`'s own parsers read them back.
//
// Three rules bind every rewrite here:
//   - Strict parsing. A container this file cannot parse completely is refused
//     (`corruptContainer`) rather than partially rewritten; a tag area using
//     transformations this file cannot reproduce (unsynchronised ID3,
//     compressed/encrypted frames, ID3v2.2) is refused (`unsupportedFormat`).
//   - Hybrid editing. A field the patch does not touch keeps its original
//     bytes verbatim — original frame payloads, comment strings, atom bodies —
//     so an unrelated edit never re-encodes what it was not asked to change.
//   - Atomic publish. The rewritten bytes go to a temporary file in the same
//     directory, are fsynced, read back and verified (audio and tags), and only
//     then replace the original — the pattern `DenPodIndexWriter` and
//     `DenPodCoverWriter` established. Any failure before the rename leaves
//     the original file untouched.
//
// Symlink guard: the target file itself may not be a symlink; the path is
// resolved to its realpath and every operation runs through the resolved URL,
// which is re-checked before the replace so a raced symlink swap is caught
// (the same class of guard `SafeMountPath` applies inside a mount).

import Foundation

// MARK: - public model

/// One logical tag field — the unit a patch touches and a snapshot carries.
/// Each container maps its native keys onto these fields.
private enum TagField: CaseIterable {
    case title, artist, album, albumArtist, genre, year
    case track, disc, composer, comment, credits, cover
}

/// A set of tag edits. A `nil` field leaves the existing tag untouched; a
/// non-nil string replaces it (an empty or whitespace-only string clears the
/// tag); a non-nil number replaces it (values outside 1...999 for track/disc
/// numbers, or 1...9999 for the year, are treated as absent — the standing
/// rule that an absurd tag is ignored rather than obeyed). `removeCover` wins
/// over `coverImageData`. `credits` replaces the whole credit list when
/// non-nil; an empty array clears it.
public struct TrackTagPatch: Codable, Equatable, Sendable {
    public let title: String?
    public let artist: String?
    public let album: String?
    public let albumArtist: String?
    public let genre: String?
    public let year: Int?
    public let trackNumber: Int?
    public let trackTotal: Int?
    public let discNumber: Int?
    public let discTotal: Int?
    public let composer: String?
    public let comment: String?
    /// JPEG or PNG bytes. The MIME type comes from `coverMimeType` when given,
    /// else from the image's magic bytes; anything else is refused.
    public let coverImageData: Data?
    public let coverMimeType: String?
    /// Removes the embedded cover. Takes precedence over `coverImageData`.
    public let removeCover: Bool
    /// Replaces the whole credit list; written as `TIPL` (ID3), role comments
    /// (FLAC) or iTunes freeform atoms (MP4) so Musical X-Ray reads them back.
    public let credits: [TrackCredit]?

    public init(title: String? = nil, artist: String? = nil, album: String? = nil,
                albumArtist: String? = nil, genre: String? = nil, year: Int? = nil,
                trackNumber: Int? = nil, trackTotal: Int? = nil,
                discNumber: Int? = nil, discTotal: Int? = nil,
                composer: String? = nil, comment: String? = nil,
                coverImageData: Data? = nil, coverMimeType: String? = nil,
                removeCover: Bool = false, credits: [TrackCredit]? = nil) {
        self.title = title
        self.artist = artist
        self.album = album
        self.albumArtist = albumArtist
        self.genre = genre
        self.year = year
        self.trackNumber = trackNumber
        self.trackTotal = trackTotal
        self.discNumber = discNumber
        self.discTotal = discTotal
        self.composer = composer
        self.comment = comment
        self.coverImageData = coverImageData
        self.coverMimeType = coverMimeType
        self.removeCover = removeCover
        self.credits = credits
    }
}

/// The containers this editor can rewrite. Recognised by magic bytes, never
/// by extension — the same dispatch rule `DenPodIndexTags` uses.
public enum TagFormat: String, CaseIterable, Codable, Sendable {
    case flac, mp3, mp4, wav, aiff
}

/// Everything `readTags` knows about one file. A `nil` field is absent — never
/// an invented value (§7.5). Numbers outside 1...999 (year 1...9999) read as
/// absent, matching the index's own sanity rules.
public struct TrackTagSnapshot: Codable, Equatable, Sendable {
    public let format: TagFormat
    public let title: String?
    public let artist: String?
    public let album: String?
    public let albumArtist: String?
    public let genre: String?
    public let year: Int?
    public let trackNumber: Int?
    public let trackTotal: Int?
    public let discNumber: Int?
    public let discTotal: Int?
    public let composer: String?
    public let comment: String?
    public let coverImageData: Data?
    public let coverMimeType: String?
    public let credits: [TrackCredit]

    public init(format: TagFormat, title: String? = nil, artist: String? = nil,
                album: String? = nil, albumArtist: String? = nil, genre: String? = nil,
                year: Int? = nil, trackNumber: Int? = nil, trackTotal: Int? = nil,
                discNumber: Int? = nil, discTotal: Int? = nil, composer: String? = nil,
                comment: String? = nil, coverImageData: Data? = nil,
                coverMimeType: String? = nil, credits: [TrackCredit] = []) {
        self.format = format
        self.title = title
        self.artist = artist
        self.album = album
        self.albumArtist = albumArtist
        self.genre = genre
        self.year = year
        self.trackNumber = trackNumber
        self.trackTotal = trackTotal
        self.discNumber = discNumber
        self.discTotal = discTotal
        self.composer = composer
        self.comment = comment
        self.coverImageData = coverImageData
        self.coverMimeType = coverMimeType
        self.credits = credits
    }

    /// Whether the snapshot carries anything for `field` — the condition under
    /// which a touched field is re-emitted rather than cleared.
    fileprivate func hasValue(for field: TagField) -> Bool {
        switch field {
        case .title: return title != nil
        case .artist: return artist != nil
        case .album: return album != nil
        case .albumArtist: return albumArtist != nil
        case .genre: return genre != nil
        case .year: return year != nil
        case .track: return trackNumber != nil || trackTotal != nil
        case .disc: return discNumber != nil || discTotal != nil
        case .composer: return composer != nil
        case .comment: return comment != nil
        case .credits: return !credits.isEmpty
        case .cover: return coverImageData != nil
        }
    }
}

/// What one successful edit reports.
public struct TagEditResult: Equatable, Sendable {
    public let format: TagFormat
    /// The size of the file after the edit.
    public let bytesWritten: Int
    /// Audio payload bytes verified byte-for-byte identical to the original.
    public let preservedAudioBytes: Int
    /// The written file was read back and its tags and audio verified.
    public let verifiedReadback: Bool

    public init(format: TagFormat, bytesWritten: Int, preservedAudioBytes: Int,
                verifiedReadback: Bool) {
        self.format = format
        self.bytesWritten = bytesWritten
        self.preservedAudioBytes = preservedAudioBytes
        self.verifiedReadback = verifiedReadback
    }
}

public enum TagEditorError: LocalizedError, Equatable, Sendable {
    /// The target file is a symlink; the editor refuses to write through one.
    case symlinkRefused(path: String)
    /// The container is recognised but cannot be rewritten safely, or the
    /// patch asks for something the format cannot carry (a non-JPEG/PNG cover).
    case unsupportedFormat(path: String, detail: String)
    /// The container is malformed; the original is left untouched.
    case corruptContainer(path: String, detail: String)
    /// The audio payload in the rewritten bytes differs from the original.
    /// Thrown before the rename, so the original file is never replaced.
    case audioPayloadMismatch(path: String)
    case ioFailed(path: String, underlying: String)

    public var errorDescription: String? {
        switch self {
        case .symlinkRefused(let path):
            return "refusing to edit symlinked file \(path)"
        case .unsupportedFormat(let path, let detail):
            return "cannot edit \(path): \(detail)"
        case .corruptContainer(let path, let detail):
            return "refusing to edit corrupt container \(path): \(detail)"
        case .audioPayloadMismatch(let path):
            return "audio payload verification failed for \(path); the original was not replaced"
        case .ioFailed(let path, let underlying):
            return "I/O failed for \(path): \(underlying)"
        }
    }
}

/// One deterministic repair the planner proposes. Every action carries the
/// file URLs it needs, so an emitted action is applicable as-is; the planner
/// never emits an action for a track without a `fileURL`.
public enum ArchaeologyFixAction: Equatable, Hashable, Sendable {
    /// Copy the album's majority cover from the donor track onto a track that
    /// is missing it or carries a different one. Audio is never touched.
    case propagateCover(targetPath: String, targetURL: URL,
                        donorPath: String, donorURL: URL,
                        album: String, findingID: String)
    /// Normalise disc tags. A `nil` number means "leave unchanged" — the same
    /// semantics as `TrackTagPatch`.
    case normalizeDiscNumbering(targetPath: String, targetURL: URL,
                                discNumber: Int?, discTotal: Int?,
                                album: String, findingID: String)
}

extension ArchaeologyFixAction {
    var targetPath: String {
        switch self {
        case .propagateCover(let path, _, _, _, _, _): return path
        case .normalizeDiscNumbering(let path, _, _, _, _, _): return path
        }
    }

    var kindRank: Int {
        switch self {
        case .propagateCover: return 0
        case .normalizeDiscNumbering: return 1
        }
    }

    var tieBreak: String {
        switch self {
        case .propagateCover(_, _, let donorPath, _, _, _): return donorPath
        case .normalizeDiscNumbering(_, _, let number, let total, _, _):
            return "\(number.map(String.init) ?? "-")/\(total.map(String.init) ?? "-")"
        }
    }
}

// MARK: - TagEditor

public enum TagEditor {

    // MARK: public API

    /// Read the tags of the file at `url`. The file is opened through the
    /// symlink guard; a container that cannot be parsed completely throws
    /// `corruptContainer` rather than guessing.
    public static func readTags(from url: URL) throws -> TrackTagSnapshot {
        let target = try verifiedTarget(url)
        let data = try readData(target)
        let format = try detectFormat(data, path: target.path)
        return try snapshot(from: data, format: format, path: target.path)
    }

    /// Apply `patch` to the file at `url`, losslessly and atomically. The
    /// audio payload is verified byte-for-byte in memory, written to a
    /// temporary file in the same directory, fsynced, read back and verified
    /// again (audio and tags), and only then renamed over the original. Any
    /// failure before the rename leaves the original file untouched.
    @discardableResult
    public static func apply(_ patch: TrackTagPatch, to url: URL) throws -> TagEditResult {
        let target = try verifiedTarget(url)
        let original = try readData(target)
        let format = try detectFormat(original, path: target.path)
        let plan = try buildPlan(format: format, original: original,
                                 patch: patch, path: target.path)
        try verifyAudio(plan, original: original, path: target.path)

        let fileManager = FileManager.default
        let directory = target.deletingLastPathComponent()
        let temporary = directory.appendingPathComponent(
            ".\(target.lastPathComponent)-\(UUID().uuidString).tmp")
        do {
            try plan.newData.write(to: temporary, options: .withoutOverwriting)
            let handle = try FileHandle(forWritingTo: temporary)
            do {
                try handle.synchronize()
                try handle.close()
            } catch {
                try? handle.close()
                throw error
            }
        } catch {
            try? fileManager.removeItem(at: temporary)
            throw TagEditorError.ioFailed(path: target.path,
                                          underlying: error.localizedDescription)
        }

        // Verify the temporary BEFORE it replaces the original: the bytes on
        // disk must carry the same audio and read back as the expected tags.
        do {
            let written = try readData(temporary)
            guard written.count == plan.newData.count else {
                throw TagEditorError.ioFailed(path: target.path,
                                              underlying: "temporary file length mismatch")
            }
            try verifyAudio(plan, original: original, path: target.path, written: written)
            let readback = try snapshot(from: written, format: format, path: target.path)
            guard readback == plan.expectedSnapshot else {
                throw TagEditorError.ioFailed(path: target.path,
                                              underlying: "tag readback verification failed")
            }
        } catch {
            try? fileManager.removeItem(at: temporary)
            throw error
        }

        // Carry the original's permissions onto the replacement, and re-check
        // the symlink guard so a swap raced between read and rename is caught.
        if let attributes = try? fileManager.attributesOfItem(atPath: target.path),
           let permissions = attributes[.posixPermissions] {
            try? fileManager.setAttributes([.posixPermissions: permissions],
                                           ofItemAtPath: temporary.path)
        }
        _ = try verifiedTarget(target)

        do {
            if fileManager.fileExists(atPath: target.path) {
                _ = try fileManager.replaceItemAt(target, withItemAt: temporary)
            } else {
                try fileManager.moveItem(at: temporary, to: target)
            }
        } catch {
            try? fileManager.removeItem(at: temporary)
            throw TagEditorError.ioFailed(path: target.path,
                                          underlying: error.localizedDescription)
        }

        // Post-replace readback. The temporary was verified byte-for-byte and
        // the rename is atomic, so this is insurance rather than expectation.
        let published = try readData(target)
        try verifyAudio(plan, original: original, path: target.path, written: published)
        let publishedSnapshot = try snapshot(from: published, format: format, path: target.path)
        guard publishedSnapshot == plan.expectedSnapshot else {
            throw TagEditorError.ioFailed(path: target.path,
                                          underlying: "published file failed tag readback")
        }

        return TagEditResult(format: format,
                             bytesWritten: plan.newData.count,
                             preservedAudioBytes: plan.preservedAudioBytes,
                             verifiedReadback: true)
    }

    /// Execute one planner action. Cover propagation reads the donor's embedded
    /// cover through `readTags` and applies it to the target; disc
    /// normalisation applies the carried numbers. Both go through the same
    /// lossless pipeline as `apply(_:to:)`.
    @discardableResult
    public static func apply(_ action: ArchaeologyFixAction) throws -> TagEditResult {
        switch action {
        case .propagateCover(_, let targetURL, let donorPath, let donorURL, _, _):
            let donor = try readTags(from: donorURL)
            guard let imageData = donor.coverImageData else {
                throw TagEditorError.ioFailed(
                    path: donorPath,
                    underlying: "the donor track carries no cover image to propagate")
            }
            return try apply(TrackTagPatch(coverImageData: imageData,
                                           coverMimeType: donor.coverMimeType),
                             to: targetURL)
        case .normalizeDiscNumbering(_, let targetURL, let discNumber, let discTotal, _, _):
            return try apply(TrackTagPatch(discNumber: discNumber, discTotal: discTotal),
                             to: targetURL)
        }
    }

    // MARK: - symlink guard and format dispatch

    /// Refuse a symlinked target, resolve the realpath, and answer the URL
    /// every subsequent operation must use. Intermediate symlinks (macOS's
    /// `/var`, `/tmp`) are resolved rather than refused — only the file itself
    /// may not be a link, which is the edit-through-a-link hazard.
    private static func verifiedTarget(_ url: URL) throws -> URL {
        let standardized = url.standardizedFileURL
        if let values = try? standardized.resourceValues(forKeys: [.isSymbolicLinkKey]),
           values.isSymbolicLink == true {
            throw TagEditorError.symlinkRefused(path: standardized.path)
        }
        let resolved = standardized.resolvingSymlinksInPath().standardizedFileURL
        if let values = try? resolved.resourceValues(forKeys: [.isSymbolicLinkKey]),
           values.isSymbolicLink == true {
            throw TagEditorError.symlinkRefused(path: resolved.path)
        }
        guard let values = try? resolved.resourceValues(forKeys: [.isRegularFileKey]),
              values.isRegularFile == true else {
            throw TagEditorError.ioFailed(path: resolved.path,
                                          underlying: "not a regular file")
        }
        return resolved
    }

    private static func readData(_ url: URL) throws -> Data {
        do {
            return try Data(contentsOf: url)
        } catch {
            throw TagEditorError.ioFailed(path: url.path,
                                          underlying: error.localizedDescription)
        }
    }

    /// The container's own signature, in the same order and with the same
    /// vocabulary as `DenPodIndexTags.numbers(in:)`.
    private static func detectFormat(_ data: Data, path: String) throws -> TagFormat {
        let base = data.startIndex
        if data.count >= 4,
           data[base] == 0x66, data[base + 1] == 0x4C,       // "fLaC"
           data[base + 2] == 0x61, data[base + 3] == 0x43 {
            return .flac
        }
        if data.count >= 3,
           data[base] == 0x49, data[base + 1] == 0x44, data[base + 2] == 0x33 {  // "ID3"
            return .mp3
        }
        if data.count >= 2, data[base] == 0xFF, data[base + 1] & 0xE0 == 0xE0 {
            return .mp3                                       // bare MPEG frame sync
        }
        if data.count >= 12,
           fourcc(data, at: base, length: 4) == "RIFF",
           fourcc(data, at: base + 8, length: 4) == "WAVE" {
            return .wav
        }
        if data.count >= 12, fourcc(data, at: base, length: 4) == "FORM" {
            let form = fourcc(data, at: base + 8, length: 4)
            if form == "AIFF" || form == "AIFC" { return .aiff }
        }
        if data.count >= 8 {
            let type = fourcc(data, at: base + 4, length: 4)
            if ["ftyp", "moov", "mdat", "free", "wide", "skip", "pnot"].contains(type) {
                return .mp4
            }
        }
        throw TagEditorError.unsupportedFormat(
            path: path, detail: "unrecognised container magic bytes")
    }

    private static func snapshot(from data: Data, format: TagFormat,
                                 path: String) throws -> TrackTagSnapshot {
        switch format {
        case .flac:
            return try flacSnapshot(parseFLAC(data, path: path), data: data, path: path)
        case .mp3:
            return id3Snapshot(try mp3ID3Document(data, path: path, mode: .read),
                               data: data, format: .mp3)
        case .mp4:
            return try mp4Snapshot(parseMP4(data, path: path), data: data, path: path)
        case .wav:
            return try wavSnapshot(parseWAV(data, path: path, mode: .read),
                                   data: data, path: path)
        case .aiff:
            return id3Snapshot(try parseAIFF(data, path: path, mode: .read).id3,
                               data: data, format: .aiff)
        }
    }

    // MARK: - the rewrite plan

    /// The rewritten file plus the ranges that prove the audio survived.
    private struct RewritePlan {
        let newData: Data
        /// (original range, new range) pairs whose bytes must be identical.
        let audioPairs: [(original: Range<Int>, new: Range<Int>)]
        let expectedSnapshot: TrackTagSnapshot

        var preservedAudioBytes: Int {
            audioPairs.reduce(0) { $0 + $1.original.count }
        }
    }

    private static func buildPlan(format: TagFormat, original: Data,
                                  patch: TrackTagPatch, path: String) throws -> RewritePlan {
        switch format {
        case .flac: return try buildFLACPlan(original: original, patch: patch, path: path)
        case .mp3: return try buildMP3Plan(original: original, patch: patch, path: path)
        case .mp4: return try buildMP4Plan(original: original, patch: patch, path: path)
        case .wav: return try buildWAVPlan(original: original, patch: patch, path: path)
        case .aiff: return try buildAIFFPlan(original: original, patch: patch, path: path)
        }
    }

    private static func verifyAudio(_ plan: RewritePlan, original: Data, path: String,
                                    written: Data? = nil) throws {
        let candidate = written ?? plan.newData
        for pair in plan.audioPairs {
            guard pair.original.lowerBound >= original.startIndex,
                  pair.original.upperBound <= original.endIndex,
                  pair.new.lowerBound >= candidate.startIndex,
                  pair.new.upperBound <= candidate.endIndex,
                  original[pair.original] == candidate[pair.new] else {
                throw TagEditorError.audioPayloadMismatch(path: path)
            }
        }
    }

    // MARK: - patch merging

    /// Which fields the patch touches. Track and disc carry their number and
    /// total separately because some homes (WAV's `ITRK`) hold only the number.
    private struct PatchTouch {
        let title: Bool
        let artist: Bool
        let album: Bool
        let albumArtist: Bool
        let genre: Bool
        let year: Bool
        let trackNumber: Bool
        let trackTotal: Bool
        let discNumber: Bool
        let discTotal: Bool
        let composer: Bool
        let comment: Bool
        let credits: Bool
        let cover: Bool

        init(_ patch: TrackTagPatch) {
            title = patch.title != nil
            artist = patch.artist != nil
            album = patch.album != nil
            albumArtist = patch.albumArtist != nil
            genre = patch.genre != nil
            year = patch.year != nil
            trackNumber = patch.trackNumber != nil
            trackTotal = patch.trackTotal != nil
            discNumber = patch.discNumber != nil
            discTotal = patch.discTotal != nil
            composer = patch.composer != nil
            comment = patch.comment != nil
            credits = patch.credits != nil
            cover = patch.coverImageData != nil || patch.removeCover
        }

        var track: Bool { trackNumber || trackTotal }
        var disc: Bool { discNumber || discTotal }

        func contains(_ field: TagField) -> Bool {
            switch field {
            case .title: return title
            case .artist: return artist
            case .album: return album
            case .albumArtist: return albumArtist
            case .genre: return genre
            case .year: return year
            case .track: return track
            case .disc: return disc
            case .composer: return composer
            case .comment: return comment
            case .credits: return credits
            case .cover: return cover
            }
        }

        var isEmpty: Bool {
            !(title || artist || album || albumArtist || genre || year
              || track || disc || composer || comment || credits || cover)
        }
    }

    fileprivate static func normalizedText(_ value: String?) -> String? {
        guard let value else { return nil }
        let trimmed = value.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? nil : trimmed
    }

    /// 1...999, else absent — the same sane range `LibraryArchaeology` reasons
    /// in, so an absurd number is ignored rather than written.
    fileprivate static func saneNumber(_ value: Int?) -> Int? {
        guard let value, value >= 1 && value <= 999 else { return nil }
        return value
    }

    private static func saneYear(_ value: Int?) -> Int? {
        guard let value, value >= 1 && value <= 9999 else { return nil }
        return value
    }

    private static func normalizedCredits(_ credits: [TrackCredit]) -> [TrackCredit] {
        credits.compactMap { credit in
            let person = credit.person.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !person.isEmpty else { return nil }
            let detail = credit.detail?.trimmingCharacters(in: .whitespacesAndNewlines)
            return TrackCredit(person: person, role: credit.role,
                               detail: detail?.isEmpty == false ? detail : nil)
        }
    }

    /// The snapshot after applying `patch`: untouched fields keep the original
    /// value, touched fields take the patch's (normalised) value.
    private static func merging(_ snapshot: TrackTagSnapshot, patch: TrackTagPatch,
                                path: String) throws -> TrackTagSnapshot {
        let coverData: Data?
        let coverMime: String?
        if patch.removeCover {
            coverData = nil
            coverMime = nil
        } else if let imageData = patch.coverImageData {
            guard !imageData.isEmpty else {
                throw TagEditorError.unsupportedFormat(path: path,
                                                       detail: "cover image is empty")
            }
            coverData = imageData
            coverMime = try resolveCoverMime(patch.coverMimeType, data: imageData, path: path)
        } else {
            coverData = snapshot.coverImageData
            coverMime = snapshot.coverMimeType
        }
        return TrackTagSnapshot(
            format: snapshot.format,
            title: patch.title != nil ? normalizedText(patch.title) : snapshot.title,
            artist: patch.artist != nil ? normalizedText(patch.artist) : snapshot.artist,
            album: patch.album != nil ? normalizedText(patch.album) : snapshot.album,
            albumArtist: patch.albumArtist != nil ? normalizedText(patch.albumArtist)
                                                  : snapshot.albumArtist,
            genre: patch.genre != nil ? normalizedText(patch.genre) : snapshot.genre,
            year: patch.year != nil ? saneYear(patch.year) : snapshot.year,
            trackNumber: patch.trackNumber != nil ? saneNumber(patch.trackNumber)
                                                  : snapshot.trackNumber,
            trackTotal: patch.trackTotal != nil ? saneNumber(patch.trackTotal)
                                                : snapshot.trackTotal,
            discNumber: patch.discNumber != nil ? saneNumber(patch.discNumber)
                                                : snapshot.discNumber,
            discTotal: patch.discTotal != nil ? saneNumber(patch.discTotal)
                                              : snapshot.discTotal,
            composer: patch.composer != nil ? normalizedText(patch.composer)
                                            : snapshot.composer,
            comment: patch.comment != nil ? normalizedText(patch.comment) : snapshot.comment,
            coverImageData: coverData,
            coverMimeType: coverMime,
            credits: patch.credits.map(normalizedCredits) ?? snapshot.credits)
    }

    /// The cover's MIME type: the patch's explicit value validated against the
    /// two types this editor writes, else sniffed from the image's magic bytes.
    private static func resolveCoverMime(_ explicit: String?, data: Data,
                                         path: String) throws -> String {
        if let explicit {
            let mime = explicit.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
            guard mime == "image/jpeg" || mime == "image/png" else {
                throw TagEditorError.unsupportedFormat(
                    path: path,
                    detail: "cover MIME type must be image/jpeg or image/png, not \(explicit)")
            }
            return mime
        }
        let bytes = Array(data.prefix(8))
        if bytes.count >= 3 && bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[2] == 0xFF {
            return "image/jpeg"
        }
        if bytes.count >= 8 && bytes[0] == 0x89 && bytes[1] == 0x50 && bytes[2] == 0x4E
            && bytes[3] == 0x47 && bytes[4] == 0x0D && bytes[5] == 0x0A
            && bytes[6] == 0x1A && bytes[7] == 0x0A {
            return "image/png"
        }
        throw TagEditorError.unsupportedFormat(
            path: path,
            detail: "cover image is neither JPEG nor PNG; pass coverMimeType explicitly")
    }

    /// The MIME type a snapshot's cover is re-emitted under, resolved at build
    /// time so a cover read from a foreign tag with an unusual MIME string can
    /// still be written; throws when no type can be determined.
    private static func coverMime(for snapshot: TrackTagSnapshot,
                                  path: String) throws -> String {
        if let mime = snapshot.coverMimeType,
           mime == "image/jpeg" || mime == "image/png" {
            return mime
        }
        guard let data = snapshot.coverImageData else {
            throw TagEditorError.unsupportedFormat(path: path, detail: "no cover image")
        }
        return try resolveCoverMime(nil, data: data, path: path)
    }

    // MARK: - credit label codec

    /// The role label a credit is written under. `CreditRole.parse` must map
    /// the label back to the same role — that is what lets Musical X-Ray read
    /// the credits back — and the label must not collide with a container's
    /// field keys, which is why `.composer` writes as "Songwriter" (FLAC's
    /// composer FIELD lives under `COMPOSER`; `CreditRole.parse("songwriter")`
    /// is `.composer`). A detail rides along as a parenthetical suffix.
    private static func creditLabel(for credit: TrackCredit) -> String {
        let base = credit.role == .composer ? "Songwriter" : credit.role.displayName
        guard let detail = credit.detail?.trimmingCharacters(in: .whitespacesAndNewlines),
              !detail.isEmpty else {
            return base
        }
        return "\(base) (\(detail))"
    }

    /// Split a label into its base and its parenthetical detail, if any.
    private static func splitLabel(_ label: String) -> (base: String, detail: String?) {
        let trimmed = label.trimmingCharacters(in: .whitespacesAndNewlines)
        guard trimmed.hasSuffix(")"), let open = trimmed.firstIndex(of: "(") else {
            return (trimmed, nil)
        }
        let base = trimmed[..<open].trimmingCharacters(in: .whitespacesAndNewlines)
        let inner = trimmed[trimmed.index(after: open)..<trimmed.index(before: trimmed.endIndex)]
        let detail = inner.trimmingCharacters(in: .whitespacesAndNewlines)
        return (base, detail.isEmpty ? nil : detail)
    }

    /// Parse a written (or foreign) role label back into a role and detail.
    /// Returns nil when the label names no credit — an iTunes freeform name
    /// like `iTunNORM` must stay unmanaged rather than become a bogus credit.
    /// Inside ID3 `TIPL` frames every pair is a credit by definition and the
    /// caller uses `parseTIPLRole` instead.
    private static func parseCreditLabel(_ label: String) -> (role: CreditRole, detail: String?)? {
        let (base, detail) = splitLabel(label)
        guard !base.isEmpty else { return nil }
        let role = CreditRole.parse(base)
        if role == .other && base != "Other" && detail == nil { return nil }
        return (role: role, detail: detail)
    }

    /// One `TIPL` pair: always a credit (the frame is the credit list), with a
    /// bare unparseable role word preserved as the detail — the same rule
    /// `MusicalXRayIndex.parseID3InvolvedPeople` applies.
    private static func parseTIPLRole(_ rawRole: String, person: String) -> TrackCredit? {
        let person = person.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !person.isEmpty else { return nil }
        let (base, detail) = splitLabel(rawRole)
        let role = CreditRole.parse(base)
        var resolvedDetail = detail
        if resolvedDetail == nil && role == .other && base != "Other" && !base.isEmpty {
            resolvedDetail = base
        }
        return TrackCredit(person: person, role: role, detail: resolvedDetail)
    }

    // MARK: - shared value parsing

    /// `"3/12"` → (3, 12); `"3"` → (3, nil); `"0/12"` → (nil, 12). Zero and
    /// out-of-range numbers read as absent, per the index's own convention.
    private static func parsePair(_ text: String) -> (number: Int?, total: Int?) {
        let parts = text.split(separator: "/", maxSplits: 1, omittingEmptySubsequences: false)
        let number = saneNumber(leadingDigits(parts.first.map(String.init) ?? text))
        guard parts.count == 2 else { return (number, nil) }
        return (number, saneNumber(leadingDigits(String(parts[1]))))
    }

    /// The leading ASCII digits of a tag string as an Int, or nil.
    private static func leadingDigits(_ text: String) -> Int? {
        var digits = ""
        for character in text.trimmingCharacters(in: .whitespacesAndNewlines) {
            guard character.isASCII, character.isNumber else { break }
            digits.append(character)
        }
        guard !digits.isEmpty else { return nil }
        return Int(digits)
    }

    private static func parseYear(_ text: String) -> Int? {
        saneYear(leadingDigits(text))
    }

    /// `"n"` or `"n/total"` — the text form every container's pair field uses.
    /// A missing number with a present total writes as `"0/total"`, which reads
    /// back as (nil, total) under `parsePair`.
    private static func pairText(number: Int?, total: Int?) -> String? {
        guard number != nil || total != nil else { return nil }
        let head = number.map(String.init) ?? "0"
        guard let total else { return head }
        return "\(head)/\(total)"
    }

    // MARK: - byte helpers

    private static func fourcc(_ data: Data, at offset: Int, length: Int) -> String {
        guard offset >= data.startIndex, length > 0,
              offset + length <= data.endIndex else { return "" }
        var name = ""
        name.reserveCapacity(length)
        for index in 0..<length {
            let byte = data[offset + index]
            if byte == 0 { return "" }
            name.append(Character(UnicodeScalar(byte)))
        }
        return name
    }

    /// The inverse of `fourcc`: each scalar's value truncated to a byte, which
    /// is how `©nam` (0xA9 'n' 'a' 'm') round-trips.
    private static func fourCCBytes(_ text: String) -> [UInt8] {
        text.unicodeScalars.map { UInt8(truncatingIfNeeded: $0.value) }
    }

    private static func be16(_ data: Data, at offset: Int) -> UInt16 {
        guard offset + 2 <= data.endIndex else { return 0 }
        return (UInt16(data[offset]) << 8) | UInt16(data[offset + 1])
    }

    private static func be24(_ data: Data, at offset: Int) -> UInt32 {
        guard offset + 3 <= data.endIndex else { return 0 }
        return (UInt32(data[offset]) << 16) | (UInt32(data[offset + 1]) << 8)
            | UInt32(data[offset + 2])
    }

    private static func be32(_ data: Data, at offset: Int) -> UInt32 {
        guard offset + 4 <= data.endIndex else { return 0 }
        return (UInt32(data[offset]) << 24) | (UInt32(data[offset + 1]) << 16)
            | (UInt32(data[offset + 2]) << 8) | UInt32(data[offset + 3])
    }

    private static func be64(_ data: Data, at offset: Int) -> UInt64 {
        (UInt64(be32(data, at: offset)) << 32) | UInt64(be32(data, at: offset + 4))
    }

    private static func le32(_ data: Data, at offset: Int) -> UInt32 {
        guard offset + 4 <= data.endIndex else { return 0 }
        return UInt32(data[offset]) | (UInt32(data[offset + 1]) << 8)
            | (UInt32(data[offset + 2]) << 16) | (UInt32(data[offset + 3]) << 24)
    }

    /// ID3's syncsafe integer, strict: every high bit must be zero, or the
    /// field is not a size at all (the AE2 rule `DenPodIndexTags` applies to
    /// tag headers; this editor applies it to frame sizes too).
    private static func syncsafeStrict(_ data: Data, at offset: Int) -> Int? {
        guard offset + 4 <= data.endIndex else { return nil }
        var value = 0
        for index in 0..<4 {
            let byte = data[offset + index]
            guard byte & 0x80 == 0 else { return nil }
            value = (value << 7) | Int(byte)
        }
        return value
    }

    private static func syncsafeBytes(_ value: Int) -> [UInt8] {
        [UInt8((value >> 21) & 0x7F), UInt8((value >> 14) & 0x7F),
         UInt8((value >> 7) & 0x7F), UInt8(value & 0x7F)]
    }

    private static func be16Bytes(_ value: UInt16) -> [UInt8] {
        [UInt8((value >> 8) & 0xFF), UInt8(value & 0xFF)]
    }

    private static func be24Bytes(_ value: UInt32) -> [UInt8] {
        [UInt8((value >> 16) & 0xFF), UInt8((value >> 8) & 0xFF), UInt8(value & 0xFF)]
    }

    private static func be32Bytes(_ value: UInt32) -> [UInt8] {
        [UInt8((value >> 24) & 0xFF), UInt8((value >> 16) & 0xFF),
         UInt8((value >> 8) & 0xFF), UInt8(value & 0xFF)]
    }

    private static func be64Bytes(_ value: UInt64) -> [UInt8] {
        be32Bytes(UInt32((value >> 32) & 0xFFFF_FFFF)) + be32Bytes(UInt32(value & 0xFFFF_FFFF))
    }

    private static func le32Bytes(_ value: UInt32) -> [UInt8] {
        [UInt8(value & 0xFF), UInt8((value >> 8) & 0xFF),
         UInt8((value >> 16) & 0xFF), UInt8((value >> 24) & 0xFF)]
    }
}

// MARK: - FLAC

extension TagEditor {

    private struct FLACBlock {
        let type: UInt8
        let payloadRange: Range<Int>
    }

    private struct FLACDocument {
        let blocks: [FLACBlock]
        let audioRange: Range<Int>
    }

    /// The metadata block chain, strictly: `fLaC`, a first `STREAMINFO` block,
    /// every block inside the file, and a last-flagged block after which the
    /// audio frames begin. Anything else is a corrupt container.
    private static func parseFLAC(_ data: Data, path: String) throws -> FLACDocument {
        let base = data.startIndex
        guard data.count >= 4,
              data[base] == 0x66, data[base + 1] == 0x4C,
              data[base + 2] == 0x61, data[base + 3] == 0x43 else {
            throw TagEditorError.corruptContainer(path: path, detail: "missing fLaC magic")
        }
        var blocks: [FLACBlock] = []
        var cursor = base + 4
        while true {
            guard cursor + 4 <= data.endIndex else {
                throw TagEditorError.corruptContainer(
                    path: path, detail: "metadata block chain has no last block")
            }
            let header = data[cursor]
            let isLast = header & 0x80 != 0
            let type = header & 0x7F
            let length = Int(be24(data, at: cursor + 1))
            let start = cursor + 4
            guard start + length <= data.endIndex else {
                throw TagEditorError.corruptContainer(
                    path: path, detail: "metadata block \(type) overruns the file")
            }
            if blocks.isEmpty && type != 0 {
                throw TagEditorError.corruptContainer(
                    path: path, detail: "first metadata block is not STREAMINFO")
            }
            blocks.append(FLACBlock(type: type, payloadRange: start..<(start + length)))
            cursor = start + length
            if isLast { break }
        }
        return FLACDocument(blocks: blocks, audioRange: cursor..<data.endIndex)
    }

    /// One Vorbis comment: key, value, and the raw `KEY=value` byte range so an
    /// untouched comment is re-emitted byte-for-byte.
    private struct VorbisComment {
        let key: String
        let value: String
        let rawRange: Range<Int>
    }

    private static func parseVorbis(_ data: Data, range: Range<Int>,
                                    path: String) throws -> (vendor: String, comments: [VorbisComment]) {
        var cursor = range.lowerBound
        guard cursor + 4 <= range.upperBound else {
            throw TagEditorError.corruptContainer(path: path, detail: "truncated vendor length")
        }
        let vendorLength = Int(le32(data, at: cursor))
        cursor += 4
        guard cursor + vendorLength <= range.upperBound else {
            throw TagEditorError.corruptContainer(path: path, detail: "vendor string overruns block")
        }
        let vendor = String(decoding: data[cursor..<(cursor + vendorLength)], as: UTF8.self)
        cursor += vendorLength
        guard cursor + 4 <= range.upperBound else {
            throw TagEditorError.corruptContainer(path: path, detail: "truncated comment count")
        }
        let count = Int(le32(data, at: cursor))
        cursor += 4
        guard count >= 0 && count <= 65_536 else {
            throw TagEditorError.corruptContainer(path: path, detail: "absurd comment count")
        }
        var comments: [VorbisComment] = []
        for _ in 0..<count {
            guard cursor + 4 <= range.upperBound else {
                throw TagEditorError.corruptContainer(path: path, detail: "truncated comment length")
            }
            let length = Int(le32(data, at: cursor))
            cursor += 4
            guard cursor + length <= range.upperBound else {
                throw TagEditorError.corruptContainer(path: path, detail: "comment overruns block")
            }
            let rawRange = cursor..<(cursor + length)
            let entry = String(decoding: data[rawRange], as: UTF8.self)
            cursor += length
            guard let separator = entry.firstIndex(of: "=") else { continue }
            comments.append(VorbisComment(key: String(entry[..<separator]),
                                          value: String(entry[entry.index(after: separator)...]),
                                          rawRange: rawRange))
        }
        return (vendor, comments)
    }

    /// Managed comments first (canonical field order, then credits), then the
    /// untouched comments verbatim in their original order. Managed-first is
    /// what guarantees a replaced field wins the first-wins read back.
    private static func serializeVorbis(vendor: String,
                                        managed: [(key: String, value: String)],
                                        verbatim: [Data]) -> Data {
        var payload = Data()
        let vendorBytes = Array(vendor.utf8)
        payload.append(contentsOf: le32Bytes(UInt32(vendorBytes.count)))
        payload.append(contentsOf: vendorBytes)
        payload.append(contentsOf: le32Bytes(UInt32(managed.count + verbatim.count)))
        for comment in managed {
            let entry = Array("\(comment.key)=\(comment.value)".utf8)
            payload.append(contentsOf: le32Bytes(UInt32(entry.count)))
            payload.append(contentsOf: entry)
        }
        for raw in verbatim {
            payload.append(contentsOf: le32Bytes(UInt32(raw.count)))
            payload.append(raw)
        }
        return payload
    }

    /// A `METADATA_BLOCK_PICTURE` payload: type, MIME, description, dimensions
    /// (zero — unknown is legal), then the image bytes.
    private static func parsePicture(_ data: Data, range: Range<Int>,
                                     path: String) throws -> (type: UInt32, mime: String, image: Data) {
        var cursor = range.lowerBound
        func readField() throws -> Range<Int> {
            guard cursor + 4 <= range.upperBound else {
                throw TagEditorError.corruptContainer(path: path, detail: "truncated picture field")
            }
            let length = Int(be32(data, at: cursor))
            cursor += 4
            guard cursor + length <= range.upperBound else {
                throw TagEditorError.corruptContainer(path: path, detail: "picture field overruns block")
            }
            let field = cursor..<(cursor + length)
            cursor += length
            return field
        }
        guard cursor + 4 <= range.upperBound else {
            throw TagEditorError.corruptContainer(path: path, detail: "truncated picture type")
        }
        let type = be32(data, at: cursor)
        cursor += 4
        let mimeRange = try readField()
        let mime = String(decoding: data[mimeRange], as: UTF8.self)
        _ = try readField()                                   // description
        guard cursor + 16 <= range.upperBound else {
            throw TagEditorError.corruptContainer(path: path, detail: "truncated picture dimensions")
        }
        cursor += 16                                          // width, height, depth, colours
        let imageRange = try readField()
        return (type, mime, Data(data[imageRange]))
    }

    private static func serializePicture(mime: String, image: Data) -> Data {
        var payload = Data()
        payload.append(contentsOf: be32Bytes(3))                 // front cover
        let mimeBytes = Array(mime.utf8)
        payload.append(contentsOf: be32Bytes(UInt32(mimeBytes.count)))
        payload.append(contentsOf: mimeBytes)
        payload.append(contentsOf: be32Bytes(0))                 // empty description
        payload.append(contentsOf: be32Bytes(0))                 // width
        payload.append(contentsOf: be32Bytes(0))                 // height
        payload.append(contentsOf: be32Bytes(0))                 // depth
        payload.append(contentsOf: be32Bytes(0))                 // colours
        payload.append(contentsOf: be32Bytes(UInt32(image.count)))
        payload.append(image)
        return payload
    }

    /// The FLAC field a Vorbis key belongs to, with the same aliases
    /// `DenPodIndexTags` reads (`TRACK`, `TOTALTRACKS`, `ALBUM ARTIST`, …).
    private static func flacField(forKey key: String) -> TagField? {
        switch key.uppercased() {
        case "TITLE": return .title
        case "ARTIST": return .artist
        case "ALBUM": return .album
        case "ALBUMARTIST", "ALBUM ARTIST", "ALBUM_ARTIST": return .albumArtist
        case "GENRE": return .genre
        case "DATE", "YEAR": return .year
        case "TRACKNUMBER", "TRACK", "TRACKTOTAL", "TOTALTRACKS": return .track
        case "DISCNUMBER", "DISC", "DISCTOTAL", "TOTALDISCS": return .disc
        case "COMPOSER": return .composer
        case "COMMENT", "DESCRIPTION": return .comment
        default: return nil
        }
    }

    /// Whether a non-field Vorbis key names a credit — the label codec's gate,
    /// so `iTunNORM`-style foreign comments stay unmanaged.
    private static func isFlacCreditKey(_ key: String) -> Bool {
        if key.uppercased() == "PERFORMER" { return true }
        guard flacField(forKey: key) == nil else { return false }
        return parseCreditLabel(key) != nil
    }

    /// The canonical comments one field is (re-)emitted as.
    private static func flacComments(for field: TagField,
                                     in snapshot: TrackTagSnapshot) -> [(key: String, value: String)] {
        switch field {
        case .title: return snapshot.title.map { [("TITLE", $0)] } ?? []
        case .artist: return snapshot.artist.map { [("ARTIST", $0)] } ?? []
        case .album: return snapshot.album.map { [("ALBUM", $0)] } ?? []
        case .albumArtist: return snapshot.albumArtist.map { [("ALBUMARTIST", $0)] } ?? []
        case .genre: return snapshot.genre.map { [("GENRE", $0)] } ?? []
        case .year: return snapshot.year.map { [("DATE", String($0))] } ?? []
        case .track:
            return pairText(number: snapshot.trackNumber, total: snapshot.trackTotal)
                .map { [("TRACKNUMBER", $0)] } ?? []
        case .disc:
            return pairText(number: snapshot.discNumber, total: snapshot.discTotal)
                .map { [("DISCNUMBER", $0)] } ?? []
        case .composer: return snapshot.composer.map { [("COMPOSER", $0)] } ?? []
        case .comment: return snapshot.comment.map { [("COMMENT", $0)] } ?? []
        case .credits, .cover: return []
        }
    }

    private static func flacCreditComments(_ credits: [TrackCredit]) -> [(key: String, value: String)] {
        credits.map { (creditLabel(for: $0), $0.person) }
    }

    private static func flacSnapshot(_ doc: FLACDocument, data: Data,
                                     path: String) throws -> TrackTagSnapshot {
        var title: String?
        var artist: String?
        var album: String?
        var albumArtist: String?
        var genre: String?
        var year: Int?
        var trackNumber: Int?
        var trackTotal: Int?
        var discNumber: Int?
        var discTotal: Int?
        var composer: String?
        var comment: String?
        var credits: [TrackCredit] = []
        var firstPicture: (mime: String, image: Data)?
        var frontPicture: (mime: String, image: Data)?

        for block in doc.blocks {
            switch block.type {
            case 4:
                let parsed = try parseVorbis(data, range: block.payloadRange, path: path)
                for entry in parsed.comments {
                    if entry.key.uppercased() == "PERFORMER" {
                        credits.append(contentsOf: parsePerformerValue(entry.value))
                        continue
                    }
                    if let field = flacField(forKey: entry.key) {
                        switch field {
                        case .title: if title == nil { title = normalizedText(entry.value) }
                        case .artist: if artist == nil { artist = normalizedText(entry.value) }
                        case .album: if album == nil { album = normalizedText(entry.value) }
                        case .albumArtist:
                            if albumArtist == nil { albumArtist = normalizedText(entry.value) }
                        case .genre: if genre == nil { genre = normalizedText(entry.value) }
                        case .year: if year == nil { year = parseYear(entry.value) }
                        case .track:
                            let pair = parsePair(entry.value)
                            if trackNumber == nil { trackNumber = pair.number }
                            if trackTotal == nil { trackTotal = pair.total }
                        case .disc:
                            let pair = parsePair(entry.value)
                            if discNumber == nil { discNumber = pair.number }
                            if discTotal == nil { discTotal = pair.total }
                        case .composer:
                            if composer == nil { composer = normalizedText(entry.value) }
                        case .comment:
                            if comment == nil { comment = normalizedText(entry.value) }
                        case .credits, .cover: break
                        }
                        continue
                    }
                    if isFlacCreditKey(entry.key), let label = parseCreditLabel(entry.key) {
                        let person = entry.value.trimmingCharacters(in: .whitespacesAndNewlines)
                        if !person.isEmpty {
                            credits.append(TrackCredit(person: person, role: label.role,
                                                       detail: label.detail))
                        }
                    }
                }
            case 6:
                let picture = try parsePicture(data, range: block.payloadRange, path: path)
                if firstPicture == nil { firstPicture = (picture.mime, picture.image) }
                if picture.type == 3 && frontPicture == nil {
                    frontPicture = (picture.mime, picture.image)
                }
            default:
                break
            }
        }
        // Prefer a front cover (type 3); otherwise the first picture block.
        let cover = frontPicture ?? firstPicture
        return TrackTagSnapshot(format: .flac, title: title, artist: artist, album: album,
                                albumArtist: albumArtist, genre: genre, year: year,
                                trackNumber: trackNumber, trackTotal: trackTotal,
                                discNumber: discNumber, discTotal: discTotal,
                                composer: composer, comment: comment,
                                coverImageData: cover?.image,
                                coverMimeType: cover.flatMap { normalizedText($0.mime) },
                                credits: credits)
    }

    /// `PERFORMER=Name (instrument)` — the Vorbis credit convention Musical
    /// X-Ray documents. Read-only here; this editor writes role keys instead.
    private static func parsePerformerValue(_ raw: String) -> [TrackCredit] {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return [] }
        guard let open = trimmed.lastIndex(of: "("), let close = trimmed.lastIndex(of: ")"),
              open < close else {
            return [TrackCredit(person: trimmed, role: .other, detail: nil)]
        }
        let person = trimmed[..<open].trimmingCharacters(in: .whitespacesAndNewlines)
        guard !person.isEmpty else { return [] }
        let roleText = trimmed[trimmed.index(after: open)..<close]
            .trimmingCharacters(in: .whitespacesAndNewlines)
        let role = CreditRole.parse(roleText)
        let detail = role == .other && !roleText.isEmpty ? roleText : nil
        return [TrackCredit(person: person, role: role, detail: detail)]
    }

    private static func flacBlock(type: UInt8, payload: Data) -> Data {
        var block = Data([type & 0x7F])
        block.append(contentsOf: be24Bytes(UInt32(payload.count)))
        block.append(payload)
        return block
    }

    private static func buildFLACPlan(original: Data, patch: TrackTagPatch,
                                      path: String) throws -> RewritePlan {
        let doc = try parseFLAC(original, path: path)
        let snapshot = try flacSnapshot(doc, data: original, path: path)
        let merged = try merging(snapshot, patch: patch, path: path)
        let touch = PatchTouch(patch)

        // The Vorbis block is rebuilt only when the patch touches a field whose
        // home it is; otherwise the original block bytes are kept verbatim.
        let vorbisTouched = touch.title || touch.artist || touch.album || touch.albumArtist
            || touch.genre || touch.year || touch.track || touch.disc || touch.composer
            || touch.comment || touch.credits

        var newVorbisPayload: Data?
        if vorbisTouched {
            var managed: [(key: String, value: String)] = []
            var verbatim: [Data] = []
            var emitted = Set<TagField>()
            var vendor = "DenPodCompanion"
            var sawVorbis = false
            for block in doc.blocks where block.type == 4 {
                sawVorbis = true
                let parsed = try parseVorbis(original, range: block.payloadRange, path: path)
                vendor = parsed.vendor
                for entry in parsed.comments {
                    let isPerformer = entry.key.uppercased() == "PERFORMER"
                    let field = flacField(forKey: entry.key)
                    let isCredit = field == nil && !isPerformer && isFlacCreditKey(entry.key)
                    if let field, touch.contains(field) {
                        if !emitted.contains(field) {
                            emitted.insert(field)
                            managed.append(contentsOf: flacComments(for: field, in: merged))
                        }
                        continue
                    }
                    if (isCredit || isPerformer) && touch.credits {
                        if !emitted.contains(.credits) {
                            emitted.insert(.credits)
                            managed.append(contentsOf: flacCreditComments(merged.credits))
                        }
                        continue
                    }
                    verbatim.append(Data(original[entry.rawRange]))
                }
                break   // one Vorbis block is managed; any further ones stay verbatim
            }
            for field in TagField.allCases {
                guard touch.contains(field), !emitted.contains(field),
                      merged.hasValue(for: field) else { continue }
                managed.append(contentsOf: flacComments(for: field, in: merged))
            }
            if touch.credits && !emitted.contains(.credits) && !merged.credits.isEmpty {
                managed.append(contentsOf: flacCreditComments(merged.credits))
            }
            if sawVorbis || !managed.isEmpty || !verbatim.isEmpty {
                newVorbisPayload = serializeVorbis(vendor: vendor, managed: managed,
                                                   verbatim: verbatim)
            }
        }

        // The picture blocks are rebuilt only when the patch touches the cover.
        var newPicturePayload: Data?
        if touch.cover, let image = merged.coverImageData {
            newPicturePayload = serializePicture(mime: try coverMime(for: merged, path: path),
                                                 image: image)
        }

        // Re-emit the block chain: managed blocks substituted in place, every
        // other block byte-for-byte, the last-flag on the final block, then the
        // audio frames exactly as they were.
        var blockBytes: [Data] = []
        var emittedVorbis = false
        var emittedPicture = false
        for block in doc.blocks {
            if block.type == 4, let payload = newVorbisPayload {
                if !emittedVorbis {
                    blockBytes.append(flacBlock(type: 4, payload: payload))
                    emittedVorbis = true
                } else {
                    blockBytes.append(flacBlock(type: block.type,
                                                payload: Data(original[block.payloadRange])))
                }
                continue
            }
            if block.type == 6, touch.cover {
                if !emittedPicture, let payload = newPicturePayload {
                    blockBytes.append(flacBlock(type: 6, payload: payload))
                    emittedPicture = true
                }
                continue
            }
            blockBytes.append(flacBlock(type: block.type,
                                        payload: Data(original[block.payloadRange])))
        }
        if let payload = newVorbisPayload, !emittedVorbis {
            blockBytes.append(flacBlock(type: 4, payload: payload))
        }
        if touch.cover, let payload = newPicturePayload, !emittedPicture {
            blockBytes.append(flacBlock(type: 6, payload: payload))
        }

        var newData = Data([0x66, 0x4C, 0x61, 0x43])   // fLaC
        for (index, bytes) in blockBytes.enumerated() {
            var flagged = bytes
            let isLast = index == blockBytes.count - 1
            flagged[flagged.startIndex] = (flagged[flagged.startIndex] & 0x7F)
                | (isLast ? 0x80 : 0x00)
            newData.append(flagged)
        }
        let audioStart = newData.count
        newData.append(original[doc.audioRange])
        return RewritePlan(newData: newData,
                           audioPairs: [(original: doc.audioRange,
                                         new: audioStart..<newData.count)],
                           expectedSnapshot: merged)
    }
}

// MARK: - ID3v2 (shared by MP3, WAV and AIFF)

extension TagEditor {

    private enum ID3Mode {
        case read
        case edit
    }

    private struct ID3Frame {
        let id: String
        let payloadRange: Range<Int>
    }

    private struct ID3Document {
        let major: Int
        let frames: [ID3Frame]
        /// Absolute offset just past the tag (header included).
        let tagEnd: Int
    }

    /// Parse an ID3v2 tag strictly. `range` is the enclosing range — the whole
    /// file for MP3, the chunk payload for WAV/AIFF — and `requiresExactFill`
    /// demands the tag end exactly at the range's end (a chunk must hold
    /// exactly one tag, so no bytes are silently dropped on rewrite).
    private static func parseID3(_ data: Data, range: Range<Int>, path: String,
                                 mode: ID3Mode, requiresExactFill: Bool) throws -> ID3Document {
        let base = range.lowerBound
        guard range.count >= 10, fourcc(data, at: base, length: 3) == "ID3" else {
            throw TagEditorError.corruptContainer(path: path, detail: "missing ID3 header")
        }
        let major = Int(data[base + 3])
        guard major >= 2 && major <= 4 else {
            throw TagEditorError.corruptContainer(path: path,
                                                  detail: "unsupported ID3v2.\(major)")
        }
        let flags = data[base + 5]
        if mode == .edit {
            guard major >= 3 else {
                throw TagEditorError.unsupportedFormat(
                    path: path,
                    detail: "ID3v2.2 tags cannot be rewritten safely; re-tag with a v2.3/v2.4 tool first")
            }
            guard flags & 0x80 == 0 else {
                throw TagEditorError.unsupportedFormat(
                    path: path, detail: "unsynchronised ID3 tags cannot be rewritten safely")
            }
            if major == 4 {
                guard flags & 0x10 == 0 else {
                    throw TagEditorError.unsupportedFormat(
                        path: path, detail: "ID3 tags with a footer cannot be rewritten safely")
                }
            }
        }
        guard let declared = syncsafeStrict(data, at: base + 6) else {
            throw TagEditorError.corruptContainer(path: path, detail: "tag size is not syncsafe")
        }
        let tagEnd = base + 10 + declared
        if requiresExactFill {
            guard tagEnd == range.upperBound else {
                throw TagEditorError.corruptContainer(
                    path: path, detail: "ID3 tag does not fill its chunk")
            }
        } else {
            guard tagEnd <= range.upperBound else {
                throw TagEditorError.corruptContainer(
                    path: path, detail: "ID3 tag overruns its container")
            }
        }
        var walkEnd = tagEnd
        if major == 4 && flags & 0x10 != 0 { walkEnd = tagEnd - 10 }   // read-mode footer
        guard walkEnd >= base + 10 else {
            throw TagEditorError.corruptContainer(path: path, detail: "truncated ID3 tag")
        }
        var cursor = base + 10
        if flags & 0x40 != 0 {
            // An extended header sits before the frames; its size field
            // includes itself in v2.4 and excludes itself before, exactly as
            // `DenPodIndexTags` reads it.
            if major == 4 {
                guard let skip = syncsafeStrict(data, at: cursor), skip >= 4,
                      cursor + skip <= walkEnd else {
                    throw TagEditorError.corruptContainer(path: path,
                                                          detail: "bad extended header")
                }
                cursor += skip
            } else {
                guard cursor + 4 <= walkEnd else {
                    throw TagEditorError.corruptContainer(path: path,
                                                          detail: "bad extended header")
                }
                let size = Int(be32(data, at: cursor)) + 4
                guard size >= 4, cursor + size <= walkEnd else {
                    throw TagEditorError.corruptContainer(path: path,
                                                          detail: "bad extended header")
                }
                cursor += size
            }
        }
        let headerBytes = major == 2 ? 6 : 10
        let idLength = major == 2 ? 3 : 4
        var frames: [ID3Frame] = []
        while cursor + headerBytes <= walkEnd {
            let id = fourcc(data, at: cursor, length: idLength)
            if id.isEmpty { break }                       // padding
            let size: Int
            if major == 2 {
                size = Int(be24(data, at: cursor + 3))
            } else if major == 4 {
                guard let syncsafe = syncsafeStrict(data, at: cursor + 4) else {
                    throw TagEditorError.corruptContainer(
                        path: path, detail: "frame \(id) size is not syncsafe")
                }
                size = syncsafe
            } else {
                size = Int(be32(data, at: cursor + 4))
            }
            let payloadStart = cursor + headerBytes
            guard payloadStart + size <= walkEnd else {
                throw TagEditorError.corruptContainer(
                    path: path, detail: "frame \(id) overruns the tag")
            }
            if mode == .edit && major >= 3 && data[cursor + 9] != 0 {
                throw TagEditorError.unsupportedFormat(
                    path: path,
                    detail: "frame \(id) uses compression/encryption/grouping flags this editor cannot reproduce")
            }
            frames.append(ID3Frame(id: id,
                                   payloadRange: payloadStart..<(payloadStart + size)))
            cursor = payloadStart + size
        }
        return ID3Document(major: major, frames: frames, tagEnd: tagEnd)
    }

    /// The logical field an ID3 frame id belongs to, across v2.2/v2.3/v2.4
    /// spellings (`TYER` is v2.3's year, `TDRC` v2.4's; `IPLS` v2.3's credits).
    private static func id3Field(for id: String) -> TagField? {
        switch id {
        case "TIT2", "TT2": return .title
        case "TPE1", "TP1": return .artist
        case "TALB", "TAL": return .album
        case "TPE2", "TP2": return .albumArtist
        case "TCON", "TCO": return .genre
        case "TDRC", "TYER", "TYE": return .year
        case "TRCK", "TRK": return .track
        case "TPOS", "TPA": return .disc
        case "TCOM", "TCM": return .composer
        case "COMM", "COM": return .comment
        case "TIPL", "TMCL", "IPLS", "IPL": return .credits
        case "APIC", "PIC": return .cover
        default: return nil
        }
    }

    private static func id3Decode(_ body: Data, encoding: UInt8) -> String? {
        switch encoding {
        case 0: return String(data: body, encoding: .isoLatin1)
        case 1: return String(data: body, encoding: .utf16)
        case 2: return String(data: body, encoding: .utf16BigEndian)
        case 3: return String(data: body, encoding: .utf8)
        default: return nil
        }
    }

    /// A text frame body: one encoding byte, then NUL-separated values joined
    /// the way `DenPodIndexTags` joins them (", "), so no NUL survives into a
    /// record field.
    private static func id3Text(_ payload: Data) -> String? {
        guard let encoding = payload.first else { return nil }
        guard let decoded = id3Decode(Data(payload.dropFirst()), encoding: encoding) else {
            return nil
        }
        let joined = decoded.components(separatedBy: "\u{0}")
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
            .joined(separator: ", ")
        return joined.isEmpty ? nil : joined
    }

    /// Find a string terminator in an ID3 payload: one NUL byte for single-byte
    /// encodings, an aligned double NUL for UTF-16.
    private static func id3Terminator(in bytes: Data.SubSequence, encoding: UInt8) -> Int? {
        let wide = encoding == 1 || encoding == 2
        var index = bytes.startIndex
        while index < bytes.endIndex {
            if wide {
                guard index + 1 < bytes.endIndex else { return nil }
                if bytes[index] == 0 && bytes[index + 1] == 0 { return index }
                index += 2
            } else {
                if bytes[index] == 0 { return index }
                index += 1
            }
        }
        return nil
    }

    /// `COMM`: encoding byte, three language bytes, a terminated description,
    /// then the comment text. The description is skipped; the text is the value.
    private static func id3Comment(_ payload: Data) -> String? {
        guard payload.count >= 4, let encoding = payload.first else { return nil }
        let rest = payload.dropFirst(4)
        let textStart = id3Terminator(in: rest, encoding: encoding)
            .map { $0 + (encoding == 1 || encoding == 2 ? 2 : 1) } ?? rest.startIndex
        guard textStart <= rest.endIndex else { return nil }
        var text = Data([encoding])
        text.append(contentsOf: rest[textStart...])
        return id3Text(text)
    }

    /// `TIPL`/`TMCL`/`IPLS`: an encoding byte, then NUL-separated role/person
    /// pairs. An odd trailing role without a person is ignored.
    private static func id3Credits(_ payload: Data) -> [TrackCredit] {
        guard let encoding = payload.first,
              let decoded = id3Decode(Data(payload.dropFirst()), encoding: encoding) else {
            return []
        }
        let values = decoded.components(separatedBy: "\u{0}")
        var credits: [TrackCredit] = []
        var index = 0
        while index + 1 < values.count {
            if let credit = parseTIPLRole(values[index], person: values[index + 1]) {
                credits.append(credit)
            }
            index += 2
        }
        return credits
    }

    /// `APIC`: encoding byte, NUL-terminated MIME, picture type byte, terminated
    /// description, then the image bytes.
    private static func id3Cover(_ payload: Data) -> (mime: String, image: Data)? {
        guard payload.count >= 4, let encoding = payload.first else { return nil }
        let rest = payload.dropFirst()
        guard let mimeEnd = rest.firstIndex(of: 0) else { return nil }
        let mime = String(decoding: rest[..<mimeEnd], as: UTF8.self)
        var cursor = mimeEnd + 1
        guard cursor < rest.endIndex else { return nil }
        cursor += 1                                            // picture type byte
        let imageStart = id3Terminator(in: rest[cursor...], encoding: encoding)
            .map { $0 + (encoding == 1 || encoding == 2 ? 2 : 1) } ?? cursor
        guard imageStart <= rest.endIndex else { return nil }
        let image = Data(rest[imageStart...])
        guard !image.isEmpty else { return nil }
        return (mime, image)
    }

    private static func id3Snapshot(_ doc: ID3Document?, data: Data,
                                    format: TagFormat) -> TrackTagSnapshot {
        guard let doc else { return TrackTagSnapshot(format: format) }
        var title: String?
        var artist: String?
        var album: String?
        var albumArtist: String?
        var genre: String?
        var year: Int?
        var trackNumber: Int?
        var trackTotal: Int?
        var discNumber: Int?
        var discTotal: Int?
        var composer: String?
        var comment: String?
        var credits: [TrackCredit] = []
        var cover: (mime: String, image: Data)?

        for frame in doc.frames {
            guard let field = id3Field(for: frame.id) else { continue }
            let payload = Data(data[frame.payloadRange])
            switch field {
            case .title: if title == nil { title = id3Text(payload) }
            case .artist: if artist == nil { artist = id3Text(payload) }
            case .album: if album == nil { album = id3Text(payload) }
            case .albumArtist: if albumArtist == nil { albumArtist = id3Text(payload) }
            case .genre: if genre == nil { genre = id3Text(payload) }
            case .year:
                if year == nil, let text = id3Text(payload) { year = parseYear(text) }
            case .track:
                if trackNumber == nil || trackTotal == nil, let text = id3Text(payload) {
                    let pair = parsePair(text)
                    if trackNumber == nil { trackNumber = pair.number }
                    if trackTotal == nil { trackTotal = pair.total }
                }
            case .disc:
                if discNumber == nil || discTotal == nil, let text = id3Text(payload) {
                    let pair = parsePair(text)
                    if discNumber == nil { discNumber = pair.number }
                    if discTotal == nil { discTotal = pair.total }
                }
            case .composer: if composer == nil { composer = id3Text(payload) }
            case .comment: if comment == nil { comment = id3Comment(payload) }
            case .credits: credits.append(contentsOf: id3Credits(payload))
            case .cover: if cover == nil { cover = id3Cover(payload) }
            }
        }
        return TrackTagSnapshot(format: format, title: title, artist: artist, album: album,
                                albumArtist: albumArtist, genre: genre, year: year,
                                trackNumber: trackNumber, trackTotal: trackTotal,
                                discNumber: discNumber, discTotal: discTotal,
                                composer: composer, comment: comment,
                                coverImageData: cover?.image,
                                coverMimeType: cover.flatMap { normalizedText($0.mime) },
                                credits: credits)
    }

    // MARK: writing

    private static func id3TextPayload(_ text: String) -> Data {
        var payload = Data([0x03])                           // UTF-8
        payload.append(contentsOf: text.utf8)
        return payload
    }

    private static func id3CommentPayload(_ text: String) -> Data {
        var payload = Data([0x03])
        payload.append(contentsOf: "eng".utf8)
        payload.append(0x00)                                  // empty description
        payload.append(contentsOf: text.utf8)
        return payload
    }

    private static func id3CreditsPayload(_ credits: [TrackCredit]) -> Data {
        var values: [String] = []
        for credit in credits {
            values.append(creditLabel(for: credit))
            values.append(credit.person)
        }
        var payload = Data([0x03])
        payload.append(contentsOf: values.joined(separator: "\u{0}").utf8)
        payload.append(0x00)
        return payload
    }

    private static func id3CoverPayload(mime: String, image: Data) -> Data {
        var payload = Data([0x03])
        payload.append(contentsOf: mime.utf8)
        payload.append(0x00)                                  // MIME terminator
        payload.append(0x03)                                  // picture type: front cover
        payload.append(0x00)                                  // empty description
        payload.append(image)
        return payload
    }

    /// The frames one field is (re-)emitted as.
    private static func id3Frames(for field: TagField, in snapshot: TrackTagSnapshot,
                                  path: String) throws -> [(id: String, payload: Data)] {
        switch field {
        case .title: return snapshot.title.map { [("TIT2", id3TextPayload($0))] } ?? []
        case .artist: return snapshot.artist.map { [("TPE1", id3TextPayload($0))] } ?? []
        case .album: return snapshot.album.map { [("TALB", id3TextPayload($0))] } ?? []
        case .albumArtist:
            return snapshot.albumArtist.map { [("TPE2", id3TextPayload($0))] } ?? []
        case .genre: return snapshot.genre.map { [("TCON", id3TextPayload($0))] } ?? []
        case .year: return snapshot.year.map { [("TDRC", id3TextPayload(String($0)))] } ?? []
        case .track:
            return pairText(number: snapshot.trackNumber, total: snapshot.trackTotal)
                .map { [("TRCK", id3TextPayload($0))] } ?? []
        case .disc:
            return pairText(number: snapshot.discNumber, total: snapshot.discTotal)
                .map { [("TPOS", id3TextPayload($0))] } ?? []
        case .composer:
            return snapshot.composer.map { [("TCOM", id3TextPayload($0))] } ?? []
        case .comment:
            return snapshot.comment.map { [("COMM", id3CommentPayload($0))] } ?? []
        case .credits:
            return snapshot.credits.isEmpty ? [] : [("TIPL", id3CreditsPayload(snapshot.credits))]
        case .cover:
            guard let image = snapshot.coverImageData else { return [] }
            return [("APIC", id3CoverPayload(mime: try coverMime(for: snapshot, path: path),
                                             image: image))]
        }
    }

    /// A v2.4 frame: id, syncsafe size, zero flags, payload.
    private static func id3Frame(id: String, payload: Data) -> Data {
        var frame = Data(fourCCBytes(id))
        frame.append(contentsOf: syncsafeBytes(payload.count))
        frame.append(contentsOf: [0x00, 0x00])
        frame.append(payload)
        return frame
    }

    private static func id3Tag(frames: [Data]) -> Data {
        var body = Data()
        for frame in frames { body.append(frame) }
        var tag = Data([0x49, 0x44, 0x33, 0x04, 0x00, 0x00])   // "ID3" v2.4.0, flags 0
        tag.append(contentsOf: syncsafeBytes(body.count))
        tag.append(body)
        return tag
    }

    /// A complete tag built from a snapshot — used when a container gains its
    /// first tag (no original frames to preserve).
    private static func id3TagFromSnapshot(_ snapshot: TrackTagSnapshot,
                                           path: String) throws -> Data? {
        var frames: [Data] = []
        for field in TagField.allCases {
            for built in try id3Frames(for: field, in: snapshot, path: path) {
                frames.append(id3Frame(id: built.id, payload: built.payload))
            }
        }
        guard !frames.isEmpty else { return nil }
        return id3Tag(frames: frames)
    }

    /// Hybrid rewrite: touched fields are replaced at their first original
    /// frame's position (or appended when the field had no frame); untouched
    /// and unmanaged frames keep their payload verbatim under a normalised
    /// v2.4 header. Returns nil when no frames remain — the caller then drops
    /// the tag or chunk entirely.
    private static func rewriteID3(_ doc: ID3Document?, data: Data,
                                   merged: TrackTagSnapshot, touch: PatchTouch,
                                   path: String) throws -> Data? {
        var frames: [Data] = []
        var emitted = Set<TagField>()
        if let doc {
            for frame in doc.frames {
                if let field = id3Field(for: frame.id), touch.contains(field) {
                    if !emitted.contains(field) {
                        emitted.insert(field)
                        for built in try id3Frames(for: field, in: merged, path: path) {
                            frames.append(id3Frame(id: built.id, payload: built.payload))
                        }
                    }
                    continue
                }
                frames.append(id3Frame(id: frame.id,
                                       payload: Data(data[frame.payloadRange])))
            }
        }
        for field in TagField.allCases {
            guard touch.contains(field), !emitted.contains(field) else { continue }
            for built in try id3Frames(for: field, in: merged, path: path) {
                frames.append(id3Frame(id: built.id, payload: built.payload))
            }
        }
        guard !frames.isEmpty else { return nil }
        return id3Tag(frames: frames)
    }
}

// MARK: - MP3

extension TagEditor {

    /// The ID3 document at the file's start, or nil when the file carries no
    /// tag (the caller has already established MPEG frame sync).
    private static func mp3ID3Document(_ data: Data, path: String,
                                       mode: ID3Mode) throws -> ID3Document? {
        let base = data.startIndex
        guard data.count >= 3,
              data[base] == 0x49, data[base + 1] == 0x44, data[base + 2] == 0x33 else {
            return nil
        }
        return try parseID3(data, range: data.startIndex..<data.endIndex, path: path,
                            mode: mode, requiresExactFill: false)
    }

    private static func buildMP3Plan(original: Data, patch: TrackTagPatch,
                                     path: String) throws -> RewritePlan {
        let doc = try mp3ID3Document(original, path: path, mode: .edit)
        let snapshot = id3Snapshot(doc, data: original, format: .mp3)
        let merged = try merging(snapshot, patch: patch, path: path)
        let touch = PatchTouch(patch)
        // Everything after the ID3v2 tag — the MPEG frames and any trailing
        // tags (ID3v1, APE) — is the payload that must survive byte-for-byte.
        let audioRange = doc.map { $0.tagEnd..<original.endIndex }
            ?? original.startIndex..<original.endIndex

        let newTag: Data?
        if touch.isEmpty {
            // An empty patch is a no-op: keep the original tag bytes verbatim.
            newTag = doc.map { Data(original[original.startIndex..<$0.tagEnd]) }
        } else {
            newTag = try rewriteID3(doc, data: original, merged: merged,
                                    touch: touch, path: path)
        }
        var newData = Data()
        if let newTag { newData.append(newTag) }
        let audioStart = newData.count
        newData.append(original[audioRange])
        return RewritePlan(newData: newData,
                           audioPairs: [(original: audioRange,
                                         new: audioStart..<newData.count)],
                           expectedSnapshot: merged)
    }
}

// MARK: - MP4 (M4A / ALAC / AAC)

extension TagEditor {

    /// A node of the MP4 atom tree. Parsed nodes carry their source ranges;
    /// created nodes carry an `overridePayload`. Containers hold children;
    /// `meta` additionally carries its four version/flag bytes.
    private final class MP4Node {
        let type: String
        let headerSize: Int
        let rawRange: Range<Int>
        var versionFlags: Data?
        var children: [MP4Node]?
        var payloadRange: Range<Int>?
        var overridePayload: Data?

        init(type: String, headerSize: Int = 8, rawRange: Range<Int> = 0..<0) {
            self.type = type
            self.headerSize = headerSize
            self.rawRange = rawRange
        }
    }

    private static let mp4ContainerTypes: Set<String> = [
        "moov", "udta", "trak", "mdia", "minf", "stbl", "edts", "dinf", "meta"
    ]

    private static func parseMP4Nodes(_ data: Data, range: Range<Int>, depth: Int,
                                      path: String) throws -> [MP4Node] {
        guard depth <= 16 else {
            throw TagEditorError.corruptContainer(path: path, detail: "atom nesting too deep")
        }
        var nodes: [MP4Node] = []
        var cursor = range.lowerBound
        while cursor + 8 <= range.upperBound {
            let size32 = be32(data, at: cursor)
            let type = fourcc(data, at: cursor + 4, length: 4)
            guard !type.isEmpty else {
                throw TagEditorError.corruptContainer(path: path, detail: "atom with empty type")
            }
            var headerSize = 8
            var size = Int(size32)
            if size32 == 1 {
                guard cursor + 16 <= range.upperBound else {
                    throw TagEditorError.corruptContainer(path: path,
                                                          detail: "truncated large atom")
                }
                let large = be64(data, at: cursor + 8)
                guard large <= UInt64(Int.max) else {
                    throw TagEditorError.corruptContainer(path: path, detail: "atom too large")
                }
                size = Int(large)
                headerSize = 16
            } else if size32 == 0 {
                size = range.upperBound - cursor                  // "to end of parent"
            }
            guard size >= headerSize, cursor + size <= range.upperBound else {
                throw TagEditorError.corruptContainer(
                    path: path, detail: "atom \(type) overruns its parent")
            }
            let node = MP4Node(type: type, headerSize: headerSize,
                               rawRange: cursor..<(cursor + size))
            if mp4ContainerTypes.contains(type) {
                var childStart = cursor + headerSize
                if type == "meta" {
                    guard childStart + 4 <= cursor + size else {
                        throw TagEditorError.corruptContainer(path: path,
                                                              detail: "truncated meta atom")
                    }
                    node.versionFlags = Data(data[childStart..<(childStart + 4)])
                    childStart += 4
                }
                node.children = try parseMP4Nodes(data, range: childStart..<(cursor + size),
                                                  depth: depth + 1, path: path)
            } else {
                node.payloadRange = (cursor + headerSize)..<(cursor + size)
            }
            nodes.append(node)
            cursor += size
        }
        guard cursor == range.upperBound else {
            throw TagEditorError.corruptContainer(path: path,
                                                  detail: "trailing bytes inside atom")
        }
        return nodes
    }

    /// Shift `stco`/`co64` entries that point at or past `threshold` by
    /// `delta` — the fix-up a growing `moov` owes every absolute chunk offset
    /// when `moov` precedes `mdat`.
    private static func adjustChunkOffsets(_ payload: Data, type: String, delta: Int,
                                           threshold: Int, path: String) throws -> Data {
        let entryBytes = type == "co64" ? 8 : 4
        guard payload.count >= 8 else {
            throw TagEditorError.corruptContainer(path: path, detail: "truncated \(type)")
        }
        let count = Int(be32(payload, at: 4))
        guard count >= 0, 8 + count * entryBytes == payload.count else {
            throw TagEditorError.corruptContainer(path: path,
                                                  detail: "\(type) entry count mismatch")
        }
        var adjusted = payload
        for index in 0..<count {
            let offset = 8 + index * entryBytes
            if entryBytes == 4 {
                let value = Int(be32(adjusted, at: offset))
                if value >= threshold {
                    let shifted = value + delta
                    guard shifted >= 0, shifted <= Int(UInt32.max) else {
                        throw TagEditorError.corruptContainer(path: path,
                                                              detail: "chunk offset out of range")
                    }
                    let bytes = be32Bytes(UInt32(shifted))
                    for byte in 0..<4 { adjusted[offset + byte] = bytes[byte] }
                }
            } else {
                let value = be64(adjusted, at: offset)
                guard value <= UInt64(Int.max), Int(value) >= threshold else { continue }
                let shifted = Int(value) + delta
                guard shifted >= 0 else {
                    throw TagEditorError.corruptContainer(path: path,
                                                          detail: "chunk offset out of range")
                }
                let bytes = be64Bytes(UInt64(shifted))
                for byte in 0..<8 { adjusted[offset + byte] = bytes[byte] }
            }
        }
        return adjusted
    }

    private static func serializeMP4(_ node: MP4Node, data: Data, delta: Int?,
                                     threshold: Int, path: String) throws -> Data {
        let body: Data
        if let children = node.children {
            var accumulated = Data()
            if let versionFlags = node.versionFlags { accumulated.append(versionFlags) }
            for child in children {
                accumulated.append(try serializeMP4(child, data: data, delta: delta,
                                                    threshold: threshold, path: path))
            }
            body = accumulated
        } else if let override = node.overridePayload {
            body = override
        } else if let payloadRange = node.payloadRange {
            let raw = Data(data[payloadRange])
            if let delta, node.type == "stco" || node.type == "co64" {
                body = try adjustChunkOffsets(raw, type: node.type, delta: delta,
                                              threshold: threshold, path: path)
            } else {
                body = raw
            }
        } else {
            body = Data()
        }
        let size = node.headerSize + body.count
        var out = Data()
        if node.headerSize == 16 {
            out.append(contentsOf: be32Bytes(1))
            out.append(contentsOf: fourCCBytes(node.type))
            out.append(contentsOf: be64Bytes(UInt64(size)))
        } else {
            guard size <= Int(UInt32.max) else {
                throw TagEditorError.corruptContainer(path: path,
                                                      detail: "atom exceeds 32-bit size")
            }
            out.append(contentsOf: be32Bytes(UInt32(size)))
            out.append(contentsOf: fourCCBytes(node.type))
        }
        out.append(body)
        return out
    }

    private struct MP4Document {
        let topLevel: [MP4Node]
        let moovIndex: Int
        let mdatIndexes: [Int]
        let ilst: MP4Node?
    }

    private static func findMP4Node(type: String, in node: MP4Node) -> MP4Node? {
        if node.type == type { return node }
        for child in node.children ?? [] {
            if let found = findMP4Node(type: type, in: child) { return found }
        }
        return nil
    }

    private static func parseMP4(_ data: Data, path: String) throws -> MP4Document {
        let topLevel = try parseMP4Nodes(data, range: data.startIndex..<data.endIndex,
                                         depth: 0, path: path)
        guard let moovIndex = topLevel.firstIndex(where: { $0.type == "moov" }) else {
            throw TagEditorError.corruptContainer(path: path, detail: "no moov atom")
        }
        let mdatIndexes = topLevel.indices.filter { topLevel[$0].type == "mdat" }
        guard !mdatIndexes.isEmpty else {
            throw TagEditorError.corruptContainer(path: path, detail: "no mdat atom")
        }
        return MP4Document(topLevel: topLevel, moovIndex: moovIndex,
                           mdatIndexes: mdatIndexes,
                           ilst: findMP4Node(type: "ilst", in: topLevel[moovIndex]))
    }

    // MARK: ilst items

    private struct MP4Item {
        let type: String
        let rawRange: Range<Int>
        let payloadRange: Range<Int>
        let dataKind: UInt32?
        let valueRange: Range<Int>?
        let name: String?
    }

    private static func parseIlstItems(_ data: Data, range: Range<Int>,
                                       path: String) throws -> [MP4Item] {
        var items: [MP4Item] = []
        var cursor = range.lowerBound
        while cursor + 8 <= range.upperBound {
            let size32 = be32(data, at: cursor)
            let type = fourcc(data, at: cursor + 4, length: 4)
            guard !type.isEmpty else {
                throw TagEditorError.corruptContainer(path: path, detail: "item with empty type")
            }
            var headerSize = 8
            var size = Int(size32)
            if size32 == 1 {
                guard cursor + 16 <= range.upperBound else {
                    throw TagEditorError.corruptContainer(path: path,
                                                          detail: "truncated large item")
                }
                let large = be64(data, at: cursor + 8)
                guard large <= UInt64(Int.max) else {
                    throw TagEditorError.corruptContainer(path: path, detail: "item too large")
                }
                size = Int(large)
                headerSize = 16
            } else if size32 == 0 {
                size = range.upperBound - cursor
            }
            guard size >= headerSize, cursor + size <= range.upperBound else {
                throw TagEditorError.corruptContainer(
                    path: path, detail: "ilst item \(type) overruns")
            }
            let payloadStart = cursor + headerSize
            let payloadEnd = cursor + size
            var dataKind: UInt32?
            var valueRange: Range<Int>?
            var name: String?
            var child = payloadStart
            while child + 8 <= payloadEnd {
                let childSize = Int(be32(data, at: child))
                let childType = fourcc(data, at: child + 4, length: 4)
                guard childSize >= 8, child + childSize <= payloadEnd else {
                    throw TagEditorError.corruptContainer(path: path,
                                                          detail: "item child overruns")
                }
                if childType == "data" {
                    guard childSize >= 16 else {
                        throw TagEditorError.corruptContainer(path: path,
                                                              detail: "truncated data atom")
                    }
                    dataKind = be32(data, at: child + 8) & 0x00FF_FFFF
                    valueRange = (child + 16)..<(child + childSize)
                } else if childType == "name" {
                    guard childSize >= 12 else {
                        throw TagEditorError.corruptContainer(path: path,
                                                              detail: "truncated name atom")
                    }
                    name = String(decoding: data[(child + 12)..<(child + childSize)],
                                  as: UTF8.self)
                }
                child += childSize
            }
            items.append(MP4Item(type: type, rawRange: cursor..<(cursor + size),
                                 payloadRange: payloadStart..<payloadEnd,
                                 dataKind: dataKind, valueRange: valueRange, name: name))
            cursor += size
        }
        guard cursor == range.upperBound else {
            throw TagEditorError.corruptContainer(path: path,
                                                  detail: "trailing bytes inside ilst")
        }
        return items
    }

    private static func mp4Field(forItemType type: String) -> TagField? {
        switch type {
        case "©nam": return .title
        case "©ART": return .artist
        case "aART": return .albumArtist
        case "©alb": return .album
        case "©gen": return .genre
        case "©day": return .year
        case "trkn": return .track
        case "disk": return .disc
        case "©wrt": return .composer
        case "©cmt": return .comment
        case "covr": return .cover
        default: return nil
        }
    }

    private static func mp4ItemText(_ item: MP4Item, data: Data) -> String? {
        guard item.dataKind == 1, let valueRange = item.valueRange else { return nil }
        return normalizedText(String(decoding: data[valueRange], as: UTF8.self))
    }

    /// The number/total pair inside a `trkn`/`disk` item: UTF-8 text when the
    /// data kind says so, else the binary tuple — two reserved bytes, the
    /// number, the total, two more — that `DenPodIndexTags.mp4DataPair` reads.
    private static func mp4ItemPair(_ item: MP4Item, data: Data) -> (number: Int?, total: Int?)? {
        if let text = mp4ItemText(item, data: data) {
            return parsePair(text)
        }
        let range = item.valueRange ?? item.payloadRange
        guard !range.isEmpty, range.upperBound <= data.endIndex else { return nil }
        let base = range.lowerBound
        if range.count >= 6 {
            return (saneNumber(Int(be16(data, at: base + 2))),
                    saneNumber(Int(be16(data, at: base + 4))))
        }
        if range.count >= 4 {
            return (saneNumber(Int(be16(data, at: base + 2))), nil)
        }
        if range.count >= 2 {
            return (saneNumber(Int(be16(data, at: base))), nil)
        }
        return nil
    }

    private static func mp4Snapshot(_ doc: MP4Document, data: Data,
                                    path: String) throws -> TrackTagSnapshot {
        guard let ilst = doc.ilst, let payloadRange = ilst.payloadRange else {
            return TrackTagSnapshot(format: .mp4)
        }
        let items = try parseIlstItems(data, range: payloadRange, path: path)
        var title: String?
        var artist: String?
        var album: String?
        var albumArtist: String?
        var genre: String?
        var year: Int?
        var trackNumber: Int?
        var trackTotal: Int?
        var discNumber: Int?
        var discTotal: Int?
        var composer: String?
        var comment: String?
        var credits: [TrackCredit] = []
        var cover: (mime: String?, image: Data)?

        for item in items {
            if item.type == "----" {
                // An iTunes freeform atom is a credit only when its name is a
                // role label; `iTunNORM` and friends stay unmanaged.
                if let name = item.name, let label = parseCreditLabel(name),
                   let person = mp4ItemText(item, data: data) {
                    credits.append(TrackCredit(person: person, role: label.role,
                                               detail: label.detail))
                }
                continue
            }
            guard let field = mp4Field(forItemType: item.type) else { continue }
            switch field {
            case .title: if title == nil { title = mp4ItemText(item, data: data) }
            case .artist: if artist == nil { artist = mp4ItemText(item, data: data) }
            case .album: if album == nil { album = mp4ItemText(item, data: data) }
            case .albumArtist:
                if albumArtist == nil { albumArtist = mp4ItemText(item, data: data) }
            case .genre: if genre == nil { genre = mp4ItemText(item, data: data) }
            case .year:
                if year == nil, let text = mp4ItemText(item, data: data) {
                    year = parseYear(text)
                }
            case .track:
                if trackNumber == nil || trackTotal == nil,
                   let pair = mp4ItemPair(item, data: data) {
                    if trackNumber == nil { trackNumber = pair.number }
                    if trackTotal == nil { trackTotal = pair.total }
                }
            case .disc:
                if discNumber == nil || discTotal == nil,
                   let pair = mp4ItemPair(item, data: data) {
                    if discNumber == nil { discNumber = pair.number }
                    if discTotal == nil { discTotal = pair.total }
                }
            case .composer:
                if composer == nil { composer = mp4ItemText(item, data: data) }
            case .comment:
                if comment == nil { comment = mp4ItemText(item, data: data) }
            case .credits: break
            case .cover:
                if cover == nil, let valueRange = item.valueRange {
                    // Mutagen's MP4Cover: FORMAT_JPEG = 0x0D, FORMAT_PNG = 0x0E.
                    let kind = item.dataKind ?? 0
                    let mime = kind == 14 ? "image/png" : (kind == 13 ? "image/jpeg" : nil)
                    cover = (mime, Data(data[valueRange]))
                }
            }
        }
        return TrackTagSnapshot(format: .mp4, title: title, artist: artist, album: album,
                                albumArtist: albumArtist, genre: genre, year: year,
                                trackNumber: trackNumber, trackTotal: trackTotal,
                                discNumber: discNumber, discTotal: discTotal,
                                composer: composer, comment: comment,
                                coverImageData: cover?.image,
                                coverMimeType: cover?.mime,
                                credits: credits)
    }

    // MARK: writing

    private static func mp4DataAtom(kind: UInt32, value: Data) -> Data {
        var atom = Data()
        atom.append(contentsOf: be32Bytes(UInt32(16 + value.count)))
        atom.append(contentsOf: fourCCBytes("data"))
        atom.append(contentsOf: be32Bytes(kind))
        atom.append(contentsOf: be32Bytes(0))                   // locale
        atom.append(value)
        return atom
    }

    private static func mp4FullAtom(type: String, payload: Data) -> Data {
        var atom = Data()
        atom.append(contentsOf: be32Bytes(UInt32(8 + payload.count)))
        atom.append(contentsOf: fourCCBytes(type))
        atom.append(payload)
        return atom
    }

    private static func mp4Item(type: String, children: [Data]) -> Data {
        var payload = Data()
        for child in children { payload.append(child) }
        return mp4FullAtom(type: type, payload: payload)
    }

    private static func mp4TextItem(type: String, text: String) -> Data {
        mp4Item(type: type, children: [mp4DataAtom(kind: 1, value: Data(text.utf8))])
    }

    private static func mp4PairItem(type: String, number: Int?,
                                    total: Int?) -> Data? {
        guard number != nil || total != nil else { return nil }
        var tuple = Data([0x00, 0x00])
        tuple.append(contentsOf: be16Bytes(UInt16(number ?? 0)))
        tuple.append(contentsOf: be16Bytes(UInt16(total ?? 0)))
        tuple.append(contentsOf: [0x00, 0x00])
        return mp4Item(type: type, children: [mp4DataAtom(kind: 0, value: tuple)])
    }

    private static func mp4CoverItem(mime: String, image: Data) -> Data {
        let kind: UInt32 = mime == "image/png" ? 14 : 13
        return mp4Item(type: "covr", children: [mp4DataAtom(kind: kind, value: image)])
    }

    /// One credit as an iTunes freeform atom: `----` with mean `com.apple.iTunes`,
    /// the role label as name, and the person as UTF-8 data — the shape
    /// `MusicalXRayIndex.parseVorbisPerformerTags` reads as (key, value).
    private static func mp4CreditItem(label: String, person: String) -> Data {
        var mean = Data()
        mean.append(contentsOf: be32Bytes(0))
        mean.append(contentsOf: "com.apple.iTunes".utf8)
        var name = Data()
        name.append(contentsOf: be32Bytes(0))
        name.append(contentsOf: label.utf8)
        return mp4Item(type: "----", children: [
            mp4FullAtom(type: "mean", payload: mean),
            mp4FullAtom(type: "name", payload: name),
            mp4DataAtom(kind: 1, value: Data(person.utf8)),
        ])
    }

    private static func mp4Items(for field: TagField, in snapshot: TrackTagSnapshot,
                                 path: String) throws -> [Data] {
        switch field {
        case .title: return snapshot.title.map { [mp4TextItem(type: "©nam", text: $0)] } ?? []
        case .artist: return snapshot.artist.map { [mp4TextItem(type: "©ART", text: $0)] } ?? []
        case .albumArtist:
            return snapshot.albumArtist.map { [mp4TextItem(type: "aART", text: $0)] } ?? []
        case .album: return snapshot.album.map { [mp4TextItem(type: "©alb", text: $0)] } ?? []
        case .genre: return snapshot.genre.map { [mp4TextItem(type: "©gen", text: $0)] } ?? []
        case .year:
            return snapshot.year.map { [mp4TextItem(type: "©day", text: String($0))] } ?? []
        case .track:
            return mp4PairItem(type: "trkn", number: snapshot.trackNumber,
                               total: snapshot.trackTotal).map { [$0] } ?? []
        case .disc:
            return mp4PairItem(type: "disk", number: snapshot.discNumber,
                               total: snapshot.discTotal).map { [$0] } ?? []
        case .composer:
            return snapshot.composer.map { [mp4TextItem(type: "©wrt", text: $0)] } ?? []
        case .comment:
            return snapshot.comment.map { [mp4TextItem(type: "©cmt", text: $0)] } ?? []
        case .credits:
            return snapshot.credits.map {
                mp4CreditItem(label: creditLabel(for: $0), person: $0.person)
            }
        case .cover:
            guard let image = snapshot.coverImageData else { return [] }
            return [mp4CoverItem(mime: try coverMime(for: snapshot, path: path), image: image)]
        }
    }

    /// A minimal `hdlr` for a freshly created `meta` atom (handler `mdir`).
    private static func mp4HdlrNode() -> MP4Node {
        let node = MP4Node(type: "hdlr")
        var payload = Data()
        payload.append(contentsOf: be32Bytes(0))             // version/flags
        payload.append(contentsOf: be32Bytes(0))             // pre_defined
        payload.append(contentsOf: fourCCBytes("mdir"))      // handler type
        payload.append(contentsOf: Data(repeating: 0, count: 12))
        payload.append(0x00)                                 // empty name
        node.overridePayload = payload
        return node
    }

    /// The tag `meta` atom under `moov` — directly or inside `udta`.
    private static func findTagMeta(in moov: MP4Node) -> MP4Node? {
        guard let children = moov.children else { return nil }
        for child in children where child.type == "meta" { return child }
        for child in children where child.type == "udta" {
            for grand in child.children ?? [] where grand.type == "meta" { return grand }
        }
        return nil
    }

    private static func buildMP4Plan(original: Data, patch: TrackTagPatch,
                                     path: String) throws -> RewritePlan {
        let doc = try parseMP4(original, path: path)
        let snapshot = try mp4Snapshot(doc, data: original, path: path)
        let merged = try merging(snapshot, patch: patch, path: path)
        let touch = PatchTouch(patch)
        let moov = doc.topLevel[doc.moovIndex]

        var newMoov: Data
        if touch.isEmpty {
            // An empty patch is a no-op: keep the original moov bytes verbatim.
            newMoov = Data(original[moov.rawRange])
        } else {
            // Rebuild the ilst payload hybrid-fashion.
            var newIlstPayload = Data()
            if let ilst = doc.ilst, let payloadRange = ilst.payloadRange {
                let items = try parseIlstItems(original, range: payloadRange, path: path)
                var output: [Data] = []
                var emitted = Set<TagField>()
                for item in items {
                    let isCredit = item.type == "----"
                        && item.name.map { parseCreditLabel($0) != nil } == true
                    if let field = mp4Field(forItemType: item.type), touch.contains(field) {
                        if !emitted.contains(field) {
                            emitted.insert(field)
                            output.append(contentsOf: try mp4Items(for: field, in: merged,
                                                                   path: path))
                        }
                        continue
                    }
                    if isCredit && touch.credits {
                        if !emitted.contains(.credits) {
                            emitted.insert(.credits)
                            output.append(contentsOf: try mp4Items(for: .credits, in: merged,
                                                                   path: path))
                        }
                        continue
                    }
                    output.append(Data(original[item.rawRange]))
                }
                for field in TagField.allCases {
                    guard touch.contains(field), !emitted.contains(field) else { continue }
                    output.append(contentsOf: try mp4Items(for: field, in: merged, path: path))
                }
                for bytes in output { newIlstPayload.append(bytes) }
                ilst.overridePayload = newIlstPayload
            } else {
                // No ilst yet: build one from the merged snapshot, and create
                // the moov/udta/meta chain that carries it when there is
                // anything to say.
                var output: [Data] = []
                for field in TagField.allCases {
                    output.append(contentsOf: try mp4Items(for: field, in: merged, path: path))
                }
                for bytes in output { newIlstPayload.append(bytes) }
                if !newIlstPayload.isEmpty {
                    let ilstNode = MP4Node(type: "ilst")
                    ilstNode.overridePayload = newIlstPayload
                    if let meta = findTagMeta(in: moov) {
                        meta.children?.append(ilstNode)
                    } else {
                        let meta = MP4Node(type: "meta")
                        meta.versionFlags = Data([0, 0, 0, 0])
                        meta.children = [mp4HdlrNode(), ilstNode]
                        if let udta = moov.children?.first(where: { $0.type == "udta" }) {
                            udta.children?.append(meta)
                        } else {
                            let udta = MP4Node(type: "udta")
                            udta.children = [meta]
                            moov.children?.append(udta)
                        }
                    }
                }
            }

            // Serialise once to measure, then — when moov precedes mdat and
            // changed size — again with every chunk offset that points past
            // the old moov shifted by the delta.
            newMoov = try serializeMP4(moov, data: original, delta: nil,
                                       threshold: 0, path: path)
            let delta = newMoov.count - moov.rawRange.count
            if delta != 0 && doc.moovIndex < doc.mdatIndexes[0] {
                newMoov = try serializeMP4(moov, data: original, delta: delta,
                                           threshold: moov.rawRange.upperBound, path: path)
            }
        }

        // Reassemble: moov replaced, every other top-level atom verbatim.
        var newData = Data()
        var audioPairs: [(original: Range<Int>, new: Range<Int>)] = []
        for (index, node) in doc.topLevel.enumerated() {
            if index == doc.moovIndex {
                newData.append(newMoov)
                continue
            }
            let newStart = newData.count
            newData.append(original[node.rawRange])
            if node.type == "mdat" {
                audioPairs.append(
                    (original: (node.rawRange.lowerBound + node.headerSize)..<node.rawRange.upperBound,
                     new: (newStart + node.headerSize)..<(newStart + node.rawRange.count)))
            }
        }
        return RewritePlan(newData: newData, audioPairs: audioPairs,
                           expectedSnapshot: merged)
    }
}

// MARK: - WAV and AIFF (RIFF / FORM chunk containers)

extension TagEditor {

    private struct RawChunk {
        let id: String
        let payloadRange: Range<Int>
        let rawRange: Range<Int>
    }

    private struct ChunkedDocument {
        let formType: String
        let chunks: [RawChunk]
        let trailer: Range<Int>?
    }

    /// The chunk walk shared by RIFF/WAVE and FORM/AIFF: header, declared form
    /// size honoured exactly (a truncated form is corrupt), every chunk inside
    /// the form, pad bytes accounted, and any bytes past the form preserved as
    /// a trailer.
    private static func parseChunks(_ data: Data, headerID: String, bigEndian: Bool,
                                    formTypes: [String], path: String) throws -> ChunkedDocument {
        let base = data.startIndex
        guard data.count >= 12, fourcc(data, at: base, length: 4) == headerID else {
            throw TagEditorError.corruptContainer(path: path, detail: "missing \(headerID) header")
        }
        let declared = bigEndian ? be32(data, at: base + 4) : le32(data, at: base + 4)
        guard declared >= 4 else {
            throw TagEditorError.corruptContainer(path: path, detail: "absurd form size")
        }
        let formEnd = base + 8 + Int(declared)
        guard formEnd <= data.endIndex else {
            throw TagEditorError.corruptContainer(path: path, detail: "truncated form")
        }
        let formType = fourcc(data, at: base + 8, length: 4)
        guard formTypes.contains(formType) else {
            throw TagEditorError.corruptContainer(path: path,
                                                  detail: "unexpected form type \(formType)")
        }
        let chunks = try parseChunkRange(data, range: (base + 12)..<formEnd,
                                         bigEndian: bigEndian, path: path)
        let trailer = formEnd < data.endIndex ? formEnd..<data.endIndex : nil
        return ChunkedDocument(formType: formType, chunks: chunks, trailer: trailer)
    }

    private static func parseChunkRange(_ data: Data, range: Range<Int>, bigEndian: Bool,
                                        path: String) throws -> [RawChunk] {
        var chunks: [RawChunk] = []
        var cursor = range.lowerBound
        while cursor + 8 <= range.upperBound {
            let id = fourcc(data, at: cursor, length: 4)
            guard !id.isEmpty else {
                throw TagEditorError.corruptContainer(path: path, detail: "chunk with empty id")
            }
            let size = bigEndian ? be32(data, at: cursor + 4) : le32(data, at: cursor + 4)
            let payloadStart = cursor + 8
            let payloadEnd = payloadStart + Int(size)
            guard payloadEnd <= range.upperBound else {
                throw TagEditorError.corruptContainer(
                    path: path, detail: "chunk \(id) overruns its parent")
            }
            let pad = size % 2 == 1 ? 1 : 0
            let rawEnd = payloadEnd + pad
            guard rawEnd <= range.upperBound else {
                throw TagEditorError.corruptContainer(
                    path: path, detail: "chunk \(id) pad overruns its parent")
            }
            chunks.append(RawChunk(id: id, payloadRange: payloadStart..<payloadEnd,
                                   rawRange: cursor..<rawEnd))
            cursor = rawEnd
        }
        guard cursor == range.upperBound else {
            throw TagEditorError.corruptContainer(path: path,
                                                  detail: "trailing bytes inside chunk range")
        }
        return chunks
    }

    private static func riffChunk(id: String, payload: Data, bigEndian: Bool) -> Data {
        var chunk = Data(fourCCBytes(id))
        let size = UInt32(payload.count)
        chunk.append(contentsOf: bigEndian ? be32Bytes(size) : le32Bytes(size))
        chunk.append(payload)
        if payload.count % 2 == 1 { chunk.append(0x00) }
        return chunk
    }

    // MARK: WAV

    private struct WAVDocument {
        let chunks: ChunkedDocument
        let dataChunkIndex: Int
        let infoChunkIndex: Int?
        let infoSubChunks: [RawChunk]
        let id3ChunkIndex: Int?
        let id3: ID3Document?
    }

    private static func parseWAV(_ data: Data, path: String,
                                 mode: ID3Mode) throws -> WAVDocument {
        let chunks = try parseChunks(data, headerID: "RIFF", bigEndian: false,
                                     formTypes: ["WAVE"], path: path)
        guard let dataIndex = chunks.chunks.firstIndex(where: { $0.id == "data" }) else {
            throw TagEditorError.corruptContainer(path: path, detail: "no data chunk")
        }
        var infoIndex: Int?
        var infoSubChunks: [RawChunk] = []
        if let index = chunks.chunks.firstIndex(where: {
            $0.id == "LIST" && $0.payloadRange.count >= 4
                && fourcc(data, at: $0.payloadRange.lowerBound, length: 4) == "INFO"
        }) {
            infoIndex = index
            let list = chunks.chunks[index]
            infoSubChunks = try parseChunkRange(
                data, range: (list.payloadRange.lowerBound + 4)..<list.payloadRange.upperBound,
                bigEndian: false, path: path)
        }
        var id3Index: Int?
        var id3: ID3Document?
        if let index = chunks.chunks.firstIndex(where: { $0.id == "id3 " || $0.id == "ID3 " }) {
            id3Index = index
            id3 = try parseID3(data, range: chunks.chunks[index].payloadRange, path: path,
                               mode: mode, requiresExactFill: true)
        }
        return WAVDocument(chunks: chunks, dataChunkIndex: dataIndex,
                           infoChunkIndex: infoIndex, infoSubChunks: infoSubChunks,
                           id3ChunkIndex: id3Index, id3: id3)
    }

    /// The INFO field a sub-chunk id belongs to; nil for unmanaged ids
    /// (`ICOP`, `ISFT`, … are preserved verbatim, never read or rewritten).
    private static func wavInfoField(for id: String) -> TagField? {
        switch id {
        case "INAM": return .title
        case "IART": return .artist
        case "IPRD": return .album
        case "IGNR": return .genre
        case "ICRD": return .year
        case "ITRK": return .track
        case "ICMT": return .comment
        default: return nil
        }
    }

    private static func wavInfoID(for field: TagField) -> String {
        switch field {
        case .title: return "INAM"
        case .artist: return "IART"
        case .album: return "IPRD"
        case .genre: return "IGNR"
        case .year: return "ICRD"
        case .track: return "ITRK"
        case .comment: return "ICMT"
        default: return ""
        }
    }

    /// INFO fields are touched by their own patch field — `ITRK` by the track
    /// NUMBER only, since LIST/INFO has no room for a total.
    private static func wavInfoTouched(_ field: TagField, _ touch: PatchTouch) -> Bool {
        switch field {
        case .title: return touch.title
        case .artist: return touch.artist
        case .album: return touch.album
        case .genre: return touch.genre
        case .year: return touch.year
        case .track: return touch.trackNumber
        case .comment: return touch.comment
        default: return false
        }
    }

    private static func wavInfoText(_ data: Data, chunk: RawChunk) -> String? {
        let bytes = data[chunk.payloadRange]
        let end = bytes.firstIndex(of: 0) ?? bytes.endIndex
        return normalizedText(String(decoding: bytes[..<end], as: UTF8.self))
    }

    private static func wavInfoValue(for field: TagField,
                                     in snapshot: TrackTagSnapshot) -> Data? {
        let text: String?
        switch field {
        case .title: text = snapshot.title
        case .artist: text = snapshot.artist
        case .album: text = snapshot.album
        case .genre: text = snapshot.genre
        case .year: text = snapshot.year.map(String.init)
        case .track: text = snapshot.trackNumber.map(String.init)
        case .comment: text = snapshot.comment
        default: text = nil
        }
        guard let text else { return nil }
        var payload = Data(text.utf8)
        payload.append(0x00)
        return payload
    }

    /// The WAV snapshot: the `id3 ` chunk first, `LIST/INFO` as the fallback
    /// for the fields INFO can carry. Fields with no INFO home (album artist,
    /// totals, disc numbers, composer, credits, cover) come from the ID3 chunk
    /// alone.
    private static func wavSnapshot(_ doc: WAVDocument, data: Data,
                                    path: String) throws -> TrackTagSnapshot {
        let id3 = id3Snapshot(doc.id3, data: data, format: .wav)
        var infoTitle: String?
        var infoArtist: String?
        var infoAlbum: String?
        var infoGenre: String?
        var infoYear: Int?
        var infoTrack: Int?
        var infoComment: String?
        for sub in doc.infoSubChunks {
            guard let field = wavInfoField(for: sub.id) else { continue }
            let text = wavInfoText(data, chunk: sub)
            switch field {
            case .title: if infoTitle == nil { infoTitle = text }
            case .artist: if infoArtist == nil { infoArtist = text }
            case .album: if infoAlbum == nil { infoAlbum = text }
            case .genre: if infoGenre == nil { infoGenre = text }
            case .year:
                if infoYear == nil, let text { infoYear = parseYear(text) }
            case .track:
                if infoTrack == nil, let text { infoTrack = saneNumber(leadingDigits(text)) }
            case .comment: if infoComment == nil { infoComment = text }
            default: break
            }
        }
        return TrackTagSnapshot(format: .wav,
                                title: id3.title ?? infoTitle,
                                artist: id3.artist ?? infoArtist,
                                album: id3.album ?? infoAlbum,
                                albumArtist: id3.albumArtist,
                                genre: id3.genre ?? infoGenre,
                                year: id3.year ?? infoYear,
                                trackNumber: id3.trackNumber ?? infoTrack,
                                trackTotal: id3.trackTotal,
                                discNumber: id3.discNumber,
                                discTotal: id3.discTotal,
                                composer: id3.composer,
                                comment: id3.comment ?? infoComment,
                                coverImageData: id3.coverImageData,
                                coverMimeType: id3.coverMimeType,
                                credits: id3.credits)
    }

    private static func buildWAVPlan(original: Data, patch: TrackTagPatch,
                                     path: String) throws -> RewritePlan {
        let doc = try parseWAV(original, path: path, mode: .edit)
        let snapshot = try wavSnapshot(doc, data: original, path: path)
        let merged = try merging(snapshot, patch: patch, path: path)
        let touch = PatchTouch(patch)
        let infoFields: [TagField] = [.title, .artist, .album, .genre, .year, .track, .comment]
        let infoTouched = infoFields.contains { wavInfoTouched($0, touch) }

        // --- LIST/INFO, hybrid over sub-chunks ---
        var newInfoPayload: Data?
        var dropInfo = false
        if touch.isEmpty {
            // Verbatim; nothing below runs.
        } else if doc.infoChunkIndex != nil {
            var output: [Data] = []
            var emitted = Set<TagField>()
            for sub in doc.infoSubChunks {
                if let field = wavInfoField(for: sub.id), wavInfoTouched(field, touch) {
                    if !emitted.contains(field) {
                        emitted.insert(field)
                        if let value = wavInfoValue(for: field, in: merged) {
                            output.append(riffChunk(id: wavInfoID(for: field), payload: value,
                                                    bigEndian: false))
                        }
                    }
                    continue
                }
                output.append(Data(original[sub.rawRange]))
            }
            for field in infoFields {
                guard wavInfoTouched(field, touch), !emitted.contains(field),
                      let value = wavInfoValue(for: field, in: merged) else { continue }
                output.append(riffChunk(id: wavInfoID(for: field), payload: value,
                                        bigEndian: false))
            }
            if output.isEmpty {
                dropInfo = true
            } else {
                var payload = Data(fourCCBytes("INFO"))
                for bytes in output { payload.append(bytes) }
                newInfoPayload = payload
            }
        } else if infoTouched {
            var output: [Data] = []
            for field in infoFields {
                guard wavInfoTouched(field, touch),
                      let value = wavInfoValue(for: field, in: merged) else { continue }
                output.append(riffChunk(id: wavInfoID(for: field), payload: value,
                                        bigEndian: false))
            }
            if !output.isEmpty {
                var payload = Data(fourCCBytes("INFO"))
                for bytes in output { payload.append(bytes) }
                newInfoPayload = payload
            }
        }

        // --- the `id3 ` chunk ---
        var newID3Payload: Data?
        var dropID3 = false
        if touch.isEmpty {
            // Verbatim.
        } else if doc.id3ChunkIndex != nil {
            if let tag = try rewriteID3(doc.id3, data: original, merged: merged,
                                        touch: touch, path: path) {
                newID3Payload = tag
            } else {
                dropID3 = true
            }
        } else {
            // Create the chunk when the merged snapshot carries anything whose
            // only home is ID3; the new tag then carries the full snapshot.
            let needsID3 = merged.albumArtist != nil || merged.trackTotal != nil
                || merged.discNumber != nil || merged.discTotal != nil
                || merged.composer != nil || !merged.credits.isEmpty
                || merged.coverImageData != nil
            if needsID3 {
                newID3Payload = try id3TagFromSnapshot(merged, path: path)
            }
        }

        // --- reassembly ---
        var body = Data()
        var newAudioRange: Range<Int>?
        for (index, chunk) in doc.chunks.chunks.enumerated() {
            if index == doc.infoChunkIndex {
                if dropInfo { continue }
                if let payload = newInfoPayload {
                    body.append(riffChunk(id: "LIST", payload: payload, bigEndian: false))
                } else {
                    body.append(original[chunk.rawRange])
                }
                continue
            }
            if index == doc.id3ChunkIndex {
                if dropID3 { continue }
                if let payload = newID3Payload {
                    body.append(riffChunk(id: "id3 ", payload: payload, bigEndian: false))
                } else {
                    body.append(original[chunk.rawRange])
                }
                continue
            }
            let start = body.count
            body.append(original[chunk.rawRange])
            if index == doc.dataChunkIndex {
                newAudioRange = (start + 8)..<(start + 8 + chunk.payloadRange.count)
            }
        }
        if doc.infoChunkIndex == nil, let payload = newInfoPayload {
            body.append(riffChunk(id: "LIST", payload: payload, bigEndian: false))
        }
        if doc.id3ChunkIndex == nil, let payload = newID3Payload {
            body.append(riffChunk(id: "id3 ", payload: payload, bigEndian: false))
        }
        if let trailer = doc.chunks.trailer { body.append(original[trailer]) }

        var newData = Data(fourCCBytes("RIFF"))
        newData.append(contentsOf: le32Bytes(UInt32(4 + body.count)))
        newData.append(contentsOf: fourCCBytes("WAVE"))
        let headerSize = newData.count
        newData.append(body)
        guard let audioRange = newAudioRange else {
            throw TagEditorError.corruptContainer(path: path, detail: "no data chunk")
        }
        let dataChunk = doc.chunks.chunks[doc.dataChunkIndex]
        let newAudio = (headerSize + audioRange.lowerBound)..<(headerSize + audioRange.upperBound)
        return RewritePlan(newData: newData,
                           audioPairs: [(original: dataChunk.payloadRange, new: newAudio)],
                           expectedSnapshot: merged)
    }

    // MARK: AIFF

    private struct AIFFDocument {
        let chunks: ChunkedDocument
        let ssndIndex: Int
        let id3ChunkIndex: Int?
        let id3: ID3Document?
    }

    private static func parseAIFF(_ data: Data, path: String,
                                  mode: ID3Mode) throws -> AIFFDocument {
        let chunks = try parseChunks(data, headerID: "FORM", bigEndian: true,
                                     formTypes: ["AIFF", "AIFC"], path: path)
        guard let ssndIndex = chunks.chunks.firstIndex(where: { $0.id == "SSND" }) else {
            throw TagEditorError.corruptContainer(path: path, detail: "no SSND chunk")
        }
        var id3Index: Int?
        var id3: ID3Document?
        if let index = chunks.chunks.firstIndex(where: { $0.id == "ID3 " || $0.id == "id3 " }) {
            id3Index = index
            id3 = try parseID3(data, range: chunks.chunks[index].payloadRange, path: path,
                               mode: mode, requiresExactFill: true)
        }
        return AIFFDocument(chunks: chunks, ssndIndex: ssndIndex,
                            id3ChunkIndex: id3Index, id3: id3)
    }

    /// AIFF tags live in the `ID3 ` chunk alone; the legacy `NAME`/`AUTH`/
    /// `ANNO` chunks are preserved verbatim but never read or rewritten, so a
    /// cleared field can never read back stale from them.
    private static func buildAIFFPlan(original: Data, patch: TrackTagPatch,
                                      path: String) throws -> RewritePlan {
        let doc = try parseAIFF(original, path: path, mode: .edit)
        let snapshot = id3Snapshot(doc.id3, data: original, format: .aiff)
        let merged = try merging(snapshot, patch: patch, path: path)
        let touch = PatchTouch(patch)

        var newID3Payload: Data?
        var dropID3 = false
        if touch.isEmpty {
            // Verbatim.
        } else if doc.id3ChunkIndex != nil {
            if let tag = try rewriteID3(doc.id3, data: original, merged: merged,
                                        touch: touch, path: path) {
                newID3Payload = tag
            } else {
                dropID3 = true
            }
        } else {
            newID3Payload = try id3TagFromSnapshot(merged, path: path)
        }

        var body = Data()
        var newAudioRange: Range<Int>?
        for (index, chunk) in doc.chunks.chunks.enumerated() {
            if index == doc.id3ChunkIndex {
                if dropID3 { continue }
                if let payload = newID3Payload {
                    body.append(riffChunk(id: "ID3 ", payload: payload, bigEndian: true))
                } else {
                    body.append(original[chunk.rawRange])
                }
                continue
            }
            let start = body.count
            body.append(original[chunk.rawRange])
            if index == doc.ssndIndex {
                newAudioRange = (start + 8)..<(start + 8 + chunk.payloadRange.count)
            }
        }
        if doc.id3ChunkIndex == nil, let payload = newID3Payload {
            body.append(riffChunk(id: "ID3 ", payload: payload, bigEndian: true))
        }
        if let trailer = doc.chunks.trailer { body.append(original[trailer]) }

        var newData = Data(fourCCBytes("FORM"))
        newData.append(contentsOf: be32Bytes(UInt32(4 + body.count)))
        newData.append(contentsOf: fourCCBytes(doc.chunks.formType))
        let headerSize = newData.count
        newData.append(body)
        guard let audioRange = newAudioRange else {
            throw TagEditorError.corruptContainer(path: path, detail: "no SSND chunk")
        }
        let ssnd = doc.chunks.chunks[doc.ssndIndex]
        let newAudio = (headerSize + audioRange.lowerBound)..<(headerSize + audioRange.upperBound)
        return RewritePlan(newData: newData,
                           audioPairs: [(original: ssnd.payloadRange, new: newAudio)],
                           expectedSnapshot: merged)
    }
}

// MARK: - ArchaeologyFixPlanner

/// Turns an `ArchaeologyReport` into deterministic, safe one-click repairs.
///
/// Only two finding categories have an automatic answer, and both are
/// conservative:
/// - **Mismatched covers** — the album's majority cover (most common hash,
///   ties broken by hash then path) is propagated from a donor track to every
///   track in the album that is missing a cover or carries a different one.
/// - **Inconsistent disc numbering** — disc totals are normalised to the
///   album's highest present-or-declared disc, and a missing disc number is
///   filled in only when every tagged track agrees on disc 1 and nothing
///   declares a second disc. Ambiguous cases are left for a human.
///
/// Everything else — missing tracks, duplicates, masterings, upsampling,
/// damage — needs a person and produces no action. No action ever deletes a
/// file or touches audio samples, and no action is emitted for a track without
/// a `fileURL`, so every emitted action is applicable as-is.
public enum ArchaeologyFixPlanner {

    public static func plan(report: ArchaeologyReport,
                            tracks: [ArchaeologyTrackInput]) -> [ArchaeologyFixAction] {
        var byPath: [String: ArchaeologyTrackInput] = [:]
        for track in tracks where byPath[track.path] == nil {
            byPath[track.path] = track
        }
        var actions: [ArchaeologyFixAction] = []
        for finding in report.findings {
            switch finding.category {
            case .mismatchedCovers:
                actions.append(contentsOf: coverActions(finding: finding, byPath: byPath,
                                                        tracks: tracks))
            case .inconsistentDiscNumbering:
                actions.append(contentsOf: discActions(finding: finding, byPath: byPath,
                                                       tracks: tracks))
            default:
                break
            }
        }
        return Array(Set(actions)).sorted { lhs, rhs in
            if lhs.targetPath != rhs.targetPath { return lhs.targetPath < rhs.targetPath }
            if lhs.kindRank != rhs.kindRank { return lhs.kindRank < rhs.kindRank }
            return lhs.tieBreak < rhs.tieBreak
        }
    }

    // MARK: album grouping — the same key `LibraryArchaeology` groups by

    /// The folded (album, artist) key, or nil when the track names no album.
    private static func albumKey(_ track: ArchaeologyTrackInput) -> (album: String, artist: String)? {
        let album = LibrarySearch.folded(track.album ?? "")
        guard !album.isEmpty else { return nil }
        let albumArtist = LibrarySearch.folded(track.albumArtist ?? "")
        let artist = albumArtist.isEmpty
            ? LibrarySearch.folded(track.artist ?? "") : albumArtist
        return (album, artist)
    }

    /// The album groups the finding's seed tracks belong to, expanded to every
    /// track in the library that shares the group, sorted by path.
    private static func albumGroups(_ seeds: [ArchaeologyTrackInput],
                                    tracks: [ArchaeologyTrackInput]) -> [[ArchaeologyTrackInput]] {
        var keys: [(album: String, artist: String)] = []
        for seed in seeds {
            guard let key = albumKey(seed), !keys.contains(where: { $0 == key }) else { continue }
            keys.append(key)
        }
        return keys.sorted { ($0.album, $0.artist) < ($1.album, $1.artist) }.map { key in
            tracks.filter { albumKey($0).map { $0 == key } ?? false }
                .sorted { $0.path < $1.path }
        }
    }

    private static func displayAlbum(_ members: [ArchaeologyTrackInput]) -> String {
        for track in members {
            let album = (track.album ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
            if !album.isEmpty { return album }
        }
        return "Untitled album"
    }

    // MARK: mismatched covers

    private static func coverActions(finding: ArchaeologyFinding,
                                     byPath: [String: ArchaeologyTrackInput],
                                     tracks: [ArchaeologyTrackInput]) -> [ArchaeologyFixAction] {
        let seeds = finding.affectedPaths.compactMap { byPath[$0] }
        var actions: [ArchaeologyFixAction] = []
        for members in albumGroups(seeds, tracks: tracks) {
            // Donors must carry a cover and a readable file.
            let covered = members.filter { $0.coverHash != nil && $0.fileURL != nil }
            guard !covered.isEmpty else { continue }
            var counts: [ContentHash: Int] = [:]
            for track in covered { counts[track.coverHash!, default: 0] += 1 }
            // Majority by count; ties broken by hash hex so the plan is
            // deterministic no matter what order the scan reported in.
            guard let majority = counts.sorted(by: { lhs, rhs in
                lhs.value != rhs.value ? lhs.value > rhs.value : lhs.key.hex < rhs.key.hex
            }).first?.key else { continue }
            guard let donor = covered.filter({ $0.coverHash == majority })
                    .sorted(by: { $0.path < $1.path }).first,
                  let donorURL = donor.fileURL else { continue }
            let album = displayAlbum(members)
            for target in members {
                guard target.coverHash != majority, let targetURL = target.fileURL else { continue }
                actions.append(.propagateCover(targetPath: target.path, targetURL: targetURL,
                                               donorPath: donor.path, donorURL: donorURL,
                                               album: album, findingID: finding.id))
            }
        }
        return actions
    }

    // MARK: inconsistent disc numbering

    private static func saneDisc(_ value: Int?) -> Int? {
        guard let value, value >= 1 && value <= LibraryArchaeology.maximumReasonableDiscNumber
        else { return nil }
        return value
    }

    /// The disc number the checks reason about: the tag when sane, else a disc
    /// marker derived from the path — the same rule `LibraryArchaeology` uses.
    private static func effectiveDisc(_ track: ArchaeologyTrackInput) -> Int? {
        if let disc = saneDisc(track.discNumber) { return disc }
        return LibraryArchaeology.discNumberDerived(fromPath: track.path)
    }

    private static func discActions(finding: ArchaeologyFinding,
                                    byPath: [String: ArchaeologyTrackInput],
                                    tracks: [ArchaeologyTrackInput]) -> [ArchaeologyFixAction] {
        let seeds = finding.affectedPaths.compactMap { byPath[$0] }
        var actions: [ArchaeologyFixAction] = []
        for members in albumGroups(seeds, tracks: tracks) {
            let present = Set(members.compactMap(effectiveDisc))
            guard !present.isEmpty else { continue }
            let declaredMax = members.compactMap { saneDisc($0.discTotal) }.max() ?? 0
            let targetTotal = max(present.max() ?? 0, declaredMax)
            // A missing disc number is only unambiguous when every tagged track
            // agrees on disc 1 and nothing declares a second disc; otherwise
            // the track is left for a human rather than guessed at.
            let numberFixApplies = present == Set([1]) && targetTotal <= 1
            let album = displayAlbum(members)
            for member in members {
                guard let url = member.fileURL else { continue }
                var fixNumber: Int?
                if effectiveDisc(member) == nil && numberFixApplies { fixNumber = 1 }
                let memberTotal = saneDisc(member.discTotal)
                let hasDiscInfo = effectiveDisc(member) != nil || memberTotal != nil
                    || fixNumber != nil
                var fixTotal: Int?
                if targetTotal > 0 && hasDiscInfo && memberTotal != targetTotal {
                    fixTotal = targetTotal
                }
                guard fixNumber != nil || fixTotal != nil else { continue }
                actions.append(.normalizeDiscNumbering(targetPath: member.path, targetURL: url,
                                                       discNumber: fixNumber, discTotal: fixTotal,
                                                       album: album, findingID: finding.id))
            }
        }
        return actions
    }
}
