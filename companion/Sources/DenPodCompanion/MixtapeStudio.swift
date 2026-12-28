// DenPod companion — mixtape studio (roadmap #16).
//
// A mixtape is a small portable document: a title, a personal message, a
// cassette look, two sides of tracks with transition notes and a length.
// `.denpod-mixtape` is plain JSON so another DenPod listener can import the
// design and reconstruct the tape from recordings already in their own
// library. Matching prefers the content hash the two libraries can agree on,
// and falls back to case/diacritic-folded title + artist when the sender's
// recording is a different mastering.

import Foundation

/// Saturating addition for duration sums: same-sign overflow clamps to
/// Int.max / Int.min instead of trapping, so extreme or hostile mixtape
/// documents can never crash duration arithmetic.
private func saturatedAdd(_ lhs: Int, _ rhs: Int) -> Int {
    let (sum, overflow) = lhs.addingReportingOverflow(rhs)
    guard overflow else { return sum }
    return (lhs >= 0 && rhs >= 0) ? Int.max : Int.min
}

// MARK: - cassette options

public enum CassetteLength: Int, CaseIterable, Codable, Sendable {
    case c46 = 46
    case c60 = 60
    case c90 = 90
    case c120 = 120

    /// Seconds that fit on one side of the cassette (half the total length).
    public var sideLimitSeconds: Int {
        rawValue * 60 / 2
    }
}

public enum CassetteTheme: String, CaseIterable, Codable, Sendable {
    case creamPaper
    case smokedWalnut
    case terracotta
    case cobalt
    case studioBlack
}

// MARK: - document

public struct MixtapeTrackSpec: Codable, Equatable, Sendable {
    public var title: String
    public var artist: String
    public var album: String?
    public var durationSeconds: Int
    public var contentHashHex: String?
    public var transitionNote: String?

    public init(title: String,
                artist: String,
                album: String? = nil,
                durationSeconds: Int,
                contentHashHex: String? = nil,
                transitionNote: String? = nil) {
        self.title = title
        self.artist = artist
        self.album = album
        self.durationSeconds = durationSeconds
        self.contentHashHex = contentHashHex
        self.transitionNote = transitionNote
    }
}

public struct MixtapeDocument: Identifiable, Codable, Equatable, Sendable {
    public static let currentFormatVersion = 1

    public var formatVersion: Int
    public var id: String
    public var title: String
    public var personalMessage: String
    public var theme: CassetteTheme
    public var length: CassetteLength
    public var sideA: [MixtapeTrackSpec]
    public var sideB: [MixtapeTrackSpec]

    public init(formatVersion: Int = MixtapeDocument.currentFormatVersion,
                id: String = UUID().uuidString,
                title: String,
                personalMessage: String = "",
                theme: CassetteTheme = .creamPaper,
                length: CassetteLength = .c60,
                sideA: [MixtapeTrackSpec] = [],
                sideB: [MixtapeTrackSpec] = []) {
        self.formatVersion = formatVersion
        self.id = id
        self.title = title
        self.personalMessage = personalMessage
        self.theme = theme
        self.length = length
        self.sideA = sideA
        self.sideB = sideB
    }

    public var sideADurationSeconds: Int {
        // Negative durations count as zero and the sum saturates, so
        // overflowing or hostile input clamps instead of trapping.
        sideA.reduce(0) { saturatedAdd($0, max(0, $1.durationSeconds)) }
    }

    public var sideBDurationSeconds: Int {
        sideB.reduce(0) { saturatedAdd($0, max(0, $1.durationSeconds)) }
    }

    public var sideAOverLimit: Bool {
        sideADurationSeconds > length.sideLimitSeconds
    }

    public var sideBOverLimit: Bool {
        sideBDurationSeconds > length.sideLimitSeconds
    }

    /// Portable `.denpod-mixtape` JSON.
    public func exportData() throws -> Data {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        return try encoder.encode(self)
    }

    public static func importData(_ data: Data) throws -> MixtapeDocument {
        let document: MixtapeDocument
        do {
            document = try JSONDecoder().decode(MixtapeDocument.self, from: data)
        } catch {
            throw MixtapeStudioError.invalidData(error.localizedDescription)
        }
        guard document.formatVersion == currentFormatVersion else {
            throw MixtapeStudioError.unsupportedFormatVersion(
                document.formatVersion)
        }
        return document
    }
}

public enum MixtapeStudioError: Error, Equatable, LocalizedError {
    case unsupportedFormatVersion(Int)
    case invalidData(String)

    public var errorDescription: String? {
        switch self {
        case .unsupportedFormatVersion(let version):
            return "unsupported mixtape format version: \(version)"
        case .invalidData(let detail):
            return "the mixtape file could not be read: \(detail)"
        }
    }
}

// MARK: - matching and playback

public struct MixtapeMatchResult: Equatable, Sendable {
    public var spec: MixtapeTrackSpec
    public var matchedTrack: Track?
    public var confidence: Double

    public init(spec: MixtapeTrackSpec,
                matchedTrack: Track?,
                confidence: Double) {
        self.spec = spec
        self.matchedTrack = matchedTrack
        self.confidence = confidence
    }
}

public enum MixtapeStudio {

    public typealias LibraryEntry = (track: Track,
                                     title: String,
                                     artist: String,
                                     album: String?)

    /// Match every spec on both sides against a listener's library.
    public static func recreate(_ mixtape: MixtapeDocument,
                                from library: [LibraryEntry])
        -> (sideA: [MixtapeMatchResult], sideB: [MixtapeMatchResult]) {
        (
            sideA: mixtape.sideA.map { match($0, in: library) },
            sideB: mixtape.sideB.map { match($0, in: library) }
        )
    }

    /// Render an extended M3U for the tabs that resolved. `resolvedPaths`
    /// corresponds one-to-one with side A followed by side B; extra paths are
    /// ignored and unresolved tracks past the supplied paths are omitted.
    public static func renderM3U(_ mixtape: MixtapeDocument,
                                 resolvedPaths: [String]) -> String {
        var lines: [String] = ["#EXTM3U"]
        lines.append("#PLAYLIST:\(singleLine(mixtape.title))")
        let message = mixtape.personalMessage
            .trimmingCharacters(in: .whitespacesAndNewlines)
        if !message.isEmpty {
            for line in message.split(whereSeparator: { $0.isNewline }) {
                lines.append("# \(singleLine(String(line)))")
            }
        }

        let specs = mixtape.sideA + mixtape.sideB
        let count = min(specs.count, resolvedPaths.count)
        if count > 0 {
            for index in 0..<count {
                let spec = specs[index]
                let path = resolvedPaths[index]
                    .trimmingCharacters(in: .whitespacesAndNewlines)
                guard !path.isEmpty else { continue }
                let display = spec.artist.isEmpty
                    ? spec.title
                    : "\(spec.artist) - \(spec.title)"
                lines.append("#EXTINF:\(max(0, spec.durationSeconds)),\(singleLine(display))")
                if let note = spec.transitionNote,
                   !note.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                    lines.append("# transition: \(singleLine(note))")
                }
                lines.append(singleLine(path))
            }
        }
        return lines.joined(separator: "\n") + "\n"
    }

    // MARK: private

    private static func match(_ spec: MixtapeTrackSpec,
                              in library: [LibraryEntry]) -> MixtapeMatchResult {
        if let rawHash = spec.contentHashHex?
            .trimmingCharacters(in: .whitespacesAndNewlines)
            .lowercased(),
           !rawHash.isEmpty,
           let entry = library.first(where: {
               $0.track.contentHash.hex == rawHash
           }) {
            return MixtapeMatchResult(spec: spec,
                                      matchedTrack: entry.track,
                                      confidence: 1.0)
        }

        let targetTitle = LibrarySearch.folded(spec.title)
        let targetArtist = LibrarySearch.folded(spec.artist)
        guard !(targetTitle.isEmpty && targetArtist.isEmpty) else {
            return MixtapeMatchResult(spec: spec,
                                      matchedTrack: nil,
                                      confidence: 0)
        }

        let candidates = library.filter { entry in
            LibrarySearch.folded(entry.title) == targetTitle
                && LibrarySearch.folded(entry.artist) == targetArtist
        }
        guard !candidates.isEmpty else {
            return MixtapeMatchResult(spec: spec,
                                      matchedTrack: nil,
                                      confidence: 0)
        }

        let chosen: LibraryEntry
        if let album = spec.album.map(LibrarySearch.folded),
           let albumMatch = candidates.first(where: { entry in
               guard let candidateAlbum = entry.album else { return false }
               return LibrarySearch.folded(candidateAlbum) == album
           }) {
            chosen = albumMatch
        } else {
            chosen = candidates[0]
        }
        return MixtapeMatchResult(spec: spec,
                                  matchedTrack: chosen.track,
                                  confidence: 0.9)
    }

    private static func singleLine(_ text: String) -> String {
        // Flatten the full Unicode newline class, not just CR/LF, so M3U
        // metadata cannot carry an embedded line separator (VT, FF, NEL,
        // U+2028, U+2029) that splits the exported playlist.
        text.replacingOccurrences(of: "\r\n", with: " ")
            .replacingOccurrences(of: "\n", with: " ")
            .replacingOccurrences(of: "\r", with: " ")
            .replacingOccurrences(of: "\u{0B}", with: " ")
            .replacingOccurrences(of: "\u{0C}", with: " ")
            .replacingOccurrences(of: "\u{85}", with: " ")
            .replacingOccurrences(of: "\u{2028}", with: " ")
            .replacingOccurrences(of: "\u{2029}", with: " ")
    }
}
