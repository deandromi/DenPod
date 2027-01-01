// DenPod companion — smart library archive & museum PDF booklet exporter.
//
// A mixtape or a time capsule is a document one person made for another, and
// this exporter turns it into a self-contained portable folder: the audio
// (copied beside the document or referenced by relative path), an extended
// M3U, the liner notes as UTF-8 text, the transition plan as JSON, a versioned
// manifest carrying SHA-256 checksums of every exported file, and a multi-page
// museum-style PDF booklet.
//
// The booklet is rendered with pure CoreGraphics + CoreText — no SwiftUI, no
// AppKit, no window server — so `swift test` and any headless helper can
// produce it. Page one is the cover (title, date, cover-art mosaic, personal
// dedication, summary stats); the following pages are the paginated tracklist
// with per-track notes and transition cues, with page footers throughout.
// Colors are created in the sRGB color space so the PDF carries the exact
// museum palette (#FAF8F4 paper, #14120E ink, #6E6559 secondary, #B5572C
// terracotta) instead of a color-managed approximation.
//
// Two entry points share one engine:
//   * `export(mixtape:tracks:transitionCues:to:options:)` — Side A / Side B
//     sections, the personal message as the dedication, and an optional
//     transition plan matched to consecutive tracks by content hash.
//   * `export(timeCapsule:tracks:to:options:)` — chronological (per-year)
//     sections plus the snapshot's playlists and personal liner notes.
//
// Safety rules, and why:
//   * The destination must not exist yet and is never a symlink. Ancestor
//     symlinks (macOS `/tmp`, `/var`) are followed like any file dialog follows
//     them, but the created directory is re-verified after creation so a raced
//     swap cannot redirect the writes.
//   * Track filenames are built from sanitized components — no `/`, `\`, `:`
//     or control characters, no leading dots — under a deterministic
//     `NN - Artist - Title.ext` numbering, so a hostile title like `../evil`
//     can neither traverse nor collide.
//   * Audio sources must be regular files, not symlinks; anything else is
//     counted as missing rather than followed.

import CoreGraphics
import CoreText
import Foundation
import ImageIO

// MARK: - options

/// What happens to the audio when an archive is exported.
public enum AudioExportMode: String, Codable, Equatable, Sendable {
    /// Copy each track's source file into `Audio/` beside the document.
    case copyAudio
    /// Write no audio; the M3U points at the source files by relative path.
    case m3uRelativePathsOnly
    /// No audio and no M3U: the document, notes and manifest only.
    case noAudio
}

/// What an export writes besides the tracklist itself.
public struct ArchiveExportOptions: Codable, Equatable, Sendable {
    public var audioMode: AudioExportMode
    public var includePDFBooklet: Bool
    public var includeLinerNotesText: Bool
    public var includeTransitionsJSON: Bool
    public var includeManifestJSON: Bool

    public init(audioMode: AudioExportMode = .copyAudio,
                includePDFBooklet: Bool = true,
                includeLinerNotesText: Bool = true,
                includeTransitionsJSON: Bool = true,
                includeManifestJSON: Bool = true) {
        self.audioMode = audioMode
        self.includePDFBooklet = includePDFBooklet
        self.includeLinerNotesText = includeLinerNotesText
        self.includeTransitionsJSON = includeTransitionsJSON
        self.includeManifestJSON = includeManifestJSON
    }
}

// MARK: - track input

/// One track as the exporter needs it: the document supplies identity
/// metadata, this supplies what the document does not carry — where the audio
/// file lives, the cover art, the year, the personal note and the sonic label.
///
/// In both entry points the array corresponds one-to-one with the document's
/// tracks (side A then side B for a mixtape, snapshot order for a capsule),
/// the same convention `MixtapeStudio.renderM3U` uses for `resolvedPaths`.
/// Metadata fields left empty fall back to the document's values; extra
/// inputs beyond the document's track count are ignored.
public struct ArchiveTrackInput: Codable, Equatable, Sendable {
    public var title: String
    public var artist: String
    public var album: String?
    public var durationSeconds: Int
    public var year: Int?
    public var trackNote: String?
    public var sourceURL: URL?
    public var coverImageData: Data?
    public var sonicLabel: String?

    public init(title: String = "",
                artist: String = "",
                album: String? = nil,
                durationSeconds: Int = 0,
                year: Int? = nil,
                trackNote: String? = nil,
                sourceURL: URL? = nil,
                coverImageData: Data? = nil,
                sonicLabel: String? = nil) {
        self.title = title
        self.artist = artist
        self.album = album
        self.durationSeconds = durationSeconds
        self.year = year
        self.trackNote = trackNote
        self.sourceURL = sourceURL
        self.coverImageData = coverImageData
        self.sonicLabel = sonicLabel
    }
}

// MARK: - result

/// What an export produced. `exportedTrackCount` and
/// `skippedMissingAudioCount` describe the audio plan: tracks whose audio is
/// in the archive (copied, or referenced by the M3U) versus tracks that fell
/// out of it because their audio was missing. In `.noAudio` mode no audio plan
/// is attempted and both counts are zero; the manifest's `trackCount` always
/// carries the total. `totalBytes` is every byte in the output directory,
/// manifest included.
public struct ArchiveExportResult: Equatable, Sendable {
    public let outputDirectory: URL
    public let exportedTrackCount: Int
    public let skippedMissingAudioCount: Int
    public let pdfURL: URL?
    public let m3uURL: URL?
    public let manifestURL: URL?
    public let totalBytes: UInt64

    public init(outputDirectory: URL,
                exportedTrackCount: Int,
                skippedMissingAudioCount: Int,
                pdfURL: URL?,
                m3uURL: URL?,
                manifestURL: URL?,
                totalBytes: UInt64) {
        self.outputDirectory = outputDirectory
        self.exportedTrackCount = exportedTrackCount
        self.skippedMissingAudioCount = skippedMissingAudioCount
        self.pdfURL = pdfURL
        self.m3uURL = m3uURL
        self.manifestURL = manifestURL
        self.totalBytes = totalBytes
    }
}

// MARK: - errors

public enum ArchiveExporterError: LocalizedError, Equatable, Sendable {
    /// The destination already exists (anything other than a symlink) or is
    /// not a usable directory path.
    case destinationExistsOrInvalid(String)
    /// The destination is a symlink, or the created directory resolved
    /// somewhere other than the path that was verified.
    case symlinkRefused(String)
    /// The document has no tracks at all.
    case emptyArchive
    /// The booklet could not be rendered or did not verify as a readable PDF.
    case pdfRenderFailed(String)
    /// A filesystem or encoding failure; the partial archive is removed.
    case ioFailed(String)

    public var errorDescription: String? {
        switch self {
        case .destinationExistsOrInvalid(let path):
            return "the archive destination already exists or is invalid: \(path)"
        case .symlinkRefused(let path):
            return "refusing to export through a symlink: \(path)"
        case .emptyArchive:
            return "the archive is empty: the document has no tracks"
        case .pdfRenderFailed(let detail):
            return "the PDF booklet could not be rendered: \(detail)"
        case .ioFailed(let detail):
            return "the archive could not be written: \(detail)"
        }
    }
}

// MARK: - exporter

public struct ArchiveExporter: Sendable {
    public init() {}

    /// Export a mixtape as a portable archive folder.
    ///
    /// `tracks` corresponds one-to-one with `mixtape.sideA + mixtape.sideB`.
    /// The spec wins for anything the input leaves empty (title, artist,
    /// album, duration); the input supplies `sourceURL`, `coverImageData`,
    /// `year`, `trackNote` and `sonicLabel`, and the spec's `transitionNote`
    /// is always kept. `transitionCues` are matched to consecutive tracks by
    /// content hash — the low eight digest bytes, little-endian, the same
    /// value §9.9's index record stores — and every cue is written to
    /// `transitions.json` whether or not it matched a pair.
    public func export(mixtape: MixtapeDocument,
                       tracks: [ArchiveTrackInput],
                       transitionCues: [TransitionCue] = [],
                       to destinationDirectory: URL,
                       options: ArchiveExportOptions = ArchiveExportOptions()) throws -> ArchiveExportResult {
        let plan = try Self.makeMixtapePlan(mixtape: mixtape,
                                            tracks: tracks,
                                            transitionCues: transitionCues)
        return try execute(plan: plan, to: destinationDirectory, options: options)
    }

    /// Export a time capsule snapshot as a portable archive folder.
    ///
    /// `tracks` corresponds one-to-one with `snapshot.tracks` in snapshot
    /// order. The snapshot wins for anything the input leaves empty; tracks
    /// are grouped into chronological sections by the input's `year`
    /// (ascending, undated last). The snapshot's playlists and personal liner
    /// notes are carried into the booklet, the text file and the manifest.
    public func export(timeCapsule: TimeCapsuleSnapshot,
                       tracks: [ArchiveTrackInput],
                       to destinationDirectory: URL,
                       options: ArchiveExportOptions = ArchiveExportOptions()) throws -> ArchiveExportResult {
        let plan = try Self.makeTimeCapsulePlan(snapshot: timeCapsule, tracks: tracks)
        return try execute(plan: plan, to: destinationDirectory, options: options)
    }

    // MARK: - plan building

    private static func makeMixtapePlan(mixtape: MixtapeDocument,
                                        tracks: [ArchiveTrackInput],
                                        transitionCues: [TransitionCue]) throws -> ArchivePlan {
        let specs = mixtape.sideA + mixtape.sideB
        guard !specs.isEmpty else { throw ArchiveExporterError.emptyArchive }

        var merged: [PlannedTrack] = []
        merged.reserveCapacity(specs.count)
        for (index, spec) in specs.enumerated() {
            let input = index < tracks.count ? tracks[index] : ArchiveTrackInput()
            merged.append(PlannedTrack(
                number: 0,
                title: input.title.isEmpty ? spec.title : input.title,
                artist: input.artist.isEmpty ? spec.artist : input.artist,
                album: input.album ?? spec.album,
                durationSeconds: input.durationSeconds > 0
                    ? input.durationSeconds : max(0, spec.durationSeconds),
                year: input.year,
                trackNote: input.trackNote,
                transitionNote: spec.transitionNote,
                sonicLabel: input.sonicLabel,
                sourceURL: input.sourceURL,
                coverImageData: input.coverImageData,
                contentHashHex: spec.contentHashHex,
                exportedRelativePath: nil,
                audioSkipped: false,
                audioMarker: nil,
                cueToNext: nil))
        }

        // Cues join consecutive tracks by content hash; a spec without a
        // usable hash simply cannot be matched and keeps no cue line.
        if merged.count > 1, !transitionCues.isEmpty {
            let hashes: [UInt64?] = specs.map { spec in
                guard let hex = spec.contentHashHex else { return nil }
                return ContentHash(hex)?.contentHashLow
            }
            for index in 0..<(merged.count - 1) {
                guard let from = hashes[index], let to = hashes[index + 1] else { continue }
                if let cue = transitionCues.first(where: {
                    $0.fromHash == from && $0.toHash == to
                }) {
                    merged[index].cueToNext = cue
                }
            }
        }

        var sections: [PlannedSection] = []
        var cursor = 0
        for (header, count) in [("Side A", mixtape.sideA.count),
                                ("Side B", mixtape.sideB.count)] {
            guard count > 0 else { continue }
            sections.append(PlannedSection(
                header: header,
                tracks: Array(merged[cursor..<(cursor + count)])))
            cursor += count
        }

        var statLines: [String] = []
        var sideParts: [String] = []
        if !mixtape.sideA.isEmpty {
            sideParts.append("Side A \(formatDuration(mixtape.sideADurationSeconds))")
        }
        if !mixtape.sideB.isEmpty {
            sideParts.append("Side B \(formatDuration(mixtape.sideBDurationSeconds))")
        }
        if !sideParts.isEmpty {
            statLines.append(sideParts.joined(separator: " · "))
        }
        statLines.append("\(mixtape.length.rawValue)-minute cassette · "
            + humanizedIdentifier(mixtape.theme.rawValue))

        let message = mixtape.personalMessage
        let dedication = message.trimmingCharacters(in: .whitespacesAndNewlines)
        return ArchivePlan(
            kind: .mixtape,
            title: mixtape.title,
            subtitle: "Mixtape · \(humanizedIdentifier(mixtape.theme.rawValue)) · "
                + "\(mixtape.length.rawValue) minutes",
            dedication: dedication.isEmpty ? nil : message,
            sections: sections,
            cues: transitionCues,
            playlists: [],
            linerNotes: [],
            statLines: statLines,
            capturedAtUnixSeconds: nil,
            listeningPlayCount: nil)
    }

    private static func makeTimeCapsulePlan(snapshot: TimeCapsuleSnapshot,
                                            tracks: [ArchiveTrackInput]) throws -> ArchivePlan {
        guard !snapshot.tracks.isEmpty else { throw ArchiveExporterError.emptyArchive }

        var merged: [PlannedTrack] = []
        merged.reserveCapacity(snapshot.tracks.count)
        for (index, capsuleTrack) in snapshot.tracks.enumerated() {
            let input = index < tracks.count ? tracks[index] : ArchiveTrackInput()
            let fallbackDuration = Int((UInt64(capsuleTrack.durationMS) + 500) / 1000)
            merged.append(PlannedTrack(
                number: 0,
                title: input.title.isEmpty ? capsuleTrack.title : input.title,
                artist: input.artist.isEmpty ? capsuleTrack.artist : input.artist,
                album: input.album ?? (capsuleTrack.album.isEmpty ? nil : capsuleTrack.album),
                durationSeconds: input.durationSeconds > 0
                    ? input.durationSeconds : fallbackDuration,
                year: input.year,
                trackNote: input.trackNote,
                transitionNote: nil,
                sonicLabel: input.sonicLabel,
                sourceURL: input.sourceURL,
                coverImageData: input.coverImageData,
                contentHashHex: capsuleTrack.contentHashHex,
                exportedRelativePath: nil,
                audioSkipped: false,
                audioMarker: nil,
                cueToNext: nil))
        }

        // Chronological sections: one per year, ascending, undated last.
        var sections: [PlannedSection] = []
        let sortedYears = Array(Set(merged.compactMap(\.year))).sorted()
        if sortedYears.isEmpty {
            sections.append(PlannedSection(header: "Tracks", tracks: merged))
        } else {
            for year in sortedYears {
                sections.append(PlannedSection(
                    header: String(year),
                    tracks: merged.filter { $0.year == year }))
            }
            let undated = merged.filter { $0.year == nil }
            if !undated.isEmpty {
                sections.append(PlannedSection(header: "Undated", tracks: undated))
            }
        }

        let capturedDate = Date(timeIntervalSince1970:
            TimeInterval(snapshot.capturedAtUnixSeconds))
        var statLines: [String] = ["Captured \(formatArchiveDate(capturedDate))"]
        var parts: [String] = ["\(snapshot.listeningPlayCount) lifetime plays"]
        if !snapshot.playlists.isEmpty {
            parts.append("\(snapshot.playlists.count) playlists")
        }
        if !snapshot.notes.isEmpty {
            parts.append("\(snapshot.notes.count) liner notes")
        }
        statLines.append(parts.joined(separator: " · "))

        return ArchivePlan(
            kind: .timeCapsule,
            title: snapshot.label,
            subtitle: "Time capsule · captured \(formatArchiveDate(capturedDate))",
            dedication: nil,
            sections: sections,
            cues: [],
            playlists: snapshot.playlists,
            linerNotes: snapshot.notes,
            statLines: statLines,
            capturedAtUnixSeconds: snapshot.capturedAtUnixSeconds,
            listeningPlayCount: snapshot.listeningPlayCount)
    }

    // MARK: - execution

    private func execute(plan: ArchivePlan,
                         to destination: URL,
                         options: ArchiveExportOptions) throws -> ArchiveExportResult {
        let manager = FileManager.default
        let directory = try Self.prepareDestination(destination)
        do {
            var plan = plan
            let exportDate = Date()

            // Number the tracks continuously across sections, in listening
            // order, so filenames sort the way the archive plays.
            var number = 0
            for sectionIndex in plan.sections.indices {
                for trackIndex in plan.sections[sectionIndex].tracks.indices {
                    number += 1
                    plan.sections[sectionIndex].tracks[trackIndex].number = number
                }
            }
            let trackCount = number

            // The audio plan.
            var exportedAudio = 0
            var skippedAudio = 0
            var writtenFiles: [String] = []
            switch options.audioMode {
            case .copyAudio:
                let audioDirectory = directory.appendingPathComponent("Audio",
                                                                       isDirectory: true)
                var audioDirectoryCreated = false
                for sectionIndex in plan.sections.indices {
                    for trackIndex in plan.sections[sectionIndex].tracks.indices {
                        let track = plan.sections[sectionIndex].tracks[trackIndex]
                        guard let source = track.sourceURL,
                              Self.isUsableSourceFile(source) else {
                            plan.sections[sectionIndex].tracks[trackIndex].audioSkipped = true
                            plan.sections[sectionIndex].tracks[trackIndex].audioMarker =
                                "audio not included"
                            skippedAudio += 1
                            continue
                        }
                        let fileName = Self.archiveFileName(number: track.number,
                                                            artist: track.artist,
                                                            title: track.title,
                                                            sourceURL: source)
                        if !audioDirectoryCreated {
                            do {
                                try manager.createDirectory(at: audioDirectory,
                                                            withIntermediateDirectories: false)
                            } catch {
                                throw ArchiveExporterError.ioFailed(
                                    error.localizedDescription)
                            }
                            audioDirectoryCreated = true
                        }
                        let target = audioDirectory.appendingPathComponent(fileName,
                                                                          isDirectory: false)
                        do {
                            try manager.copyItem(at: source, to: target)
                        } catch {
                            throw ArchiveExporterError.ioFailed(
                                "could not copy \(source.lastPathComponent): "
                                    + error.localizedDescription)
                        }
                        let relativePath = "Audio/\(fileName)"
                        plan.sections[sectionIndex].tracks[trackIndex].exportedRelativePath =
                            relativePath
                        writtenFiles.append(relativePath)
                        exportedAudio += 1
                    }
                }
            case .m3uRelativePathsOnly:
                for sectionIndex in plan.sections.indices {
                    for trackIndex in plan.sections[sectionIndex].tracks.indices {
                        let track = plan.sections[sectionIndex].tracks[trackIndex]
                        // L14: same usability bar as .copyAudio — a vanished
                        // or symlinked source is counted as skipped rather
                        // than writing a broken path into playlist.m3u.
                        guard let source = track.sourceURL,
                              Self.isUsableSourceFile(source) else {
                            plan.sections[sectionIndex].tracks[trackIndex].audioSkipped = true
                            plan.sections[sectionIndex].tracks[trackIndex].audioMarker =
                                track.sourceURL == nil
                                    ? "no audio source" : "audio not included"
                            skippedAudio += 1
                            continue
                        }
                        plan.sections[sectionIndex].tracks[trackIndex].exportedRelativePath =
                            Self.relativePath(from: directory, to: source)
                        exportedAudio += 1
                    }
                }
            case .noAudio:
                break
            }

            // The extended M3U. `.noAudio` writes no playlist at all: there is
            // no audio plan for it to describe.
            var m3uURL: URL?
            if options.audioMode != .noAudio {
                let url = directory.appendingPathComponent("playlist.m3u",
                                                           isDirectory: false)
                try Self.writeData(Data(Self.renderM3U(plan: plan).utf8), to: url)
                m3uURL = url
                writtenFiles.append("playlist.m3u")
            }

            if options.includeLinerNotesText {
                let url = directory.appendingPathComponent("liner-notes.txt",
                                                           isDirectory: false)
                let text = Self.renderLinerNotes(plan: plan,
                                                 exportDate: exportDate,
                                                 audioMode: options.audioMode)
                try Self.writeData(Data(text.utf8), to: url)
                writtenFiles.append("liner-notes.txt")
            }

            if options.includeTransitionsJSON, !plan.cues.isEmpty {
                let url = directory.appendingPathComponent("transitions.json",
                                                           isDirectory: false)
                let file = TransitionPlanFile(formatVersion: 1, cues: plan.cues)
                try Self.writeData(Self.encodeJSON(file), to: url)
                writtenFiles.append("transitions.json")
            }

            var pdfURL: URL?
            if options.includePDFBooklet {
                let renderer = MuseumBookletRenderer(plan: plan, exportDate: exportDate)
                let pdfData = try renderer.renderPDF()
                let url = directory.appendingPathComponent("Booklet.pdf",
                                                           isDirectory: false)
                try Self.writeData(pdfData, to: url)
                // Verify the file on disk, not just the bytes in memory.
                guard let document = CGPDFDocument(url as CFURL),
                      document.numberOfPages >= 1 else {
                    throw ArchiveExporterError.pdfRenderFailed(
                        "the written booklet does not open as a PDF")
                }
                pdfURL = url
                writtenFiles.append("Booklet.pdf")
            }

            var manifestURL: URL?
            if options.includeManifestJSON {
                var files: [ManifestFile] = []
                for relativePath in writtenFiles.sorted() {
                    let url = directory.appendingPathComponent(relativePath)
                    let hash: ContentHash
                    do {
                        hash = try ContentHash.of(fileAt: url)
                    } catch {
                        throw ArchiveExporterError.ioFailed(
                            "could not checksum \(relativePath): "
                                + error.localizedDescription)
                    }
                    let bytes = (try? url.resourceValues(forKeys: [.fileSizeKey]))?
                        .fileSize ?? 0
                    files.append(ManifestFile(path: relativePath,
                                              bytes: UInt64(max(0, bytes)),
                                              sha256: hash.hex))
                }
                let manifest = ArchiveManifest(
                    formatVersion: 1,
                    kind: plan.kind.rawValue,
                    title: plan.title,
                    subtitle: plan.subtitle,
                    createdAtUnixSeconds: UInt64(exportDate.timeIntervalSince1970),
                    audioMode: options.audioMode.rawValue,
                    trackCount: trackCount,
                    exportedTrackCount: exportedAudio,
                    skippedMissingAudioCount: skippedAudio,
                    totalBytes: files.reduce(0) { $0 + $1.bytes },
                    files: files,
                    tracks: plan.sections.flatMap(\.tracks).map { track in
                        ManifestTrack(number: track.number,
                                      title: track.title,
                                      artist: track.artist,
                                      album: track.album,
                                      durationSeconds: track.durationSeconds,
                                      year: track.year,
                                      sonicLabel: track.sonicLabel,
                                      note: track.trackNote,
                                      transitionNote: track.transitionNote,
                                      file: track.exportedRelativePath,
                                      missingAudio: track.audioSkipped)
                    },
                    playlists: plan.playlists.map {
                        ManifestPlaylist(name: $0.name,
                                         trackCount: $0.trackHashes.count)
                    },
                    linerNoteCount: plan.linerNotes.count,
                    transitionCueCount: plan.cues.count)
                let url = directory.appendingPathComponent("archive-manifest.json",
                                                           isDirectory: false)
                try Self.writeData(Self.encodeJSON(manifest), to: url)
                manifestURL = url
            }

            return ArchiveExportResult(
                outputDirectory: directory,
                exportedTrackCount: exportedAudio,
                skippedMissingAudioCount: skippedAudio,
                pdfURL: pdfURL,
                m3uURL: m3uURL,
                manifestURL: manifestURL,
                totalBytes: Self.directoryBytes(directory))
        } catch {
            // A failed export leaves no half-written archive behind.
            try? manager.removeItem(at: directory)
            throw error
        }
    }

    // MARK: - destination safety

    /// Verify and create the destination directory. The destination itself is
    /// never followed: an existing symlink is refused, an existing anything
    /// else is refused, and after creation the directory must still resolve to
    /// exactly the path that was verified (a raced swap is refused and
    /// removed). Ancestor symlinks such as macOS `/tmp` → `/private/tmp` are
    /// followed, as any file dialog follows them.
    private static func prepareDestination(_ destination: URL) throws -> URL {
        let manager = FileManager.default
        let standardized = destination.standardizedFileURL
        guard standardized.path.count > 1,
              !standardized.lastPathComponent.isEmpty else {
            throw ArchiveExporterError.destinationExistsOrInvalid(destination.path)
        }
        if let attributes = try? manager.attributesOfItem(atPath: standardized.path) {
            if (attributes[.type] as? FileAttributeType) == .typeSymbolicLink {
                throw ArchiveExporterError.symlinkRefused(standardized.path)
            }
            throw ArchiveExporterError.destinationExistsOrInvalid(standardized.path)
        }
        let intended = standardized.resolvingSymlinksInPath()
        do {
            try manager.createDirectory(at: standardized, withIntermediateDirectories: true)
        } catch {
            throw ArchiveExporterError.ioFailed(error.localizedDescription)
        }
        if isSymbolicLink(standardized)
            || standardized.resolvingSymlinksInPath().path != intended.path {
            try? manager.removeItem(at: standardized)
            throw ArchiveExporterError.symlinkRefused(standardized.path)
        }
        return standardized
    }

    private static func isSymbolicLink(_ url: URL) -> Bool {
        guard let attributes = try? FileManager.default.attributesOfItem(
            atPath: url.path) else {
            return false
        }
        return (attributes[.type] as? FileAttributeType) == .typeSymbolicLink
    }

    /// A copyable audio source is a regular file and not a symlink; anything
    /// else counts as missing audio rather than being followed.
    private static func isUsableSourceFile(_ url: URL) -> Bool {
        guard let values = try? url.resourceValues(
            forKeys: [.isRegularFileKey, .isSymbolicLinkKey]) else {
            return false
        }
        return values.isRegularFile == true && values.isSymbolicLink != true
    }

    // MARK: - filenames

    /// `NN - Artist - Title.ext`, built only from sanitized components so no
    /// track name can traverse, hide or collide. The number prefix makes every
    /// filename unique regardless of metadata.
    private static func archiveFileName(number: Int,
                                        artist: String,
                                        title: String,
                                        sourceURL: URL?) -> String {
        let numberText = String(format: "%02d", number)
        let artistPart = sanitizedComponent(artist, fallback: "Unknown Artist")
        let titlePart = sanitizedComponent(title, fallback: "Untitled")
        let ext = sanitizedExtension(sourceURL?.pathExtension)
        let extensionBytes = ext.map { $0.utf8.count + 1 } ?? 0
        // HFS+ and APFS allow 255 UTF-8 bytes per component; stay well under.
        let maxBaseBytes = max(32, 240 - extensionBytes)
        var base = "\(numberText) - \(artistPart) - \(titlePart)"
        base = truncateUTF8(base, maxBytes: maxBaseBytes)
        base = base.trimmingCharacters(in: CharacterSet(charactersIn: " ."))
        if base.isEmpty { base = "\(numberText) - Untitled" }
        return ext.map { "\(base).\($0)" } ?? base
    }

    /// One filename component: path separators and colons become dashes,
    /// control characters (including every newline) become spaces, whitespace
    /// collapses, runs of dots collapse to one dot (so no `..` survives
    /// anywhere in the name), and leading dots are stripped so the result can
    /// never be `.`, `..` or a hidden file.
    private static func sanitizedComponent(_ raw: String, fallback: String) -> String {
        let separators = CharacterSet(charactersIn: "/\\:")
        var mapped = String()
        mapped.reserveCapacity(raw.count)
        for scalar in raw.unicodeScalars {
            if separators.contains(scalar) {
                mapped.append("-")
            } else if CharacterSet.controlCharacters.contains(scalar) {
                mapped.append(" ")
            } else {
                mapped.unicodeScalars.append(scalar)
            }
        }
        let collapsed = mapped.split(whereSeparator: { $0.isWhitespace })
            .joined(separator: " ")
        var dedotted = String()
        dedotted.reserveCapacity(collapsed.count)
        var previousWasDot = false
        for character in collapsed {
            if character == "." {
                if !previousWasDot { dedotted.append(character) }
                previousWasDot = true
            } else {
                dedotted.append(character)
                previousWasDot = false
            }
        }
        let stripped = dedotted.drop(while: { $0 == "." })
        let trimmed = stripped.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? fallback : String(trimmed)
    }

    private static func sanitizedExtension(_ raw: String?) -> String? {
        guard let raw else { return nil }
        let filtered = raw.lowercased().filter { $0.isLetter || $0.isNumber }
        guard !filtered.isEmpty else { return nil }
        return String(filtered.prefix(8))
    }

    /// Truncate on an extended-grapheme boundary so a multi-byte character is
    /// kept whole or omitted, never split into invalid UTF-8.
    private static func truncateUTF8(_ text: String, maxBytes: Int) -> String {
        guard maxBytes > 0 else { return "" }
        if text.utf8.count <= maxBytes { return text }
        var result = String()
        var used = 0
        for character in text {
            let cost = character.utf8.count
            if used + cost > maxBytes { break }
            result.append(character)
            used += cost
        }
        return result
    }

    /// The path of `file` relative to `directory`, with `..` hops when the
    /// file sits outside it (both are absolute, so they share the `/` root on
    /// macOS and the hops always resolve).
    private static func relativePath(from directory: URL, to file: URL) -> String {
        let dir = directory.standardizedFileURL.pathComponents
        let target = file.standardizedFileURL.pathComponents
        var common = 0
        while common < dir.count && common < target.count
            && dir[common] == target[common] {
            common += 1
        }
        guard common > 0 else { return file.standardizedFileURL.path }
        var parts: [String] = []
        for _ in common..<dir.count { parts.append("..") }
        parts.append(contentsOf: target[common...])
        let relative = parts.joined(separator: "/")
        return relative.isEmpty ? "." : relative
    }

    // MARK: - text outputs

    private static func renderM3U(plan: ArchivePlan) -> String {
        var lines: [String] = ["#EXTM3U", "#EXT-X-VERSION:3",
                               "#PLAYLIST:\(singleLine(plan.title))"]
        for section in plan.sections {
            lines.append("# \(singleLine(section.header))")
            for track in section.tracks {
                guard let relativePath = track.exportedRelativePath else { continue }
                let display = track.artist.isEmpty
                    ? track.title : "\(track.artist) - \(track.title)"
                lines.append("#EXTINF:\(max(0, track.durationSeconds)),"
                    + "\(singleLine(display))")
                lines.append(singleLine(relativePath))
            }
        }
        return lines.joined(separator: "\n") + "\n"
    }

    private static func renderLinerNotes(plan: ArchivePlan,
                                         exportDate: Date,
                                         audioMode: AudioExportMode) -> String {
        var lines: [String] = []
        lines.append(plan.title)
        lines.append(plan.subtitle)
        lines.append("")
        if let message = plan.dedication {
            let dedication = message.trimmingCharacters(in: .whitespacesAndNewlines)
            if !dedication.isEmpty {
                lines.append(contentsOf: message.components(separatedBy: .newlines))
                lines.append("")
            }
        }
        var number = 0
        for section in plan.sections {
            lines.append(section.header)
            for track in section.tracks {
                number += 1
                let display = track.artist.isEmpty
                    ? track.title : "\(track.artist) - \(track.title)"
                var head = "  \(number). \(display) (\(formatDuration(track.durationSeconds)))"
                if let relativePath = track.exportedRelativePath {
                    head += "  [\(relativePath)]"
                } else if track.audioSkipped {
                    head += "  [\(track.audioMarker ?? "audio not included")]"
                }
                lines.append(head)
                var details: [String] = []
                if let album = track.album, !album.isEmpty {
                    details.append("album: \(album)")
                }
                if let year = track.year { details.append("year: \(year)") }
                if let sonic = track.sonicLabel, !sonic.isEmpty {
                    details.append("sonic: \(sonic)")
                }
                if !details.isEmpty {
                    lines.append("      " + details.joined(separator: " · "))
                }
                if let note = track.trackNote,
                   !note.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                    for noteLine in note.components(separatedBy: .newlines) {
                        lines.append("      note: \(noteLine)")
                    }
                }
                if let transition = track.transitionNote,
                   !transition.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                    lines.append("      transition: \(singleLine(transition))")
                }
                if let cue = track.cueToNext {
                    lines.append("      cue: \(singleLine(cueDescription(cue)))")
                }
            }
            lines.append("")
        }
        if !plan.playlists.isEmpty {
            lines.append("Playlists")
            for playlist in plan.playlists {
                lines.append("  - \(singleLine(playlist.name)) "
                    + "(\(playlist.trackHashes.count) tracks)")
            }
            lines.append("")
        }
        if !plan.linerNotes.isEmpty {
            lines.append("Liner Notes")
            for note in plan.linerNotes {
                lines.append("  \(noteSubjectLine(note))")
                for storyLine in note.story.components(separatedBy: .newlines) {
                    lines.append("    \(storyLine)")
                }
            }
            lines.append("")
        }
        lines.append("--")
        lines.append("Exported by DenPod Companion on \(formatArchiveDate(exportDate))"
            + " · \(number) tracks · audio mode: \(audioMode.rawValue)")
        return lines.joined(separator: "\n") + "\n"
    }

    // MARK: - small helpers

    private static func writeData(_ data: Data, to url: URL) throws {
        do {
            try data.write(to: url, options: .atomic)
        } catch {
            throw ArchiveExporterError.ioFailed(
                "could not write \(url.lastPathComponent): \(error.localizedDescription)")
        }
    }

    private static func encodeJSON<T: Encodable>(_ value: T) throws -> Data {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        do {
            return try encoder.encode(value)
        } catch {
            throw ArchiveExporterError.ioFailed(
                "could not encode JSON: \(error.localizedDescription)")
        }
    }

    private static func directoryBytes(_ directory: URL) -> UInt64 {
        var total: UInt64 = 0
        guard let enumerator = FileManager.default.enumerator(
            at: directory,
            includingPropertiesForKeys: [.isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey],
            options: [.skipsHiddenFiles]) else {
            return 0
        }
        for case let url as URL in enumerator {
            guard let values = try? url.resourceValues(
                forKeys: [.isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey]),
                  values.isRegularFile == true,
                  values.isSymbolicLink != true,
                  let size = values.fileSize else {
                continue
            }
            total += UInt64(max(0, size))
        }
        return total
    }
}

// MARK: - plan model

private enum ArchiveKind: String {
    case mixtape
    case timeCapsule
}

private struct PlannedTrack {
    var number: Int
    var title: String
    var artist: String
    var album: String?
    var durationSeconds: Int
    var year: Int?
    var trackNote: String?
    var transitionNote: String?
    var sonicLabel: String?
    var sourceURL: URL?
    var coverImageData: Data?
    var contentHashHex: String?
    var exportedRelativePath: String?
    var audioSkipped: Bool
    var audioMarker: String?
    var cueToNext: TransitionCue?
}

private struct PlannedSection {
    var header: String
    var tracks: [PlannedTrack]
}

private struct ArchivePlan {
    var kind: ArchiveKind
    var title: String
    var subtitle: String
    var dedication: String?
    var sections: [PlannedSection]
    var cues: [TransitionCue]
    var playlists: [TimeCapsulePlaylist]
    var linerNotes: [PersonalLinerNote]
    var statLines: [String]
    var capturedAtUnixSeconds: UInt64?
    var listeningPlayCount: Int?
}

// MARK: - manifest and transitions file formats

private struct ManifestFile: Codable {
    let path: String
    let bytes: UInt64
    let sha256: String
}

private struct ManifestTrack: Codable {
    let number: Int
    let title: String
    let artist: String
    let album: String?
    let durationSeconds: Int
    let year: Int?
    let sonicLabel: String?
    let note: String?
    let transitionNote: String?
    let file: String?
    let missingAudio: Bool
}

private struct ManifestPlaylist: Codable {
    let name: String
    let trackCount: Int
}

private struct ArchiveManifest: Codable {
    let formatVersion: Int
    let kind: String
    let title: String
    let subtitle: String
    let createdAtUnixSeconds: UInt64
    let audioMode: String
    let trackCount: Int
    let exportedTrackCount: Int
    let skippedMissingAudioCount: Int
    let totalBytes: UInt64
    let files: [ManifestFile]
    let tracks: [ManifestTrack]
    let playlists: [ManifestPlaylist]
    let linerNoteCount: Int
    let transitionCueCount: Int
}

private struct TransitionPlanFile: Codable {
    let formatVersion: Int
    let cues: [TransitionCue]
}

// MARK: - shared text helpers

/// `m:ss`, or `h:mm:ss` past an hour. Negative durations count as zero.
private func formatDuration(_ seconds: Int) -> String {
    let clamped = max(0, seconds)
    let hours = clamped / 3600
    let minutes = (clamped % 3600) / 60
    let secs = clamped % 60
    if hours > 0 {
        return String(format: "%d:%02d:%02d", hours, minutes, secs)
    }
    return String(format: "%d:%02d", minutes, secs)
}

/// Flatten the full Unicode newline class so exported metadata cannot carry an
/// embedded line separator that splits a playlist or a text file line.
private func singleLine(_ text: String) -> String {
    text.replacingOccurrences(of: "\r\n", with: " ")
        .replacingOccurrences(of: "\n", with: " ")
        .replacingOccurrences(of: "\r", with: " ")
        .replacingOccurrences(of: "\u{0B}", with: " ")
        .replacingOccurrences(of: "\u{0C}", with: " ")
        .replacingOccurrences(of: "\u{85}", with: " ")
        .replacingOccurrences(of: "\u{2028}", with: " ")
        .replacingOccurrences(of: "\u{2029}", with: " ")
}

/// `creamPaper` → `cream paper`, for cassette themes and similar identifiers.
private func humanizedIdentifier(_ raw: String) -> String {
    var result = String()
    for (index, character) in raw.enumerated() {
        if character.isUppercase && index > 0 { result.append(" ") }
        result.append(contentsOf: character.lowercased())
    }
    return result
}

private func formatArchiveDate(_ date: Date) -> String {
    let formatter = DateFormatter()
    formatter.locale = Locale(identifier: "en_US_POSIX")
    formatter.dateFormat = "d MMM yyyy"
    return formatter.string(from: date)
}

/// One transition cue as a person reads it: style, crossfade and trims, then
/// the planner's reason.
private func cueDescription(_ cue: TransitionCue) -> String {
    let style: String
    switch cue.style {
    case .gaplessPreserve:
        style = "gapless join"
    case .trimSilence:
        style = "silence trimmed"
    case .softCrossfade:
        style = "soft crossfade \(cue.crossfadeMS) ms"
    case .beatMatchedCrossfade:
        style = "beat-matched crossfade \(cue.crossfadeMS) ms"
    }
    var trims = ""
    if cue.outroTrimMS > 0 || cue.introTrimMS > 0 {
        trims = " (out \(cue.outroTrimMS) ms / in \(cue.introTrimMS) ms)"
    }
    let reason = cue.reason.trimmingCharacters(in: .whitespacesAndNewlines)
    if reason.isEmpty {
        return "→ \(style)\(trims)"
    }
    return "→ \(style)\(trims) — \(reason)"
}

private func noteSubjectLine(_ note: PersonalLinerNote) -> String {
    switch note.subject {
    case .album(let artist, let title):
        var line = "Album · \(artist) — \(title)"
        if let acquired = note.acquiredAt,
           !acquired.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            line += " · acquired \(acquired)"
        }
        if let introducedBy = note.introducedBy,
           !introducedBy.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            line += " · introduced by \(introducedBy)"
        }
        return singleLine(line)
    case .track(let contentHashHex):
        return "Track · \(contentHashHex.prefix(12))"
    }
}

// MARK: - the museum booklet

private enum BookletElement {
    case line(CTLine, x: CGFloat, baselineY: CGFloat)
    case lineRight(CTLine, rightX: CGFloat, baselineY: CGFloat)
    case paragraph(CFAttributedString, rect: CGRect)
    case image(CGImage, rect: CGRect)
    case fill(CGRect, CGColor)
}

private final class BookletPage {
    var elements: [BookletElement] = []
}

/// Lays the archive out as museum pages and renders them into PDF bytes with
/// CoreGraphics + CoreText only. Layout happens first (so page footers can
/// carry "Page N of M"), then each page is drawn into a PDF context that
/// writes into memory; the bytes are verified as a readable PDF before they
/// are returned.
private final class MuseumBookletRenderer {
    private let plan: ArchivePlan
    private let exportDate: Date

    // A4, in points, Quartz coordinates (origin bottom-left, y up).
    private let pageWidth: CGFloat = 595.28
    private let pageHeight: CGFloat = 841.89
    private let marginLeft: CGFloat = 56
    private let marginRight: CGFloat = 56
    private let marginTop: CGFloat = 72
    private let marginBottom: CGFloat = 64
    private var contentWidth: CGFloat { pageWidth - marginLeft - marginRight }
    private var flowTop: CGFloat { pageHeight - marginTop }
    /// Body pages stop here, above the footer rule.
    private let flowBottom: CGFloat = 84
    /// The cover stops higher: the stats block is bottom-anchored below it.
    private let coverFlowBottom: CGFloat = 150
    private let footerRuleY: CGFloat = 54
    private let footerBaselineY: CGFloat = 36
    private let rowSpacing: CGFloat = 12
    private let numberColumnWidth: CGFloat = 30
    /// Notes are capped for the booklet only; the full text always lands in
    /// `liner-notes.txt`. The cap keeps any single row shorter than a page.
    private let pdfNoteCharacterCap = 800

    // The museum palette, created in sRGB so the PDF carries the exact hex.
    private var paper: CGColor { srgb(0xFA, 0xF8, 0xF4) }
    private var ink: CGColor { srgb(0x14, 0x12, 0x0E) }
    private var secondary: CGColor { srgb(0x6E, 0x65, 0x59) }
    private var terracotta: CGColor { srgb(0xB5, 0x57, 0x2C) }
    private var hairline: CGColor { srgb(0x6E, 0x65, 0x59, alpha: 0.4) }

    // Type: Playfair Display and IBM Plex Sans when the host process has
    // registered them (the app does at launch), the system serif and sans
    // otherwise — the same fallback DenPodTheme uses.
    private let titleFont: CTFont
    private let eyebrowFont: CTFont
    private let subtitleFont: CTFont
    private let dedicationFont: CTFont
    private let statsFont: CTFont
    private let sectionFont: CTFont
    private let trackTitleFont: CTFont
    private let metaFont: CTFont
    private let noteFont: CTFont
    private let cueFont: CTFont
    private let transitionFont: CTFont
    private let footerFont: CTFont
    private let numberFont: CTFont

    // Transient layout state; the renderer is used once, on one thread.
    private var pages: [BookletPage] = []
    private var page = BookletPage()
    private var y: CGFloat = 0
    private var pageHasContent = false
    private var currentSectionHeader: String?

    init(plan: ArchivePlan, exportDate: Date) {
        self.plan = plan
        self.exportDate = exportDate
        titleFont = Self.makeFont(
            postScriptNames: ["PlayfairDisplay-Bold", "PlayfairDisplay-SemiBold",
                              "TimesNewRomanPS-BoldMT", "Georgia-Bold"],
            families: ["Playfair Display", "Playfair", "Times New Roman",
                       "Georgia", "Times"],
            size: 26, traits: .traitBold)
        eyebrowFont = Self.makeFont(
            postScriptNames: ["IBMPlexSans-SemiBold", "IBMPlexSans-Medium",
                              "HelveticaNeue-Bold", "Helvetica-Bold"],
            families: ["IBM Plex Sans", "Helvetica Neue", "Helvetica", "Arial"],
            size: 9.5, traits: .traitBold)
        subtitleFont = Self.makeFont(
            postScriptNames: ["IBMPlexSans-Regular", "HelveticaNeue", "Helvetica"],
            families: ["IBM Plex Sans", "Helvetica Neue", "Helvetica", "Arial"],
            size: 11, traits: [])
        dedicationFont = Self.makeFont(
            postScriptNames: ["PlayfairDisplay-Italic", "TimesNewRomanPS-ItalicMT",
                              "Georgia-Italic"],
            families: ["Playfair Display", "Times New Roman", "Georgia", "Times"],
            size: 12, traits: .traitItalic)
        statsFont = Self.makeFont(
            postScriptNames: ["IBMPlexSans-Regular", "HelveticaNeue", "Helvetica"],
            families: ["IBM Plex Sans", "Helvetica Neue", "Helvetica", "Arial"],
            size: 10, traits: [])
        sectionFont = Self.makeFont(
            postScriptNames: ["IBMPlexSans-SemiBold", "IBMPlexSans-Medium",
                              "HelveticaNeue-Bold", "Helvetica-Bold"],
            families: ["IBM Plex Sans", "Helvetica Neue", "Helvetica", "Arial"],
            size: 11.5, traits: .traitBold)
        trackTitleFont = Self.makeFont(
            postScriptNames: ["PlayfairDisplay-Regular", "TimesNewRomanPSMT",
                              "Georgia"],
            families: ["Playfair Display", "Times New Roman", "Georgia", "Times"],
            size: 11.5, traits: [])
        metaFont = Self.makeFont(
            postScriptNames: ["IBMPlexSans-Regular", "HelveticaNeue", "Helvetica"],
            families: ["IBM Plex Sans", "Helvetica Neue", "Helvetica", "Arial"],
            size: 9, traits: [])
        noteFont = Self.makeFont(
            postScriptNames: ["PlayfairDisplay-Italic", "TimesNewRomanPS-ItalicMT",
                              "Georgia-Italic"],
            families: ["Playfair Display", "Times New Roman", "Georgia", "Times"],
            size: 9.5, traits: .traitItalic)
        cueFont = Self.makeFont(
            postScriptNames: ["IBMPlexSans-Regular", "HelveticaNeue", "Helvetica"],
            families: ["IBM Plex Sans", "Helvetica Neue", "Helvetica", "Arial"],
            size: 9, traits: [])
        transitionFont = Self.makeFont(
            postScriptNames: ["IBMPlexSans-Regular", "HelveticaNeue", "Helvetica"],
            families: ["IBM Plex Sans", "Helvetica Neue", "Helvetica", "Arial"],
            size: 8.5, traits: [])
        footerFont = Self.makeFont(
            postScriptNames: ["IBMPlexSans-Regular", "HelveticaNeue", "Helvetica"],
            families: ["IBM Plex Sans", "Helvetica Neue", "Helvetica", "Arial"],
            size: 8, traits: [])
        numberFont = Self.makeFont(
            postScriptNames: ["IBMPlexSans-Regular", "HelveticaNeue", "Helvetica"],
            families: ["IBM Plex Sans", "Helvetica Neue", "Helvetica", "Arial"],
            size: 9, traits: [])
    }

    // MARK: - fonts and colors

    private func srgb(_ red: Int, _ green: Int, _ blue: Int,
                      alpha: Double = 1.0) -> CGColor {
        let space = CGColorSpace(name: CGColorSpace.sRGB)
            ?? CGColorSpaceCreateDeviceRGB()
        let components: [CGFloat] = [CGFloat(red) / 255.0, CGFloat(green) / 255.0,
                                     CGFloat(blue) / 255.0, CGFloat(alpha)]
        if let color = CGColor(colorSpace: space, components: components) {
            return color
        }
        return CGColor(red: Double(red) / 255.0, green: Double(green) / 255.0,
                       blue: Double(blue) / 255.0, alpha: alpha)
    }

    /// Resolve the first candidate this process can actually see. Asking
    /// CoreText for an unknown name silently answers Helvetica, so a candidate
    /// is accepted only when the resolved PostScript or family name matches
    /// what was asked for.
    private static func makeFont(postScriptNames: [String],
                                 families: [String],
                                 size: CGFloat,
                                 traits: CTFontSymbolicTraits) -> CTFont {
        for name in postScriptNames {
            let candidate = CTFontCreateWithName(name as CFString, size, nil)
            let resolved = CTFontCopyPostScriptName(candidate) as String
            if resolved.caseInsensitiveCompare(name) == .orderedSame {
                return applyTraits(candidate, size: size, traits: traits)
            }
        }
        for family in families {
            let candidate = CTFontCreateWithName(family as CFString, size, nil)
            let resolved = CTFontCopyFamilyName(candidate) as String
            if resolved.caseInsensitiveCompare(family) == .orderedSame {
                return applyTraits(candidate, size: size, traits: traits)
            }
        }
        return applyTraits(CTFontCreateWithName("Helvetica" as CFString, size, nil),
                           size: size, traits: traits)
    }

    private static func applyTraits(_ font: CTFont,
                                    size: CGFloat,
                                    traits: CTFontSymbolicTraits) -> CTFont {
        guard !traits.isEmpty else { return font }
        if let styled = CTFontCreateCopyWithSymbolicTraits(font, size, nil,
                                                           traits, traits) {
            return styled
        }
        return font
    }

    // MARK: - text measurement

    private func makeAttributed(_ text: String,
                                font: CTFont,
                                color: CGColor) -> CFAttributedString? {
        guard let mutable = CFAttributedStringCreateMutable(nil, 0) else { return nil }
        CFAttributedStringReplaceString(mutable, CFRange(location: 0, length: 0),
                                        text as CFString)
        let range = CFRange(location: 0, length: text.utf16.count)
        CFAttributedStringSetAttribute(mutable, range, kCTFontAttributeName, font)
        CFAttributedStringSetAttribute(mutable, range,
                                       kCTForegroundColorAttributeName, color)
        return mutable
    }

    private func makeLine(_ text: String,
                          font: CTFont,
                          color: CGColor,
                          maxWidth: CGFloat?) -> CTLine? {
        guard let attributed = makeAttributed(text, font: font, color: color) else {
            return nil
        }
        let line = CTLineCreateWithAttributedString(attributed)
        if let maxWidth, lineWidth(line) > maxWidth {
            return CTLineCreateTruncatedLine(line, maxWidth, .end, nil)
        }
        return line
    }

    private func lineWidth(_ line: CTLine) -> CGFloat {
        var ascent: CGFloat = 0
        var descent: CGFloat = 0
        var leading: CGFloat = 0
        return CTLineGetTypographicBounds(line, &ascent, &descent, &leading)
    }

    private func lineHeight(_ font: CTFont) -> CGFloat {
        ceil(CTFontGetAscent(font) + CTFontGetDescent(font) + CTFontGetLeading(font))
    }

    private func paragraphHeight(_ text: String,
                                 font: CTFont,
                                 width: CGFloat) -> CGFloat {
        guard !text.isEmpty, width > 0,
              let attributed = makeAttributed(text, font: font, color: ink) else {
            return 0
        }
        let framesetter = CTFramesetterCreateWithAttributedString(attributed)
        let fit = CTFramesetterSuggestFrameSizeWithConstraints(
            framesetter, CFRange(location: 0, length: 0), nil,
            CGSize(width: width, height: CGFloat.greatestFiniteMagnitude), nil)
        return ceil(fit.height)
    }

    /// Booklet-only cap on long text, truncated on a grapheme boundary.
    private func cappedForPDF(_ text: String) -> String {
        guard text.count > pdfNoteCharacterCap else { return text }
        let prefix = text.prefix(pdfNoteCharacterCap)
        return String(prefix).trimmingCharacters(in: .whitespacesAndNewlines) + "…"
    }

    // MARK: - element append helpers

    private func appendLine(_ text: String,
                            font: CTFont,
                            color: CGColor,
                            x: CGFloat,
                            topY: CGFloat,
                            maxWidth: CGFloat? = nil,
                            into page: BookletPage?) {
        guard let line = makeLine(text, font: font, color: color, maxWidth: maxWidth) else {
            return
        }
        let baseline = topY - CTFontGetAscent(font)
        page?.elements.append(.line(line, x: x, baselineY: baseline))
    }

    private func appendCenteredLine(_ text: String,
                                    font: CTFont,
                                    color: CGColor,
                                    baselineY: CGFloat,
                                    into page: BookletPage?) {
        guard let line = makeLine(text, font: font, color: color, maxWidth: nil) else {
            return
        }
        let x = (pageWidth - lineWidth(line)) / 2
        page?.elements.append(.line(line, x: x, baselineY: baselineY))
    }

    private func appendParagraph(_ text: String,
                                 font: CTFont,
                                 color: CGColor,
                                 rect: CGRect,
                                 into page: BookletPage?) {
        guard rect.width > 0, rect.height > 0,
              let attributed = makeAttributed(text, font: font, color: color) else {
            return
        }
        page?.elements.append(.paragraph(attributed, rect: rect))
    }

    // MARK: - page layout

    func layoutPages() -> [BookletPage] {
        pages = []
        layoutCover()
        layoutBody()
        addFooters()
        return pages
    }

    private func layoutCover() {
        page = BookletPage()
        pageHasContent = true
        y = flowTop

        // Terracotta rule across the top.
        page.elements.append(.fill(
            CGRect(x: marginLeft, y: y - 3, width: contentWidth, height: 3),
            terracotta))
        y -= 3 + 30

        let eyebrow = plan.kind == .mixtape
            ? "DENPOD MIXTAPE ARCHIVE" : "DENPOD TIME CAPSULE ARCHIVE"
        appendLine(eyebrow, font: eyebrowFont, color: terracotta,
                   x: marginLeft, topY: y, maxWidth: contentWidth, into: page)
        y -= lineHeight(eyebrowFont) + 10

        let titleHeight = paragraphHeight(plan.title, font: titleFont,
                                          width: contentWidth)
        if titleHeight > 0 {
            appendParagraph(plan.title, font: titleFont, color: ink,
                            rect: CGRect(x: marginLeft, y: y - titleHeight,
                                         width: contentWidth, height: titleHeight),
                            into: page)
            y -= titleHeight + 8
        }

        let subtitleHeight = paragraphHeight(plan.subtitle, font: subtitleFont,
                                             width: contentWidth)
        if subtitleHeight > 0 {
            appendParagraph(plan.subtitle, font: subtitleFont, color: secondary,
                            rect: CGRect(x: marginLeft, y: y - subtitleHeight,
                                         width: contentWidth, height: subtitleHeight),
                            into: page)
            y -= subtitleHeight + 26
        }

        let covers = decodeCovers(limit: 4)
        if !covers.isEmpty {
            y -= layoutMosaic(covers, topY: y) + 26
        }

        if let dedication = plan.dedication,
           !dedication.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            let capped = cappedForPDF(dedication)
            let available = max(0, y - coverFlowBottom)
            let height = min(paragraphHeight(capped, font: dedicationFont,
                                             width: contentWidth),
                             available)
            if height > 0 {
                appendParagraph(capped, font: dedicationFont, color: ink,
                                rect: CGRect(x: marginLeft, y: y - height,
                                             width: contentWidth, height: height),
                                into: page)
            }
        }

        layoutCoverStats()
        pages.append(page)
        page = BookletPage()
        pageHasContent = false
    }

    private func layoutCoverStats() {
        var lines = plan.statLines
        lines.append("Exported \(formatArchiveDate(exportDate)) by DenPod Companion")
        for (index, text) in lines.enumerated() {
            let baseline = footerRuleY + 30 + CGFloat(lines.count - 1 - index) * 15
            appendCenteredLine(singleLine(text), font: statsFont, color: secondary,
                               baselineY: baseline, into: page)
        }
    }

    /// Up to four distinct decodable covers, in track order.
    private func decodeCovers(limit: Int) -> [CGImage] {
        var images: [CGImage] = []
        var seen: [Data] = []
        for section in plan.sections {
            for track in section.tracks {
                guard let data = track.coverImageData, !data.isEmpty else { continue }
                if seen.contains(data) { continue }
                guard let source = CGImageSourceCreateWithData(data as CFData, nil),
                      CGImageSourceGetCount(source) > 0,
                      let image = CGImageSourceCreateImageAtIndex(source, 0, nil) else {
                    continue
                }
                seen.append(data)
                images.append(image)
                if images.count >= limit { return images }
            }
        }
        return images
    }

    /// Draws the cover mosaic and returns the height it consumed.
    private func layoutMosaic(_ images: [CGImage], topY: CGFloat) -> CGFloat {
        let gap: CGFloat = 16
        switch images.count {
        case 1:
            let side = min(260, contentWidth)
            let x = marginLeft + (contentWidth - side) / 2
            drawFramed(images[0], in: CGRect(x: x, y: topY - side,
                                             width: side, height: side))
            return side
        case 2:
            let side = (contentWidth - gap) / 2
            drawFramed(images[0], in: CGRect(x: marginLeft, y: topY - side,
                                             width: side, height: side))
            drawFramed(images[1], in: CGRect(x: marginLeft + side + gap,
                                             y: topY - side, width: side, height: side))
            return side
        case 3:
            let side = (contentWidth - 2 * gap) / 3
            for (index, image) in images.enumerated() {
                drawFramed(image, in: CGRect(
                    x: marginLeft + CGFloat(index) * (side + gap),
                    y: topY - side, width: side, height: side))
            }
            return side
        default:
            let side = (contentWidth - gap) / 2
            for (index, image) in images.prefix(4).enumerated() {
                let column = index % 2
                let row = index / 2
                drawFramed(image, in: CGRect(
                    x: marginLeft + CGFloat(column) * (side + gap),
                    y: topY - CGFloat(row + 1) * side - CGFloat(row) * gap,
                    width: side, height: side))
            }
            return 2 * side + gap
        }
    }

    /// A terracotta mat behind the aspect-fitted image: the frame shows as a
    /// border around the rect and as a mat where the image is narrower.
    private func drawFramed(_ image: CGImage, in rect: CGRect) {
        page.elements.append(.fill(rect.insetBy(dx: -1.5, dy: -1.5), terracotta))
        page.elements.append(.image(image, rect: aspectFit(image, in: rect)))
    }

    private func aspectFit(_ image: CGImage, in rect: CGRect) -> CGRect {
        let imageWidth = CGFloat(image.width)
        let imageHeight = CGFloat(image.height)
        guard imageWidth > 0, imageHeight > 0 else { return rect }
        let scale = min(rect.width / imageWidth, rect.height / imageHeight)
        let width = imageWidth * scale
        let height = imageHeight * scale
        return CGRect(x: rect.midX - width / 2, y: rect.midY - height / 2,
                      width: width, height: height)
    }

    // MARK: - body pages

    private func layoutBody() {
        page = BookletPage()
        pageHasContent = false
        y = flowTop
        beginPage(sectionHeader: nil)
        for section in plan.sections {
            startSection(section.header)
            for track in section.tracks {
                let model = modelRow(track)
                ensureSpace(model.height + rowSpacing)
                drawRow(model)
                y -= rowSpacing
            }
        }
        if !plan.playlists.isEmpty {
            layoutPlaylistsBlock()
        }
        if !plan.linerNotes.isEmpty {
            layoutLinerNotesBlock()
        }
        if pageHasContent {
            pages.append(page)
        }
    }

    /// Start a fresh page: full-width top rule, then an optional section
    /// header (a continuation carries "(continued)").
    private func beginPage(sectionHeader: String?) {
        if pageHasContent {
            pages.append(page)
        }
        page = BookletPage()
        pageHasContent = false
        y = flowTop
        page.elements.append(.fill(
            CGRect(x: marginLeft, y: y - 2, width: contentWidth, height: 2),
            terracotta))
        y -= 2 + 16
        if let header = sectionHeader {
            appendLine("\(header) (continued)".uppercased(), font: sectionFont,
                       color: terracotta, x: marginLeft, topY: y,
                       maxWidth: contentWidth, into: page)
            y -= lineHeight(sectionFont) + 10
            pageHasContent = true
        }
        currentSectionHeader = sectionHeader
    }

    private func startSection(_ header: String) {
        let headerHeight = 2.5 + 9 + lineHeight(sectionFont) + 12
        // Keep a header from being orphaned at the bottom of a page. A break
        // here starts a fresh page without a "(continued)" header: the section
        // being started has not appeared yet, so there is nothing to continue.
        if pageHasContent, y - (headerHeight + 48) < flowBottom {
            beginPage(sectionHeader: nil)
        }
        page.elements.append(.fill(
            CGRect(x: marginLeft, y: y - 2.5, width: 44, height: 2.5),
            terracotta))
        y -= 2.5 + 9
        appendLine(header.uppercased(), font: sectionFont, color: terracotta,
                   x: marginLeft, topY: y, maxWidth: contentWidth, into: page)
        y -= lineHeight(sectionFont) + 12
        pageHasContent = true
        currentSectionHeader = header
    }

    /// Break the page when the next block would cross the bottom margin. A
    /// block taller than a whole page is placed anyway (its paragraph rects
    /// are clamped), which cannot loop because the page then has content.
    private func ensureSpace(_ height: CGFloat) {
        guard pageHasContent, y - height < flowBottom else { return }
        beginPage(sectionHeader: currentSectionHeader)
    }

    // MARK: - track rows

    private struct RowModel {
        var numberLine: CTLine?
        var titleLine: CTLine?
        var durationLine: CTLine?
        var metaLine: CTLine?
        var noteAttributed: CFAttributedString?
        var noteHeight: CGFloat = 0
        var transitionLine: CTLine?
        var cueLine: CTLine?
        var height: CGFloat = 0
    }

    private func metaText(_ track: PlannedTrack) -> String? {
        var parts: [String] = []
        if !track.artist.isEmpty { parts.append(track.artist) }
        if let album = track.album, !album.isEmpty { parts.append(album) }
        if let year = track.year { parts.append(String(year)) }
        if let sonic = track.sonicLabel, !sonic.isEmpty { parts.append(sonic) }
        if let marker = track.audioMarker { parts.append(marker) }
        let joined = parts.joined(separator: " · ")
        return joined.isEmpty ? nil : joined
    }

    /// Measure and prepare one track row. The same model drives pagination
    /// and drawing, so the two can never disagree about a row's height.
    private func modelRow(_ track: PlannedTrack) -> RowModel {
        var model = RowModel()
        let textWidth = contentWidth - numberColumnWidth
        let durationWidth: CGFloat = 64

        model.numberLine = makeLine(String(format: "%02d", track.number),
                                    font: numberFont, color: secondary,
                                    maxWidth: numberColumnWidth - 6)
        let titleMax = textWidth - durationWidth - 8
        model.titleLine = makeLine(singleLine(track.title), font: trackTitleFont,
                                   color: ink, maxWidth: max(20, titleMax))
        model.durationLine = makeLine(formatDuration(track.durationSeconds),
                                      font: metaFont, color: secondary,
                                      maxWidth: durationWidth)
        model.height += lineHeight(trackTitleFont) + 4

        if let meta = metaText(track) {
            model.metaLine = makeLine(singleLine(meta), font: metaFont,
                                      color: secondary, maxWidth: textWidth)
            model.height += lineHeight(metaFont) + 3
        }

        if let note = track.trackNote,
           !note.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            let capped = cappedForPDF(note)
            model.noteAttributed = makeAttributed(capped, font: noteFont,
                                                  color: secondary)
            model.noteHeight = paragraphHeight(capped, font: noteFont,
                                               width: textWidth)
            model.height += model.noteHeight + 4
        }

        if let transition = track.transitionNote,
           !transition.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            model.transitionLine = makeLine("transition: " + singleLine(transition),
                                            font: transitionFont, color: secondary,
                                            maxWidth: textWidth)
            model.height += lineHeight(transitionFont) + 3
        }

        if let cue = track.cueToNext {
            model.cueLine = makeLine(singleLine(cueDescription(cue)), font: cueFont,
                                     color: terracotta, maxWidth: textWidth)
            model.height += lineHeight(cueFont) + 3
        }
        return model
    }

    /// Draws one prepared row. The cursor advances by exactly the heights
    /// `modelRow` measured, so pagination and drawing never disagree.
    private func drawRow(_ model: RowModel) {
        let textX = marginLeft + numberColumnWidth
        let textWidth = contentWidth - numberColumnWidth
        var cursor = y

        // Line 1: number, title and duration share one baseline.
        let baseline = cursor - CTFontGetAscent(trackTitleFont)
        if let numberLine = model.numberLine {
            page.elements.append(.line(numberLine, x: marginLeft, baselineY: baseline))
        }
        if let titleLine = model.titleLine {
            page.elements.append(.line(titleLine, x: textX, baselineY: baseline))
        }
        if let durationLine = model.durationLine {
            page.elements.append(.lineRight(durationLine,
                                            rightX: pageWidth - marginRight,
                                            baselineY: baseline))
        }
        cursor -= lineHeight(trackTitleFont) + 4

        if let metaLine = model.metaLine {
            let metaBaseline = cursor - CTFontGetAscent(metaFont)
            page.elements.append(.line(metaLine, x: textX, baselineY: metaBaseline))
            cursor -= lineHeight(metaFont) + 3
        }

        if let noteAttributed = model.noteAttributed, model.noteHeight > 0 {
            // Clamped to the space left on the page; with the note cap a row
            // always fits a fresh page, so this only guards hostile input.
            let height = min(model.noteHeight, max(0, cursor - flowBottom))
            if height > 0 {
                page.elements.append(.paragraph(noteAttributed,
                                                rect: CGRect(x: textX,
                                                             y: cursor - height,
                                                             width: textWidth,
                                                             height: height)))
            }
            cursor -= model.noteHeight + 4
        }

        if let transitionLine = model.transitionLine {
            let lineBaseline = cursor - CTFontGetAscent(transitionFont)
            page.elements.append(.line(transitionLine, x: textX,
                                       baselineY: lineBaseline))
            cursor -= lineHeight(transitionFont) + 3
        }

        if let cueLine = model.cueLine {
            let lineBaseline = cursor - CTFontGetAscent(cueFont)
            page.elements.append(.line(cueLine, x: textX, baselineY: lineBaseline))
            cursor -= lineHeight(cueFont) + 3
        }

        y = cursor
        pageHasContent = true
    }

    // MARK: - capsule blocks

    private func layoutPlaylistsBlock() {
        startSection("Playlists")
        for playlist in plan.playlists {
            let count = playlist.trackHashes.count
            let text = "\(singleLine(playlist.name)) — \(count) "
                + (count == 1 ? "track" : "tracks")
            let height = lineHeight(trackTitleFont) + 6
            ensureSpace(height)
            appendLine(text, font: trackTitleFont, color: ink, x: marginLeft,
                       topY: y, maxWidth: contentWidth, into: page)
            y -= height
            pageHasContent = true
        }
    }

    private func layoutLinerNotesBlock() {
        startSection("Liner Notes")
        for note in plan.linerNotes {
            let subject = noteSubjectLine(note)
            let story = cappedForPDF(note.story)
            let subjectHeight = lineHeight(metaFont) + 3
            let storyHeight = paragraphHeight(story, font: noteFont,
                                              width: contentWidth)
            ensureSpace(subjectHeight + storyHeight + 12)
            appendLine(subject, font: metaFont, color: secondary, x: marginLeft,
                       topY: y, maxWidth: contentWidth, into: page)
            y -= subjectHeight
            let height = min(storyHeight, max(0, y - flowBottom))
            if height > 0 {
                appendParagraph(story, font: noteFont, color: ink,
                                rect: CGRect(x: marginLeft, y: y - height,
                                             width: contentWidth, height: height),
                                into: page)
            }
            y -= storyHeight + 12
            pageHasContent = true
        }
    }

    // MARK: - footers

    private func addFooters() {
        let total = pages.count
        for (index, page) in pages.enumerated() {
            page.elements.append(.fill(
                CGRect(x: marginLeft, y: footerRuleY, width: contentWidth, height: 0.75),
                hairline))
            if let line = makeLine(singleLine("DenPod Museum · \(plan.title)"),
                                   font: footerFont, color: secondary,
                                   maxWidth: contentWidth - 110) {
                page.elements.append(.line(line, x: marginLeft,
                                           baselineY: footerBaselineY))
            }
            if let line = makeLine("Page \(index + 1) of \(total)", font: footerFont,
                                   color: secondary, maxWidth: nil) {
                page.elements.append(.lineRight(line,
                                                rightX: pageWidth - marginRight,
                                                baselineY: footerBaselineY))
            }
        }
    }

    // MARK: - rendering

    func renderPDF() throws -> Data {
        let laidOut = layoutPages()
        guard !laidOut.isEmpty else {
            throw ArchiveExporterError.pdfRenderFailed("no pages were laid out")
        }
        let data = NSMutableData()
        var mediaBox = CGRect(x: 0, y: 0, width: pageWidth, height: pageHeight)
        guard let consumer = CGDataConsumer(data: data) else {
            throw ArchiveExporterError.pdfRenderFailed(
                "could not allocate the PDF data consumer")
        }
        let info: [CFString: Any] = [
            kCGPDFContextTitle: plan.title as CFString,
            kCGPDFContextCreator: "DenPod Companion" as CFString,
        ]
        guard let context = CGContext(consumer: consumer, mediaBox: &mediaBox,
                                      info as CFDictionary) else {
            throw ArchiveExporterError.pdfRenderFailed(
                "CoreGraphics refused the PDF context")
        }
        for page in laidOut {
            context.beginPDFPage(nil)
            draw(page, into: context)
            context.endPDFPage()
        }
        context.closePDF()

        let pdfData = data as Data
        // Verify the bytes are a genuine, readable PDF before they touch disk.
        guard pdfData.count > 8, pdfData.prefix(5) == Data("%PDF-".utf8) else {
            throw ArchiveExporterError.pdfRenderFailed(
                "the rendered bytes do not start with %PDF-")
        }
        guard let provider = CGDataProvider(data: pdfData as CFData),
              let document = CGPDFDocument(provider) else {
            throw ArchiveExporterError.pdfRenderFailed(
                "the rendered PDF does not open")
        }
        guard document.numberOfPages == laidOut.count else {
            throw ArchiveExporterError.pdfRenderFailed(
                "page count mismatch: laid out \(laidOut.count), "
                    + "PDF carries \(document.numberOfPages)")
        }
        return pdfData
    }

    private func draw(_ page: BookletPage, into context: CGContext) {
        context.setFillColor(paper)
        context.fill(CGRect(x: 0, y: 0, width: pageWidth, height: pageHeight))
        for element in page.elements {
            switch element {
            case .fill(let rect, let color):
                context.setFillColor(color)
                context.fill(rect)
            case .image(let image, let rect):
                context.draw(image, in: rect)
            case .line(let line, let x, let baselineY):
                context.textPosition = CGPoint(x: x, y: baselineY)
                CTLineDraw(line, context)
            case .lineRight(let line, let rightX, let baselineY):
                context.textPosition = CGPoint(x: rightX - lineWidth(line),
                                               y: baselineY)
                CTLineDraw(line, context)
            case .paragraph(let attributed, let rect):
                let framesetter = CTFramesetterCreateWithAttributedString(attributed)
                let path = CGPath(rect: rect, transform: nil)
                let frame = CTFramesetterCreateFrame(
                    framesetter, CFRange(location: 0, length: 0), path, nil)
                CTFrameDraw(frame, context)
            }
        }
    }
}
