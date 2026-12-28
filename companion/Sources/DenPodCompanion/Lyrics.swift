// DenPod companion — lyrics, supplied at sync as the sidecar the device reads.
//
// The device already has the reader and the screen: `den_library_bridge_load_lrc`
// opens the `.lrc` beside each track (the track's path with `.lrc` for an
// extension) and `den_library_bridge_parse_lrc` shows it on §4.4's lyrics view.
// What was missing was everything on this side of the cable — nothing wrote
// that file, so the view was always empty. This file is that writer's other
// half: find a track's lyrics, normalise them to what the device's parser can
// show, and name every place the normalisation had to give something up.
//
// The caps are the firmware's, copied from `den_library_bridge.h` and not
// chosen here:
//
//   * 96 lines (`DEN_LIBRARY_LYRIC_LINES_MAX`);
//   * 96 bytes a line including the NUL, so 95 bytes of text;
//   * 8192 bytes of scratch (`DEN_LIBRARY_LRC_SCRATCH_BYTES`): the device reads
//     at most that much of the file, so a longer file's tail is invisible there
//     even when the parser would have liked it.
//
// The firmware parser is lenient in ways a normaliser must not be silent
// about, because leniency at the far end reads as mangling at this one:
//
//   * a line past the 96th is dropped in file order;
//   * a line longer than 95 bytes is cut mid-codepoint if it has to be;
//   * only the first 8192 bytes are read at all;
//   * `[offset:…]` is not a tag it recognises, so a file that leans on it
//     plays its words at the wrong second.
//
// So the companion does the giving-up here, by name: `prepare` returns the
// bytes the device will show, already sorted, already inside every cap, and a
// warning for each thing it dropped, truncated or reinterpreted. Nothing is
// fetched — the sources are a sidecar the person put beside the file and the
// file's own embedded tag, both local (§3.10's network list is unchanged).
// Embedded lyrics are supplied only when they are already timed (`[mm:ss]…`):
// distributing plain text over the track's duration would invent timestamps
// nobody wrote, so untimed embedded text is reported, not placed.

import Foundation

/// One timed line, the unit both parsers agree on.
public struct LyricsLine: Hashable, Sendable {
    public let timeMilliseconds: UInt32
    public let text: String

    public init(timeMilliseconds: UInt32, text: String) {
        self.timeMilliseconds = timeMilliseconds
        self.text = text
    }
}

/// Something `prepare` had to give up or reinterpret, said once per kind with
/// the count that makes it actionable. A warning is not a failure: the lyrics
/// are supplied, and the sync's report carries this beside them, so a person
/// is never left guessing why the last verse is missing (§7.7's failure list
/// is honest only if the near-misses are listed too).
public enum LyricsWarning: Hashable, Sendable {
    /// Timed lines beyond the device's 96-line cap were dropped — the earliest
    /// 96 by timestamp are the ones kept. `dropped` counts the lines lost.
    case linesDroppedBeyondCap(dropped: Int)

    /// Lines longer than the device's 95 usable bytes were shortened, cut
    /// between characters rather than inside one. `count` is how many lines.
    case linesTruncated(count: Int)

    /// The normalised text reached the device's 8192-byte scratch cap, so the
    /// tail was dropped whole — never a line cut in half. `droppedLines`
    /// counts the lines lost.
    case scratchLimitReached(droppedLines: Int)

    /// The source held no timed line the device could show: plain text, or
    /// metadata only. Nothing is supplied for this track.
    case noTimedLines

    /// The source's `[offset:±ms]` was baked into every timestamp, because the
    /// device parser ignores the tag and would otherwise show the words at
    /// the wrong second. The value is the offset that was applied.
    case offsetApplied(milliseconds: Int)

    /// Timestamps the device's 32-bit millisecond range could not hold were
    /// clamped into it. The firmware parser wraps such a value in `uint32_t`,
    /// which would move the line to the start of the song; the normaliser
    /// clamps instead, so a line never plays before the second it was written
    /// at, and says so here rather than showing the move as a surprise.
    /// `count` is how many timestamps were clamped.
    case timestampsClamped(count: Int)

    /// The source's bytes were not UTF-8 and were read as ISO Latin-1, the
    /// superset that keeps every byte value. The device will show the
    /// re-encoded UTF-8; if that is not what the person wrote, the sidecar on
    /// the Mac is the place to fix it.
    case nonUTF8DecodedAsLatin1
}

/// The result of normalising one track's lyrics: the exact bytes to write, or
/// nothing when there is nothing the device could show, and every warning
/// along the way.
public struct LyricsPreparation: Hashable, Sendable {
    /// The bytes the device should hold, or nil when the source had no timed
    /// line (`noTimedLines` in `warnings` says so).
    public let normalizedData: Data?

    public let warnings: [LyricsWarning]

    public init(normalizedData: Data?, warnings: [LyricsWarning]) {
        self.normalizedData = normalizedData
        self.warnings = warnings
    }

    /// What the planner schedules: a content-hash identity over the exact
    /// bytes, and their size. Nil exactly when `normalizedData` is.
    public var supply: LyricsSupply? {
        normalizedData.map {
            LyricsSupply(normalizedData: $0, warnings: warnings)
        }
    }
}

/// One track's lyrics as the planner sees them: bytes with an identity, so a
/// `.lrc` is planned, fitted and verified exactly like the audio beside it
/// (§7.7: everything is calculated before anything starts, lyrics included).
public struct LyricsSupply: Hashable, Sendable {
    /// The exact bytes to write to the device.
    public let normalizedData: Data

    /// SHA-256 of those bytes — the identity a copy line carries and the
    /// executor verifies, so the device's later scan can recognise its own
    /// copy and the next plan is empty.
    public let contentHash: ContentHash

    public let warnings: [LyricsWarning]

    public var bytes: UInt64 { UInt64(normalizedData.count) }

    public init(normalizedData: Data, warnings: [LyricsWarning] = []) {
        self.normalizedData = normalizedData
        self.contentHash = ContentHash.of(data: normalizedData)
        self.warnings = warnings
    }
}

/// A normalisation warning tied to the track and device path it is about, so
/// the app can say which song lost its last verse without re-deriving it.
public struct LyricsWarningRecord: Hashable, Sendable {
    public let trackHash: ContentHash
    public let lyricsPath: String
    public let warning: LyricsWarning

    public init(trackHash: ContentHash, lyricsPath: String,
                warning: LyricsWarning) {
        self.trackHash = trackHash
        self.lyricsPath = lyricsPath
        self.warning = warning
    }

    /// The sentence a person reads. It names the song's `.lrc` and what was
    /// given up; the counts come from the warning itself.
    public var message: String {
        let subject = "Lyrics for \(lyricsPath)"
        switch warning {
        case let .linesDroppedBeyondCap(dropped):
            return "\(subject): \(dropped) timed line"
                + (dropped == 1 ? "" : "s") + " dropped — the device shows"
                + " at most \(DenPodLyrics.maxLines)."
        case let .linesTruncated(count):
            return "\(subject): \(count) long line"
                + (count == 1 ? "" : "s") + " shortened to fit the device."
        case let .scratchLimitReached(droppedLines):
            return "\(subject): the last \(droppedLines) timed line"
                + (droppedLines == 1 ? "" : "s") + " dropped — the device"
                + " reads at most \(DenPodLyrics.maxScratchBytes) bytes of"
                + " lyrics."
        case .noTimedLines:
            return "\(subject): no timed lines to show, so none were sent."
        case let .offsetApplied(milliseconds):
            return "\(subject): its [offset:\(milliseconds)] was applied to"
                + " every timestamp, because the device ignores the tag."
        case let .timestampsClamped(count):
            return "\(subject): \(count) timestamp"
                + (count == 1 ? "" : "s") + " clamped to the range the device"
                + " can show."
        case .nonUTF8DecodedAsLatin1:
            return "\(subject): the source was not UTF-8 and was read as"
                + " Latin-1."
        }
    }
}

/// Lyrics: the device's caps, the normaliser that respects them out loud, the
/// sidecar beside a track and device path, and the embedded tag inside one.
public enum DenPodLyrics {

    /// `DEN_LIBRARY_LYRIC_LINES_MAX`.
    public static let maxLines = 96

    /// `DEN_LIBRARY_LYRIC_LINE_BYTES`, NUL included: 95 bytes of text survive.
    public static let maxLineBytes = 96
    public static let maxTextBytesPerLine = maxLineBytes - 1

    /// `DEN_LIBRARY_LRC_SCRATCH_BYTES`.
    public static let maxScratchBytes = 8192

    /// The most an embedded-lyrics scan may map, in bytes (1 GiB). This cap
    /// is deliberately far above the 1 MiB a `.lrc` sidecar read allows: the
    /// scan reads an audio *container*, whose embedded tag can sit anywhere
    /// in the file — an ID3v2 tag carrying cover art runs to megabytes, a
    /// FLAC `PICTURE` block likewise, and an MP4 `moov` atom can sit at the
    /// tail — and the read is mapped rather than copied, so resident memory
    /// stays small. The cap exists to refuse a corrupt or hostile size
    /// BEFORE anything is mapped (C1), not to second-guess legitimate
    /// tracks; a file past it simply answers no embedded lyrics, and the
    /// sidecar path is unaffected.
    public static let maximumEmbeddedScanBytes = 1_073_741_824

    // MARK: - paths

    /// The device path of a track's lyrics: the track's path with `.lrc` for
    /// its extension, or appended when the file name has none. This is
    /// `den_library_bridge_load_lrc`'s own derivation — the last dot after the
    /// last slash — so the file written here is the file the device opens.
    ///
    /// The firmware stores the slash as `i + 1` and truncates at the last dot
    /// only when `last_dot > last_slash`, so a dot counts as the extension
    /// separator only when it lies strictly inside the last path component:
    /// a leading dot — `.song` — starts the name rather than an extension,
    /// and the sidecar is `.song.lrc`, never `.lrc`. A dot in a folder is not
    /// the file's extension either. (P1: the companion once derived
    /// `/Music/.lrc` for `/Music/.song` while the firmware derives
    /// `/Music/.song.lrc`, so the two sides opened different files.)
    public static func devicePath(forTrackPath trackPath: String) -> String {
        let componentStart = trackPath.lastIndex(of: "/")
            .map { trackPath.index(after: $0) } ?? trackPath.startIndex
        let stemEnd: String.Index
        if let dot = trackPath[componentStart...].lastIndex(of: "."),
           dot != componentStart {
            stemEnd = dot
        } else {
            stemEnd = trackPath.endIndex
        }
        return String(trackPath[..<stemEnd]) + ".lrc"
    }

    /// The sidecar beside an audio file on the Mac: the same directory and
    /// file name, `.lrc` for the audio extension. The extension match is
    /// case-insensitive (`Song.LRC` is a sidecar people actually write), and
    /// an exact `.lrc` wins over a recased one when a directory somehow holds
    /// both.
    ///
    /// A symlink is never vended (C1): the read that follows this lookup must
    /// not be led through a link, so a candidate whose own directory entry is
    /// a symbolic link — dangling or not — is skipped rather than returned.
    /// The check is `attributesOfItem`, which lstats the final component
    /// instead of following it.
    public static func sidecarURL(forAudioURL audioURL: URL,
                                  fileManager: FileManager = .default) -> URL? {
        let directory = audioURL.deletingLastPathComponent()
        let stem = audioURL.deletingPathExtension().lastPathComponent
        guard !stem.isEmpty,
              let names = try? fileManager.contentsOfDirectory(atPath: directory.path)
        else { return nil }

        var recased: String?
        for name in names.sorted() {
            let url = directory.appendingPathComponent(name)
            guard url.deletingPathExtension().lastPathComponent == stem,
                  url.pathExtension.lowercased() == "lrc" else { continue }
            if let attributes = try? fileManager.attributesOfItem(atPath: url.path),
               (attributes[.type] as? FileAttributeType) == .typeSymbolicLink {
                continue
            }
            if url.pathExtension == "lrc" { return url }
            if recased == nil { recased = name }
        }
        return recased.map { directory.appendingPathComponent($0) }
    }

    // MARK: - companion-side timed-line parsing (no device caps)

    /// Parse timed lines from LRC data for Companion search and display.
    /// Unlike `prepare(data:)`, this does NOT truncate to the device's
    /// 96-line cap, 95-byte line cap, or 8192-byte scratch cap — the
    /// Companion covers the whole song. The `[offset:]` tag is applied.
    public static func parseTimedLines(from data: Data) -> [LyricsLine] {
        var bytes = data
        if bytes.count >= 3, bytes[bytes.startIndex] == 0xEF,
           bytes[bytes.startIndex + 1] == 0xBB,
           bytes[bytes.startIndex + 2] == 0xBF {
            bytes = bytes.subdata(in: (bytes.startIndex + 3)..<bytes.endIndex)
        }
        if let utf8 = String(data: bytes, encoding: .utf8) {
            return parseTimedLines(from: utf8)
        }
        let latin1 = String(data: bytes, encoding: .isoLatin1)
            ?? String(decoding: bytes, as: UTF8.self)
        return parseTimedLines(from: latin1)
    }

    /// Parse timed lines from LRC text for Companion search and display.
    /// Returns every timed line sorted by timestamp (stable for equal
    /// stamps), with `[offset:]` applied. No device caps are applied.
    public static func parseTimedLines(from text: String) -> [LyricsLine] {
        var offsetMilliseconds = 0
        var sawOffset = false
        var entries: [LyricsLine] = []

        for rawLine in text.components(separatedBy: CharacterSet(charactersIn: "\r\n")) {
            if rawLine.isEmpty { continue }

            if !sawOffset, let offset = lrcOffset(in: rawLine) {
                offsetMilliseconds = offset
                sawOffset = true
                continue
            }

            var rest = rawLine[...]
            var times: [UInt32] = []
            while times.count < 4,
                  let (milliseconds, _, after) = lrcTag(at: rest)
            {
                times.append(milliseconds)
                rest = after
            }
            guard !times.isEmpty else { continue }

            let trimmed = rest.trimmingCharacters(
                in: CharacterSet(charactersIn: " \t"))
            guard !trimmed.isEmpty else { continue }
            for time in times {
                entries.append(LyricsLine(timeMilliseconds: time, text: trimmed))
            }
        }

        guard !entries.isEmpty else { return [] }

        // Apply the offset with the same saturating-then-clamping arithmetic
        // `prepare(text:)` uses, so a Companion timestamp always matches what
        // the device would show for the same source.
        let shifted = entries.map { line -> LyricsLine in
            let (sum, overflowed) = Int64(line.timeMilliseconds)
                .addingReportingOverflow(Int64(offsetMilliseconds))
            let saturated = overflowed
                ? (offsetMilliseconds > 0 ? Int64.max : Int64.min)
                : sum
            let clamped = UInt32(clamping: max(saturated, 0))
            return LyricsLine(timeMilliseconds: clamped, text: line.text)
        }
        return shifted.enumerated().sorted { lhs, rhs in
            if lhs.element.timeMilliseconds != rhs.element.timeMilliseconds {
                return lhs.element.timeMilliseconds < rhs.element.timeMilliseconds
            }
            return lhs.offset < rhs.offset
        }.map { $0.element }
    }

    /// Format a millisecond timestamp as `m:ss` (e.g. 84_000 -> "1:24").
    public static func formatTimestamp(_ milliseconds: UInt32) -> String {
        let totalSeconds = milliseconds / 1_000
        let minutes = totalSeconds / 60
        let seconds = totalSeconds % 60
        return "\(minutes):\(String(format: "%02d", seconds))"
    }

    // MARK: - normalising

    /// Normalise sidecar bytes: strip a BOM, decode, then `prepare(text:)`.
    /// Bytes that are not UTF-8 are read as ISO Latin-1 — every byte value
    /// survives as a character — and the reinterpretation is a warning, never
    /// a silent rewrite.
    public static func prepare(data: Data) -> LyricsPreparation {
        var warnings: [LyricsWarning] = []
        var bytes = data
        if bytes.count >= 3, bytes[bytes.startIndex] == 0xEF,
           bytes[bytes.startIndex + 1] == 0xBB,
           bytes[bytes.startIndex + 2] == 0xBF {
            bytes = bytes.subdata(
                in: (bytes.startIndex + 3)..<bytes.endIndex)
        }

        if let utf8 = String(data: bytes, encoding: .utf8) {
            return prepare(text: utf8, prefixWarnings: warnings)
        }
        // Not UTF-8: read as ISO Latin-1, the encoding that keeps every byte
        // value as a character, and say so. (`String(decoding:as:)` would
        // silently repair the bad bytes into replacement characters instead.)
        let latin1 = String(data: bytes, encoding: .isoLatin1)
            ?? String(decoding: bytes, as: UTF8.self)
        warnings.append(.nonUTF8DecodedAsLatin1)
        return prepare(text: latin1, prefixWarnings: warnings)
    }

    /// Normalise lyric text — a sidecar's contents, or an embedded tag's —
    /// into the bytes the device will show, inside every cap it carries.
    ///
    /// The parse mirrors the firmware's (`lb_parse_lrc_tag`): up to four
    /// `[minutes:seconds(.fraction)?]` tags a line, digits only, a fraction
    /// of more than three digits worth zero, only the first six digits of a
    /// number counted. What the firmware drops silently — lines past the cap
    /// in file order, a seventh tag's text, an `[offset:]` — this function
    /// either reproduces by name above or folds into the normalised output,
    /// so what the device shows is what this preparation says it shows.
    public static func prepare(text: String) -> LyricsPreparation {
        prepare(text: text, prefixWarnings: [])
    }

    private static func prepare(text: String,
                                prefixWarnings: [LyricsWarning])
        -> LyricsPreparation
    {
        var warnings = prefixWarnings
        var offsetMilliseconds = 0
        var sawOffset = false
        var entries: [LyricsLine] = []
        var clampedTimestamps = 0

        for rawLine in text.components(separatedBy: CharacterSet(charactersIn: "\r\n")) {
            if rawLine.isEmpty { continue }

            // `[offset:±ms]` is a line of its own in the wild and the one tag
            // the device cannot read. The first one wins; later ones are
            // another tagger arguing with the first, and the device would
            // ignore both, so neither is allowed to move the words twice.
            if !sawOffset, let offset = lrcOffset(in: rawLine) {
                offsetMilliseconds = offset
                sawOffset = true
                continue
            }

            var rest = rawLine[...]
            var times: [(milliseconds: UInt32, clamped: Bool)] = []
            while times.count < 4,
                  let (milliseconds, clamped, after) = lrcTag(at: rest)
            {
                times.append((milliseconds, clamped))
                rest = after
            }
            guard !times.isEmpty else { continue }

            let trimmed = rest.trimmingCharacters(
                in: CharacterSet(charactersIn: " \t"))
            guard !trimmed.isEmpty else { continue }
            for time in times {
                if time.clamped { clampedTimestamps += 1 }
                entries.append(LyricsLine(timeMilliseconds: time.milliseconds,
                                          text: trimmed))
            }
        }

        if sawOffset, offsetMilliseconds != 0 {
            warnings.append(.offsetApplied(milliseconds: offsetMilliseconds))
        }
        if entries.isEmpty {
            warnings.append(.noTimedLines)
            return LyricsPreparation(normalizedData: nil, warnings: warnings)
        }

        // Earliest first, and equal stamps keep their original file order —
        // the device keeps the file's order among equals, and repeating a
        // line at one stamp is a chorus written twice, not a mistake to
        // deduplicate. Swift's `sorted(by:)` is not stable, so the tie is
        // broken by the original offset explicitly: which lines survive the
        // 96-line cap must not depend on the sort implementation's mood.
        //
        // The offset sum is computed with overflow reported, never trapping:
        // a huge `[offset:…]` saturates instead of crashing, and the result is
        // clamped into the device's range (the same clamp at zero the offset
        // has always had, now counted when it bites).
        let shifted = entries.map { line -> LyricsLine in
            let (sum, overflowed) = Int64(line.timeMilliseconds)
                .addingReportingOverflow(Int64(offsetMilliseconds))
            let saturated = overflowed
                ? (offsetMilliseconds > 0 ? Int64.max : Int64.min)
                : sum
            let clamped = UInt32(clamping: max(saturated, 0))
            if Int64(clamped) != saturated { clampedTimestamps += 1 }
            return LyricsLine(timeMilliseconds: clamped, text: line.text)
        }
        let sorted = shifted.enumerated().sorted { lhs, rhs in
            if lhs.element.timeMilliseconds != rhs.element.timeMilliseconds {
                return lhs.element.timeMilliseconds < rhs.element.timeMilliseconds
            }
            return lhs.offset < rhs.offset
        }.map { $0.element }
        if clampedTimestamps > 0 {
            warnings.append(.timestampsClamped(count: clampedTimestamps))
        }

        var kept = sorted
        if kept.count > maxLines {
            warnings.append(.linesDroppedBeyondCap(
                dropped: kept.count - maxLines))
            kept = Array(kept.prefix(maxLines))
        }

        var truncatedCount = 0
        var output = Data()
        var droppedByScratch = 0
        for (index, line) in kept.enumerated() {
            var text = line.text
            if text.utf8.count > maxTextBytesPerLine {
                text = truncatedToByteLimit(text, limit: maxTextBytesPerLine)
                truncatedCount += 1
            }
            let serialised = Data(lrcLine(timeMilliseconds: line.timeMilliseconds,
                                          text: text).utf8)
            guard output.count + serialised.count <= maxScratchBytes else {
                droppedByScratch = kept.count - index
                break
            }
            output.append(serialised)
        }
        if truncatedCount > 0 {
            warnings.append(.linesTruncated(count: truncatedCount))
        }
        if droppedByScratch > 0 {
            warnings.append(.scratchLimitReached(droppedLines: droppedByScratch))
            if kept.count - droppedByScratch == 0 {
                // Unreachable while one serialised line fits the scratch —
                // a tag plus 95 bytes is at most 107 bytes against 8 KiB —
                // but a cap is a promise: if it ever could, the supply is
                // empty and the warning above is the reason, said out loud.
                warnings.append(.noTimedLines)
                return LyricsPreparation(normalizedData: nil, warnings: warnings)
            }
        }
        return LyricsPreparation(normalizedData: output, warnings: warnings)
    }

    /// One normalised line: `[mm:ss.mmm]text\n`, the millisecond form the
    /// firmware reads exactly (a shorter fraction would rescale, and more
    /// than three digits would read as zero — both silent changes of the
    /// timestamp this normaliser just promised to keep).
    private static func lrcLine(timeMilliseconds: UInt32, text: String) -> String {
        let minutes = timeMilliseconds / 60_000
        let seconds = (timeMilliseconds / 1_000) % 60
        let milliseconds = timeMilliseconds % 1_000
        func pad(_ value: UInt32, _ width: Int) -> String {
            let digits = String(value)
            return digits.count >= width
                ? digits
                : String(repeating: "0", count: width - digits.count) + digits
        }
        return "[\(pad(minutes, 2)):\(pad(seconds, 2)).\(pad(milliseconds, 3))]"
            + text + "\n"
    }

    /// The longest prefix of `text` fitting `limit` UTF-8 bytes, cut between
    /// characters. The firmware cuts between bytes and can split a character
    /// in half; the normalised file must not ask it to.
    private static func truncatedToByteLimit(_ text: String,
                                             limit: Int) -> String {
        var result = ""
        var used = 0
        for character in text {
            let width = character.utf8.count
            if used + width > limit { break }
            result.append(character)
            used += width
        }
        return result
    }

    /// One `[minutes:seconds(.frac)?]` tag at the head of `line`, the way
    /// `lb_parse_lrc_tag` reads it: digits for both fields, `.` or `:` before
    /// a fraction whose digits are required once the separator is written.
    /// Returns the milliseconds and the remainder after `]`, or nil when the
    /// head is not a time tag — metadata like `[ti:…]` lands here, as it
    /// does on the device.
    private static func lrcTag(at line: Substring)
        -> (milliseconds: UInt32, clamped: Bool, after: Substring)?
    {
        var index = line.startIndex
        guard index < line.endIndex, line[index] == "[" else { return nil }
        index = line.index(after: index)

        guard let (minutes, afterMinutes) = digitRun(in: line, from: index)
        else { return nil }
        index = afterMinutes
        guard index < line.endIndex, line[index] == ":" else { return nil }
        index = line.index(after: index)

        guard let (seconds, afterSeconds) = digitRun(in: line, from: index)
        else { return nil }
        index = afterSeconds

        var fractionMilliseconds: UInt32 = 0
        if index < line.endIndex, line[index] == "." || line[index] == ":" {
            index = line.index(after: index)
            guard let (fraction, digits, afterFraction) = digitRunCounted(
                in: line, from: index) else { return nil }
            index = afterFraction
            switch digits {
            case 1: fractionMilliseconds = fraction * 100
            case 2: fractionMilliseconds = fraction * 10
            case 3: fractionMilliseconds = fraction
            default: fractionMilliseconds = 0
            }
        }

        guard index < line.endIndex, line[index] == "]" else { return nil }
        index = line.index(after: index)
        // The firmware computes this in wrapping `uint32_t`
        // (`((mins * 60u) + secs) * 1000u + frac_ms`), so the device would
        // silently wrap a huge stamp to the start of the song. The normaliser
        // computes the exact value in UInt64 and clamps to the device's range
        // instead: a line never moves before the second it was written at.
        // The clamp is reported, never silent.
        let exact = (UInt64(minutes) * 60 + UInt64(seconds)) * 1_000
            + UInt64(fractionMilliseconds)
        let clamped = exact > UInt64(UInt32.max)
        return (clamped ? UInt32.max : UInt32(exact), clamped, line[index...])
    }

    /// A run of ASCII digits the way `lb_parse_u32_digits` counts it: every
    /// digit advances the count, but only the first six are accumulated into
    /// the value. Mirrored so a seven-digit field means here what it means
    /// on the device, rather than a different, larger number.
    private static func digitRun(in line: Substring,
                                 from start: String.Index)
        -> (value: UInt32, after: String.Index)?
    {
        guard let (value, _, after) = digitRunCounted(in: line, from: start)
        else { return nil }
        return (value, after)
    }

    private static func digitRunCounted(in line: Substring,
                                        from start: String.Index)
        -> (value: UInt32, digits: Int, after: String.Index)?
    {
        var value: UInt32 = 0
        var digits = 0
        var index = start
        while index < line.endIndex, line[index].isASCII,
              line[index].wholeNumberValue != nil,
              line[index] >= "0", line[index] <= "9" {
            if digits < 6 {
                value = value * 10 + UInt32(line[index].wholeNumberValue!)
            }
            digits += 1
            index = line.index(after: index)
        }
        guard digits > 0 else { return nil }
        return (value, digits, index)
    }

    /// `[offset:±123]` at the head of a line, or nil. Spaces inside the
    /// brackets are tolerated the way taggers write them; a value with no
    /// digits is not an offset and the line is left to the ordinary parse.
    private static func lrcOffset(in line: String) -> Int? {
        let trimmed = line.trimmingCharacters(
            in: CharacterSet(charactersIn: " \t"))
        guard trimmed.hasPrefix("["), trimmed.hasSuffix("]") else { return nil }
        let inner = trimmed.dropFirst().dropLast()
            .trimmingCharacters(in: CharacterSet(charactersIn: " \t"))
        guard inner.hasPrefix("offset:") else { return nil }
        let valueText = inner.dropFirst("offset:".count)
            .trimmingCharacters(in: CharacterSet(charactersIn: " \t"))
        guard !valueText.isEmpty else { return nil }
        var sign = 1
        var digits = valueText[...]
        if digits.first == "-", digits.count > 1 {
            sign = -1
            digits = digits.dropFirst()
        } else if digits.first == "+", digits.count > 1 {
            digits = digits.dropFirst()
        }
        guard !digits.isEmpty,
              digits.allSatisfy({ $0 >= "0" && $0 <= "9" }),
              let value = Int(digits) else { return nil }
        return sign * value
    }

    // MARK: - embedded lyrics

    /// The lyrics a file carries inside itself, dispatching on the
    /// container's own signature — never on the extension, following
    /// `DenPodIndexWriter.numbers(in:)`'s rule. MP3 answers from its ID3v2
    /// `USLT` frame, FLAC from a `LYRICS`/`UNSYNCEDLYRICS` Vorbis comment,
    /// MP4 from its `©lyr` atom; anything else, and anything malformed,
    /// answers nil. The text is returned as written — timed or not — and
    /// `prepare(text:)` decides whether the device can show it.
    public static func embeddedLyrics(in data: Data) -> String? {
        let base = data.startIndex
        if data.count >= 10,
           data[base] == 0x49, data[base + 1] == 0x44, data[base + 2] == 0x33 {
            return id3Lyrics(in: data)
        }
        if data.count >= 4,
           data[base] == 0x66, data[base + 1] == 0x4C,
           data[base + 2] == 0x61, data[base + 3] == 0x43 {
            return flacLyrics(in: data)
        }
        if isMP4(data) {
            return mp4Lyrics(in: data, in: base..<data.endIndex, depth: 0)
        }
        return nil
    }

    /// The embedded lyrics of the file at `url`, mapped rather than copied —
    /// the tag lives at the front of the file and the parser walks offsets,
    /// so an album-sized FLAC costs no second copy of itself.
    ///
    /// The read is hardened (C1): a symlink target — dangling or not — a
    /// non-regular file, and a file past `maximumBytes` are all refused
    /// BEFORE anything is mapped, the size taken from the file's resource
    /// values rather than learned by reading. This overload has no mount
    /// concept, so it cannot verify a parent chain; a caller reading under a
    /// mounted volume should use the `relativeTo:` overload, which routes
    /// through `SafeMountPath` and refuses symlinked parent chains too.
    public static func embeddedLyrics(
        at url: URL,
        maximumBytes: Int = maximumEmbeddedScanBytes,
        fileManager: FileManager = .default
    ) -> String? {
        guard let verified = verifiedReadableFile(
            url, maximumBytes: maximumBytes, fileManager: fileManager)
        else { return nil }
        return mappedLyrics(in: verified, maximumBytes: maximumBytes)
    }

    /// The embedded lyrics of a file under a mounted volume, verified through
    /// `SafeMountPath` first (C2/CC7): the path must stay inside `mount`, no
    /// existing component between the mount and the file may be a symlink,
    /// and the file itself must not be one. The size cap is checked before
    /// the map, as in the plain overload. Returns nil on any refusal — the
    /// caller's fallback (a sidecar, or no lyrics) is unaffected.
    public static func embeddedLyrics(
        at url: URL,
        relativeTo mount: URL,
        maximumBytes: Int = maximumEmbeddedScanBytes,
        fileManager: FileManager = .default
    ) -> String? {
        guard let contained = try? SafeMountPath.verifiedFileURL(
            url, relativeTo: mount, fileManager: fileManager),
              let verified = verifiedReadableFile(
                  contained, maximumBytes: maximumBytes,
                  fileManager: fileManager)
        else { return nil }
        return mappedLyrics(in: verified, maximumBytes: maximumBytes)
    }

    /// Map a verified file and parse its embedded lyrics, refusing the read
    /// when the mapping itself comes back larger than the cap (a file that
    /// grew between the size check and the map).
    private static func mappedLyrics(in verified: URL,
                                     maximumBytes: Int) -> String? {
        guard let data = try? Data(contentsOf: verified, options: .mappedIfSafe),
              data.count <= maximumBytes
        else { return nil }
        return embeddedLyrics(in: data)
    }

    /// Refuse a symlink target, a non-regular file, and a file past the cap —
    /// all before any bytes are read (C1). The symlink check lstats the final
    /// component (`attributesOfItem` does not follow it, so a dangling link is
    /// caught too) and is repeated through resource values; the size comes
    /// from resource values, never from reading the file. Returns the
    /// standardized URL to read.
    private static func verifiedReadableFile(
        _ url: URL,
        maximumBytes: Int,
        fileManager: FileManager
    ) -> URL? {
        let standardized = url.standardizedFileURL
        if let attributes = try? fileManager.attributesOfItem(
            atPath: standardized.path),
           (attributes[.type] as? FileAttributeType) == .typeSymbolicLink {
            return nil
        }
        guard let values = try? standardized.resourceValues(forKeys: [
            .isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey
        ]),
              values.isRegularFile == true,
              values.isSymbolicLink != true
        else { return nil }
        if let size = values.fileSize {
            guard size >= 0, size <= maximumBytes else { return nil }
        }
        return standardized
    }

    /// `USLT` from an ID3v2 tag (v2.2's `ULT`): an encoding byte, a
    /// three-letter language, a terminated descriptor, then the text in the
    /// declared encoding. The first frame carrying text wins; a descriptor
    /// that never terminates is a malformed tag, not a guess.
    private static func id3Lyrics(in data: Data) -> String? {
        guard data.count >= 10 else { return nil }
        let base = data.startIndex
        let major = Int(data[base + 3])
        let flags = data[base + 5]
        // The tag-header size is syncsafe in every ID3v2 version, v2.2
        // included: the v2.2.0 header writes it as `4 * %0xxxxxxx` (seven
        // bits a byte), and the repository's own readers agree —
        // `MP3SeekTableBuilder.id3v2TagTotalSize` and the firmware's
        // `rg_id3_tag_size` (`den_audio_rg.c`) both decode it as syncsafe
        // with no version check. Only the FRAME sizes depend on the version
        // (24-bit plain big-endian in v2.2, plain big-endian in v2.3,
        // syncsafe in v2.4; decoded at the frame sites below). Reading the
        // header as plain big-endian overestimates the size whenever the tag
        // is 128 bytes or longer (the big-endian reading of syncsafe bytes is
        // never smaller), pushing `end` past the declared tag so the frame
        // walk can accept a fake frame in the audio bytes that follow (AE2).
        let declared = syncsafe(data, at: base + 6)
        let end = min(data.endIndex, base + 10 + declared)
        var cursor = base + 10

        if flags & 0x40 != 0 {
            if major == 4 {
                guard cursor + 4 <= end else { return nil }
                cursor += syncsafe(data, at: cursor)
            } else {
                guard cursor + 4 <= end else { return nil }
                let size = Int(be32(data, at: cursor)) + 4
                guard size >= 4, cursor + size <= end else { return nil }
                cursor += size
            }
        }

        let headerBytes = major == 2 ? 6 : 10
        let lyricsID = major == 2 ? "ULT" : "USLT"

        while cursor + headerBytes <= end {
            let idLength = major == 2 ? 3 : 4
            let id = fourcc(data, at: cursor, length: idLength)
            if id.isEmpty { break }

            let size: Int
            if major == 2 {
                size = Int(be24(data, at: cursor + 3))
            } else if major == 4 {
                size = syncsafe(data, at: cursor + 4)
            } else {
                size = Int(be32(data, at: cursor + 4))
            }
            guard size >= 0 else { break }
            let payloadStart = cursor + headerBytes
            guard payloadStart + size <= end else { break }
            let payload = payloadStart..<(payloadStart + size)

            if id == lyricsID,
               let text = usltText(data[payload]), !text.isEmpty {
                return text
            }
            cursor = payloadStart + size
        }
        return nil
    }

    /// A `USLT` body: one encoding byte, three language bytes, the
    /// descriptor up to its terminator (a NUL, or a double NUL aligned for
    /// the UTF-16 encodings), then the lyric text in that encoding.
    private static func usltText(_ bytes: Data) -> String? {
        guard bytes.count >= 5 else { return nil }
        let encoding = bytes[bytes.startIndex]
        let body = bytes.subdata(
            in: (bytes.startIndex + 4)..<bytes.endIndex)
        let textBytes: Data
        switch encoding {
        case 0, 3:
            guard let terminator = body.firstIndex(of: 0) else { return nil }
            textBytes = body.subdata(
                in: body.index(after: terminator)..<body.endIndex)
        case 1, 2:
            var split: Data.Index?
            var index = body.startIndex
            while index + 1 < body.endIndex {
                if body[index] == 0, body[body.index(after: index)] == 0 {
                    split = body.index(index, offsetBy: 2)
                    break
                }
                index = body.index(index, offsetBy: 2)
            }
            guard let split else { return nil }
            textBytes = body.subdata(in: split..<body.endIndex)
        default:
            return nil
        }

        let decoded: String?
        switch encoding {
        case 0: decoded = String(data: textBytes, encoding: .isoLatin1)
        case 1: decoded = String(data: textBytes, encoding: .utf16)
        case 2: decoded = String(data: textBytes, encoding: .utf16BigEndian)
        case 3: decoded = String(data: textBytes, encoding: .utf8)
        default: decoded = nil
        }
        guard let decoded else { return nil }
        let text = decoded.trimmingCharacters(in: .whitespacesAndNewlines)
        return text.isEmpty ? nil : text
    }

    /// `LYRICS` (or `UNSYNCEDLYRICS`) from FLAC's `VORBIS_COMMENT` block.
    /// Keys compare upper-cased, as the comment spec writes them and as
    /// `DenPodIndexWriter` already reads the same block.
    private static func flacLyrics(in data: Data) -> String? {
        var cursor = data.startIndex + 4
        while cursor + 4 <= data.endIndex {
            let header = data[cursor]
            let isLast = header & 0x80 != 0
            let type = header & 0x7F
            let length = Int(be24(data, at: cursor + 1))
            let start = cursor + 4
            guard start + length <= data.endIndex else { break }
            if type == 4 {
                return vorbisLyrics(in: data, in: start..<(start + length))
            }
            if isLast { break }
            cursor = start + length
        }
        return nil
    }

    private static func vorbisLyrics(in data: Data,
                                     in range: Range<Int>) -> String? {
        var cursor = range.lowerBound
        guard cursor + 4 <= range.upperBound else { return nil }
        let vendorLength = Int(le32(data, at: cursor))
        cursor += 4 + vendorLength
        guard cursor + 4 <= range.upperBound else { return nil }
        let count = Int(le32(data, at: cursor))
        cursor += 4

        for _ in 0..<min(count, 4096) {
            guard cursor + 4 <= range.upperBound else { break }
            let length = Int(le32(data, at: cursor))
            cursor += 4
            guard length >= 0, cursor + length <= range.upperBound else { break }
            let entry = String(decoding: data[cursor..<(cursor + length)],
                               as: UTF8.self)
            cursor += length

            guard let separator = entry.firstIndex(of: "=") else { continue }
            let key = entry[..<separator].uppercased()
            guard key == "LYRICS" || key == "UNSYNCEDLYRICS" else { continue }
            let value = String(entry[entry.index(after: separator)...])
                .trimmingCharacters(in: .whitespacesAndNewlines)
            if !value.isEmpty { return value }
        }
        return nil
    }

    /// `©lyr` from the `moov/udta/meta/ilst` walk, its `data` child's bytes
    /// read as UTF-8 text. An atom whose type bytes are not `©lyr`, or a
    /// `data` child too short to carry its type and locale, is skipped.
    private static func mp4Lyrics(in data: Data, in range: Range<Int>,
                                  depth: Int) -> String? {
        guard depth < 16,
              range.lowerBound >= data.startIndex,
              range.upperBound <= data.endIndex else { return nil }
        var cursor = range.lowerBound

        while cursor + 8 <= range.upperBound {
            let size32 = be32(data, at: cursor)
            let type = fourccBytes(data, at: cursor + 4, length: 4)
            var header = 8
            var size = Int(size32)
            if size32 == 1 {
                guard cursor + 16 <= range.upperBound else { break }
                let large = be64(data, at: cursor + 8)
                guard large <= UInt64(Int.max) else { break }
                size = Int(large)
                header = 16
            } else if size32 == 0 {
                size = range.upperBound - cursor
            }
            guard size >= header, size <= range.upperBound - cursor else { break }
            let payload = (cursor + header)..<(cursor + size)

            if type == [0xA9, 0x6C, 0x79, 0x72] {
                if let text = mp4DataText(data, in: payload), !text.isEmpty {
                    return text
                }
            } else if type == Array("moov".utf8) || type == Array("udta".utf8)
                || type == Array("ilst".utf8) {
                if let found = mp4Lyrics(in: data, in: payload,
                                         depth: depth + 1) {
                    return found
                }
            } else if type == Array("meta".utf8) {
                let children = payload.count > 4
                    ? (payload.lowerBound + 4)..<payload.upperBound : payload
                if let found = mp4Lyrics(in: data, in: children,
                                         depth: depth + 1) {
                    return found
                }
            }
            cursor += size
        }
        return nil
    }

    private static func mp4DataText(_ data: Data,
                                    in payload: Range<Int>) -> String? {
        var cursor = payload.lowerBound
        while cursor + 8 <= payload.upperBound {
            let size = Int(be32(data, at: cursor))
            let type = fourcc(data, at: cursor + 4, length: 4)
            guard size >= 8, cursor + size <= payload.upperBound else { break }
            if type == "data" {
                guard size >= 16 else { return nil }
                let body = (cursor + 16)..<(cursor + size)
                let text = String(decoding: data[body], as: UTF8.self)
                    .trimmingCharacters(in: .whitespacesAndNewlines)
                return text.isEmpty ? nil : text
            }
            cursor += size
        }
        return nil
    }

    // MARK: - small readers, the same shapes DenPodIndexWriter walks with

    private static func isMP4(_ data: Data) -> Bool {
        guard data.count >= 8 else { return false }
        let type = fourcc(data, at: data.startIndex + 4, length: 4)
        return ["ftyp", "moov", "mdat", "free", "wide", "skip", "pnot"]
            .contains(type)
    }

    private static func fourcc(_ data: Data, at offset: Int,
                               length: Int) -> String {
        let bytes = fourccBytes(data, at: offset, length: length)
        guard bytes.count == length else { return "" }
        return String(decoding: bytes, as: UTF8.self)
    }

    private static func fourccBytes(_ data: Data, at offset: Int,
                                    length: Int) -> [UInt8] {
        guard offset >= data.startIndex, offset + length <= data.endIndex
        else { return [] }
        return Array(data[offset..<(offset + length)])
    }

    private static func be16(_ data: Data, at offset: Int) -> UInt16 {
        guard offset + 2 <= data.endIndex else { return 0 }
        return UInt16(data[offset]) << 8 | UInt16(data[offset + 1])
    }

    private static func be24(_ data: Data, at offset: Int) -> UInt32 {
        guard offset + 3 <= data.endIndex else { return 0 }
        return UInt32(data[offset]) << 16 | UInt32(data[offset + 1]) << 8
            | UInt32(data[offset + 2])
    }

    private static func be32(_ data: Data, at offset: Int) -> UInt32 {
        guard offset + 4 <= data.endIndex else { return 0 }
        return UInt32(be16(data, at: offset)) << 16 | UInt32(be16(data, at: offset + 2))
    }

    private static func be64(_ data: Data, at offset: Int) -> UInt64 {
        guard offset + 8 <= data.endIndex else { return 0 }
        var value: UInt64 = 0
        for index in 0..<8 { value = value << 8 | UInt64(data[offset + index]) }
        return value
    }

    private static func le32(_ data: Data, at offset: Int) -> UInt32 {
        guard offset + 4 <= data.endIndex else { return 0 }
        return UInt32(data[offset])
            | UInt32(data[offset + 1]) << 8
            | UInt32(data[offset + 2]) << 16
            | UInt32(data[offset + 3]) << 24
    }

    private static func syncsafe(_ data: Data, at offset: Int) -> Int {
        guard offset + 4 <= data.endIndex else { return 0 }
        var value = 0
        for index in 0..<4 { value = value << 7 | Int(data[offset + index] & 0x7F) }
        return value
    }
}
