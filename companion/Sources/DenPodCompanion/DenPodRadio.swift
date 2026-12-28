// DenPod companion — Roadmap #18: DenPod Radio.
//
// Builds an offline radio programme from a set of tracks: a spoken show
// intro, ordered music with per-track commentary and artist stories, periodic
// station jingles, and an outro. Every spoken line is plain text ready for
// local `AVSpeechSynthesizer` playback, and the music bed exports as a clean
// `#EXTM3U` playlist. No network request is made and no speech is synthesised
// here; the companion can audition or sync the programme without leaving the
// machine.
//
// Track ordering is a deterministic greedy chain over `SonicDNA.distance` when
// both neighbours have fingerprints, with a hard preference for alternating
// artists so the same act never plays back-to-back while another artist
// remains. The programme's duration is budgeted against `targetMinutes`;
// tracks that would overflow the target (including reserved talk time) are
// left out and the programme closes with its outro.

import Foundation

// MARK: - overflow-safe arithmetic
//
// Programme building and transcript rendering add and multiply caller-supplied
// Int durations. Extreme inputs (Int.max minutes, Int.max track durations)
// must clamp instead of trapping, so every sum/product below goes through
// these saturating helpers.

/// Saturating addition: same-sign overflow clamps to Int.max / Int.min
/// instead of trapping. Mixed-sign addition cannot overflow.
private func saturatedAdd(_ lhs: Int, _ rhs: Int) -> Int {
    let (sum, overflow) = lhs.addingReportingOverflow(rhs)
    guard overflow else { return sum }
    return (lhs >= 0 && rhs >= 0) ? Int.max : Int.min
}

/// Saturating multiplication for budget arithmetic (minutes → seconds).
private func saturatedMultiply(_ lhs: Int, _ rhs: Int) -> Int {
    let (product, overflow) = lhs.multipliedReportingOverflow(by: rhs)
    guard overflow else { return product }
    return (lhs < 0) != (rhs < 0) ? Int.min : Int.max
}

public enum RadioSegmentKind: String, Codable, Equatable, Sendable {
    case showIntro
    case trackIntro
    case artistStory
    case jingle
    case musicTrack
    case showOutro
}

public struct RadioSegment: Identifiable, Codable, Equatable, Sendable {
    public let id: String
    public let kind: RadioSegmentKind
    public let title: String
    public let spokenScript: String?
    public let trackHashHex: String?
    public let trackPath: String?
    public let estimatedDurationSeconds: Int

    public init(id: String, kind: RadioSegmentKind, title: String,
                spokenScript: String? = nil, trackHashHex: String? = nil,
                trackPath: String? = nil,
                estimatedDurationSeconds: Int) {
        self.id = id
        self.kind = kind
        self.title = title
        self.spokenScript = spokenScript
        self.trackHashHex = trackHashHex
        self.trackPath = trackPath
        self.estimatedDurationSeconds = estimatedDurationSeconds
    }
}

public struct RadioProgramme: Identifiable, Codable, Equatable, Sendable {
    public let id: String
    public let showTitle: String
    public let themeDescription: String
    public let segments: [RadioSegment]
    public let totalDurationSeconds: Int

    public init(id: String, showTitle: String, themeDescription: String,
                segments: [RadioSegment], totalDurationSeconds: Int) {
        self.id = id
        self.showTitle = showTitle
        self.themeDescription = themeDescription
        self.segments = segments
        self.totalDurationSeconds = totalDurationSeconds
    }

    /// Spoken lines in programme order, suitable for feeding one at a time to
    /// `AVSpeechSynthesizer`.
    public func speechLines() -> [String] {
        segments.compactMap { segment in
            guard segment.kind != .musicTrack,
                  let script = segment.spokenScript else { return nil }
            let trimmed = script.trimmingCharacters(in: .whitespacesAndNewlines)
            return trimmed.isEmpty ? nil : trimmed
        }
    }

    /// Clean `#EXTM3U` export of the programme's music tracks.
    public func exportM3U() -> String {
        var lines = ["#EXTM3U"]
        for segment in segments where segment.kind == .musicTrack {
            guard let rawPath = segment.trackPath else { continue }
            let path = DenPodRadio.singleLine(rawPath)
            guard !path.isEmpty else { continue }
            let title = DenPodRadio.singleLine(segment.title)
            lines.append("#EXTINF:\(max(0, segment.estimatedDurationSeconds)),\(title)")
            lines.append(path)
        }
        return lines.joined(separator: "\n") + "\n"
    }

    public func m3uPlaylist() -> String {
        exportM3U()
    }

    public var m3u8: String {
        exportM3U()
    }

    /// A readable spoken-script sheet with running timecodes and music cues.
    public func scriptTranscript() -> String {
        var lines: [String] = []
        lines.append("DenPod Radio — \(DenPodRadio.singleLine(showTitle))")
        lines.append("Theme: \(DenPodRadio.singleLine(themeDescription))")
        lines.append("Estimated runtime: \(Self.timecode(totalDurationSeconds))")
        lines.append("")

        var elapsed = 0
        for segment in segments {
            let stamp = Self.timecode(elapsed)
            let label = segment.kind.displayLabel
            lines.append("[\(stamp)] \(label) — \(DenPodRadio.singleLine(segment.title))")
            if let script = segment.spokenScript {
                // Sanitize the raw script like every other metadata line: an
                // embedded newline of any Unicode class must not break the
                // transcript's line structure.
                let line = DenPodRadio.singleLine(script)
                if !line.isEmpty {
                    lines.append(line)
                }
            } else if segment.kind == .musicTrack {
                let duration = Self.timecode(max(0, segment.estimatedDurationSeconds))
                if let path = segment.trackPath {
                    lines.append("Music cue (\(duration)): \(DenPodRadio.singleLine(path))")
                } else {
                    lines.append("Music cue (\(duration))")
                }
            }
            lines.append("")
            elapsed = saturatedAdd(elapsed, max(0, segment.estimatedDurationSeconds))
        }
        return lines.joined(separator: "\n")
    }

    private static func timecode(_ seconds: Int) -> String {
        let clamped = max(0, seconds)
        return String(format: "%02d:%02d", clamped / 60, clamped % 60)
    }
}

extension RadioSegmentKind {
    var displayLabel: String {
        switch self {
        case .showIntro: return "SHOW INTRO"
        case .trackIntro: return "TRACK INTRO"
        case .artistStory: return "ARTIST STORY"
        case .jingle: return "JINGLE"
        case .musicTrack: return "MUSIC"
        case .showOutro: return "SHOW OUTRO"
        }
    }
}

public struct RadioTrackInput: Sendable {
    public let hash: UInt64
    public let hashHex: String
    public let title: String
    public let artist: String
    public let album: String
    public let year: Int?
    public let path: String
    public let durationSeconds: Int
    public let dna: SonicDNA?
    public let editorialNote: String?

    public init(hash: UInt64, hashHex: String, title: String, artist: String,
                album: String, year: Int? = nil, path: String,
                durationSeconds: Int, dna: SonicDNA? = nil,
                editorialNote: String? = nil) {
        self.hash = hash
        self.hashHex = hashHex
        self.title = title
        self.artist = artist
        self.album = album
        self.year = year
        self.path = path
        self.durationSeconds = durationSeconds
        self.dna = dna
        self.editorialNote = editorialNote
    }
}

private struct PendingRadioSegment {
    let kind: RadioSegmentKind
    let title: String
    let script: String?
    let hash: String?
    let path: String?
    let duration: Int
}

public enum DenPodRadio {
    /// Rough speech pacing used for duration estimates: 2.5 words per second.
    public static let speechWordsPerSecond: Double = 2.5

    // MARK: - Programme construction

    public static func buildProgramme(title: String, theme: String,
                                      tracks: [RadioTrackInput],
                                      targetMinutes: Int = 45,
                                      includeJingles: Bool = true) -> RadioProgramme {
        let programmeTitle = singleLine(title).isEmpty
            ? "DenPod Radio" : singleLine(title)
        let themeText = singleLine(theme)
        let ordered = orderTracks(tracks)
        // Saturating: an extreme targetMinutes clamps to Int.max seconds
        // instead of trapping on the multiplication.
        let budget = saturatedMultiply(max(0, targetMinutes), 60)

        let introText = showIntroScript(title: programmeTitle, theme: themeText)
        let introDuration = speechSeconds(introText)
        let outroDuration = speechSeconds(
            showOutroScript(title: programmeTitle, trackCount: ordered.count))

        var segments: [RadioSegment] = []
        var total = 0
        func append(_ pending: PendingRadioSegment) {
            let index = segments.count + 1
            let identifier = String(format: "seg-%02d-%@",
                                    index, pending.kind.rawValue)
            segments.append(RadioSegment(
                id: identifier,
                kind: pending.kind,
                title: pending.title,
                spokenScript: pending.script,
                trackHashHex: pending.hash,
                trackPath: pending.path,
                estimatedDurationSeconds: pending.duration))
            total = saturatedAdd(total, pending.duration)
        }

        let includeOutro = outroDuration <= budget
        let outroReserve = includeOutro ? outroDuration : 0

        if saturatedAdd(introDuration, outroReserve) <= budget {
            append(PendingRadioSegment(
                kind: .showIntro,
                title: programmeTitle,
                script: introText,
                hash: nil, path: nil,
                duration: introDuration))
        }

        var acceptedCount = 0
        for track in ordered {
            var block: [PendingRadioSegment] = []

            if includeJingles && acceptedCount == 0 {
                let script = openingJingleScript(title: programmeTitle,
                                                 theme: themeText)
                block.append(PendingRadioSegment(
                    kind: .jingle,
                    title: "\(programmeTitle) — Station Ident",
                    script: script,
                    hash: nil, path: nil,
                    duration: speechSeconds(script)))
            } else if includeJingles && acceptedCount > 0 &&
                        acceptedCount % 4 == 0 {
                let script = periodicJingleScript(title: programmeTitle)
                block.append(PendingRadioSegment(
                    kind: .jingle,
                    title: "\(programmeTitle) — Station Ident",
                    script: script,
                    hash: nil, path: nil,
                    duration: speechSeconds(script)))
            }

            let introScript = trackIntroScript(for: track)
            let trackTitle = displayTrackTitle(track)
            block.append(PendingRadioSegment(
                kind: .trackIntro,
                title: "Intro — \(trackTitle)",
                script: introScript,
                hash: track.hashHex,
                path: nil,
                duration: speechSeconds(introScript)))

            let hasEditorialNote: Bool = {
                guard let note = track.editorialNote else { return false }
                return !singleLine(note).isEmpty
            }()
            if acceptedCount % 3 == 1 || hasEditorialNote {
                let story = artistStoryScript(for: track)
                block.append(PendingRadioSegment(
                    kind: .artistStory,
                    title: "Artist Story — \(displayArtist(track))",
                    script: story,
                    hash: track.hashHex,
                    path: nil,
                    duration: speechSeconds(story)))
            }

            block.append(PendingRadioSegment(
                kind: .musicTrack,
                title: trackTitle,
                script: nil,
                hash: track.hashHex,
                path: track.path,
                duration: max(0, track.durationSeconds)))

            let blockDuration = block.reduce(0) {
                saturatedAdd($0, max(0, $1.duration))
            }
            guard saturatedAdd(total, blockDuration) <= budget - outroReserve else {
                break
            }
            for pending in block {
                append(pending)
            }
            acceptedCount += 1
        }

        if includeOutro {
            let outroText = showOutroScript(title: programmeTitle,
                                            trackCount: acceptedCount)
            let duration = speechSeconds(outroText)
            if saturatedAdd(total, duration) <= budget {
                append(PendingRadioSegment(
                    kind: .showOutro,
                    title: programmeTitle,
                    script: outroText,
                    hash: nil, path: nil,
                    duration: duration))
            }
        }

        // Programme identity covers every input that can change the output:
        // title, theme, the minute budget, the jingle policy, the ordered
        // track list and the segments actually accepted. Each component is
        // length-prefixed before joining, so an embedded U+001F (or any other
        // separator) inside caller text can never make two distinct
        // programmes produce the same fingerprint.
        var identityComponents: [String] = [
            "radio-programme-v2",
            programmeTitle,
            themeText,
            String(max(0, targetMinutes)),
            includeJingles ? "jingles" : "no-jingles",
        ]
        for track in ordered {
            identityComponents.append(track.hashHex)
        }
        for segment in segments {
            identityComponents.append(segment.kind.rawValue)
            identityComponents.append(segment.title)
            identityComponents.append(segment.spokenScript ?? "")
            identityComponents.append(segment.trackHashHex ?? "")
            identityComponents.append(segment.trackPath ?? "")
            identityComponents.append(String(segment.estimatedDurationSeconds))
        }
        let fingerprint = identityComponents
            .map { "\($0.utf8.count):\($0)" }
            .joined(separator: "\u{1F}")
        let programmeID = String(format: "radio-%016llx",
                                 stableHash(fingerprint))

        return RadioProgramme(
            id: programmeID,
            showTitle: programmeTitle,
            themeDescription: themeText,
            segments: segments,
            totalDurationSeconds: segments.reduce(0) {
                saturatedAdd($0, max(0, $1.estimatedDurationSeconds))
            })
    }

    // MARK: - Track ordering

    /// Deterministic greedy chain: start with the most frequent artist (so the
    /// alternation has the best chance of avoiding repeats), then at each step
    /// choose the nearest remaining track with a different artist using
    /// `SonicDNA.distance` when both have fingerprints. Ties retain input order.
    public static func orderTracks(_ tracks: [RadioTrackInput]) -> [RadioTrackInput] {
        guard tracks.count > 1 else { return tracks }

        let indexed = tracks.enumerated().map { (offset: $0.offset, track: $0.element) }
        var counts: [String: Int] = [:]
        for track in tracks {
            counts[artistKey(track), default: 0] += 1
        }
        let maximumCount = counts.values.max() ?? 0
        let start = indexed.first {
            counts[artistKey($0.track)] == maximumCount
        } ?? indexed[0]

        var remaining = indexed.filter { $0.offset != start.offset }
        var ordered = [start.track]
        var previousArtist = artistKey(start.track)

        while !remaining.isEmpty {
            let current = ordered[ordered.count - 1]
            let eligible = remaining.indices.filter {
                artistKey(remaining[$0].track) != previousArtist
            }
            let pool = eligible.isEmpty ? Array(remaining.indices) : eligible
            let chosenIndex = pool.min { lhs, rhs in
                let left = remaining[lhs]
                let right = remaining[rhs]
                let leftScore = transitionScore(from: current, to: left.track)
                let rightScore = transitionScore(from: current, to: right.track)
                if abs(leftScore - rightScore) > 1e-12 {
                    return leftScore < rightScore
                }
                return left.offset < right.offset
            } ?? pool[0]

            let next = remaining.remove(at: chosenIndex)
            ordered.append(next.track)
            previousArtist = artistKey(next.track)
        }
        return ordered
    }

    private static func transitionScore(from a: RadioTrackInput,
                                        to b: RadioTrackInput) -> Double {
        if let first = a.dna, let second = b.dna {
            return first.distance(to: second)
        }
        // No shared fingerprint evidence: rank behind every scored pair, so
        // DNA-informed pairs are still preferred. The fallback must be
        // infinite: `SonicDNA.distance` is an unbounded sum that can exceed
        // any finite constant, and a finite fallback would let an unscored
        // pair outrank a real scored distance.
        return Double.infinity
    }

    private static func artistKey(_ track: RadioTrackInput) -> String {
        singleLine(track.artist).lowercased()
    }

    // MARK: - Scripts

    private static func showIntroScript(title: String, theme: String) -> String {
        var sentences = ["Welcome to \(title)."]
        if !theme.isEmpty {
            sentences.append(sentence(theme))
        }
        sentences.append("Sit back — this is DenPod Radio.")
        return sentences.joined(separator: " ")
    }

    private static func openingJingleScript(title: String,
                                             theme: String) -> String {
        if theme.isEmpty {
            return "You're listening to DenPod Radio, with \(title)."
        }
        return "You're listening to DenPod Radio. This is \(title) — \(sentence(theme))"
    }

    private static func periodicJingleScript(title: String) -> String {
        "This is DenPod Radio, and this is \(title). More music is coming up next."
    }

    private static func trackIntroScript(for track: RadioTrackInput) -> String {
        let artist = displayArtist(track)
        let title = singleLine(track.title).isEmpty
            ? "this next track" : "\"\(singleLine(track.title))\""
        var opening = "Next on DenPod Radio, \(artist) with \(title)"
        let album = singleLine(track.album)
        if !album.isEmpty, let year = track.year {
            opening += ", from the \(year) album \"\(album)\""
        } else if !album.isEmpty {
            opening += ", from the album \"\(album)\""
        } else if let year = track.year {
            opening += ", from \(year)"
        }
        opening += "."
        var sentences = [opening]
        if let tempo = tempoSentence(for: track) {
            sentences.append(tempo)
        }
        return sentences.joined(separator: " ")
    }

    private static func artistStoryScript(for track: RadioTrackInput) -> String {
        let artist = displayArtist(track)
        var sentences: [String] = []

        if let rawNote = track.editorialNote {
            let note = singleLine(rawNote)
            if !note.isEmpty {
                sentences.append(sentence(note))
            }
        }

        let album = singleLine(track.album)
        var context: [String] = []
        if let year = track.year {
            context.append("in \(year)")
        }
        if !album.isEmpty {
            context.append("on \"\(album)\"")
        }
        if !context.isEmpty {
            sentences.append("\(artist) released it \(context.joined(separator: " ")).")
        }

        if let dna = track.dna {
            if dna.bpm > 0 {
                sentences.append("It carries a \(dna.bpm) BPM pulse.")
            } else if dna.pulse >= 40 {
                sentences.append("It has a \(dna.pulseLabel.lowercased()).")
            } else if dna.energy > 0 {
                sentences.append("Its tone is \(dna.energyLabel.lowercased()).")
            }
        }

        if sentences.isEmpty {
            let title = singleLine(track.title).isEmpty
                ? "this track" : "\"\(singleLine(track.title))\""
            sentences.append("\(artist) returns with \(title).")
        }
        return sentences.joined(separator: " ")
    }

    private static func showOutroScript(title: String, trackCount: Int) -> String {
        let noun = trackCount == 1 ? "track" : "tracks"
        return "That wraps up this edition of \(title). You heard \(trackCount) \(noun), and thank you for listening to DenPod Radio."
    }

    private static func tempoSentence(for track: RadioTrackInput) -> String? {
        guard let dna = track.dna else { return nil }
        if dna.bpm > 0 {
            if dna.pulse >= 40 {
                return "It moves with a \(dna.bpm) BPM pulse — \(dna.pulseLabel.lowercased())."
            }
            return "It moves at around \(dna.bpm) BPM."
        }
        if dna.energy > 0 {
            return "Its energy is \(dna.energyLabel.lowercased())."
        }
        return nil
    }

    // MARK: - Text helpers

    private static func displayArtist(_ track: RadioTrackInput) -> String {
        let artist = singleLine(track.artist)
        return artist.isEmpty ? "an unknown artist" : artist
    }

    private static func displayTrackTitle(_ track: RadioTrackInput) -> String {
        let artist = singleLine(track.artist)
        let title = singleLine(track.title).isEmpty ? "Untitled" : singleLine(track.title)
        return artist.isEmpty ? title : "\(artist) - \(title)"
    }

    private static func sentence(_ text: String) -> String {
        let cleaned = singleLine(text)
        guard !cleaned.isEmpty else { return "" }
        if let last = cleaned.last, ".!?".contains(last) {
            return cleaned
        }
        return cleaned + "."
    }

    static func singleLine(_ text: String) -> String {
        // Flatten the full Unicode newline class (CR, LF, VT, FF, NEL,
        // U+2028, U+2029), not just CR/LF, so no embedded line separator can
        // survive into M3U metadata or the script transcript.
        var flattened = String()
        flattened.reserveCapacity(text.utf8.count)
        for scalar in text.unicodeScalars {
            if CharacterSet.newlines.contains(scalar) {
                flattened.append(" ")
            } else {
                flattened.unicodeScalars.append(scalar)
            }
        }
        return flattened.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    private static func speechSeconds(_ text: String) -> Int {
        let words = text.split { $0.isWhitespace || $0.isNewline }.count
        guard words > 0 else { return 2 }
        return max(2, Int(ceil(Double(words) / speechWordsPerSecond)))
    }

    private static func stableHash(_ text: String) -> UInt64 {
        var value: UInt64 = 0xcbf2_9ce4_8422_2325
        for byte in text.utf8 {
            value ^= UInt64(byte)
            value = value &* 0x0000_0100_0000_01b3
        }
        return value
    }
}
