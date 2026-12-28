// DenPod companion — library text search over the local index.
//
// §7.1 puts decisions on the Mac and §4.6/§4.11 keep search off the device:
// the device has no search row and the letter ladder carries it there. This
// file is the Mac half of that split — a pure matcher over strings the
// companion already holds (track title/artist/album and the display
// filename). It reads no files, touches no network and stages nothing:
// filtering a browser row can only narrow what a person sees, and the sync
// path (§7.4/§7.7) still starts exclusively from the sync control.
//
// Scale (§3.9, 200k+ tracks) is why matching is split in two. Callers build
// one folded haystack per track (`haystack(...)`) when facts load, so a
// keystroke costs one `contains` per query token per already-folded string —
// no case/diacritic folding is repeated on every keystroke. The query side
// folds once per debounced text change in the view.

import Foundation

public enum LibrarySearch {

    /// Case- and diacritic-insensitive folding, so "beyonce" finds "Beyoncé"
    /// and "UNKNOWN" finds "Unknown". Whitespace runs collapse to one space
    /// and the ends are trimmed; the separator below is not whitespace, so
    /// folded fields cannot fuse into a token that was never typed.
    ///
    /// Control characters are stripped (C6): a folded field must never
    /// contain `fieldSeparator` itself, or metadata like an artist
    /// "a\u{1F}b" could collide with a different artist/title split of the
    /// same joined key (in `LinerNoteSubject.storageKey`) or let a query
    /// token span a field boundary. Stripping — not replacing — keeps the
    /// output byte-identical for every string that carries no control
    /// characters, so existing storage keys and haystacks are stable; only
    /// the previously ambiguous inputs change.
    public static func folded(_ text: String) -> String {
        let lowered = text
            .folding(options: [.caseInsensitive, .diacriticInsensitive],
                     locale: Locale(identifier: "en_US"))
        let collapsed = lowered
            .split(whereSeparator: { $0.isWhitespace })
            .joined(separator: " ")
        guard collapsed.unicodeScalars.contains(where: {
            CharacterSet.controlCharacters.contains($0)
        }) else {
            return collapsed
        }
        var stripped = String()
        stripped.reserveCapacity(collapsed.count)
        for scalar in collapsed.unicodeScalars {
            if !CharacterSet.controlCharacters.contains(scalar) {
                stripped.unicodeScalars.append(scalar)
            }
        }
        return stripped
    }

    /// The separator between folded fields inside one haystack. A control
    /// character, never typed into a search field, and not whitespace — so
    /// `tokens(_:)` of a query can never match across a field boundary by
    /// accident of the join.
    public static let fieldSeparator = "\u{1F}"

    /// One track's searchable text: every field a person might type, folded
    /// once and joined. Empty fields contribute nothing. The optional
    /// `lyrics` field carries the track's timed-lyric text (already joined
    /// by `lyricSearchText(from:)`), so a lyric phrase finds its song.
    public static func haystack(title: String?, artist: String?,
                                album: String?, filename: String?,
                                lyrics: String? = nil) -> String {
        [title, artist, album, filename, lyrics]
            .compactMap { $0.flatMap { folded($0).isEmpty ? nil : folded($0) } }
            .joined(separator: fieldSeparator)
    }

    /// Join timed lyric lines into one searchable string, line texts
    /// separated by spaces so a phrase spanning a line break still matches.
    public static func lyricSearchText(from lines: [LyricsLine]) -> String {
        lines.map(\.text)
            .filter { !$0.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty }
            .joined(separator: " ")
    }

    /// The first timed line matching every query token, or nil when the
    /// query is blank or no line matches. Each individual line is checked
    /// first so a single-line phrase returns its exact timestamp; only when
    /// no single line matches are adjacent lines tried as a contiguous
    /// phrase, so a line break inside a sentence still finds the song
    /// without matching unrelated words that happen to share a pair.
    public static func matchingLyricLine(query: String,
                                         in lines: [LyricsLine]) -> LyricsLine? {
        let queryTokens = tokens(query)
        guard !queryTokens.isEmpty, !lines.isEmpty else { return nil }

        // Single lines first: the exact timestamp for a phrase that lives
        // on one line.
        for line in lines {
            let haystack = folded(line.text)
            if queryTokens.allSatisfy({ haystack.contains($0) }) {
                return line
            }
        }

        // Adjacent pairs: a phrase the songwriter split across two lines.
        // The folded query must appear as a contiguous substring of the
        // combined text — tokens scattered across both lines do not match.
        let foldedQuery = folded(query)
        if lines.count >= 2, !foldedQuery.isEmpty {
            for index in 0..<(lines.count - 1) {
                let combined = folded(lines[index].text + " " + lines[index + 1].text)
                if combined.contains(foldedQuery) {
                    return lines[index]
                }
            }
        }

        return nil
    }

    /// The query's tokens: folded, split on whitespace. Empty for a blank
    /// query, which matches everything (the unfiltered browser).
    public static func tokens(_ query: String) -> [String] {
        folded(query)
            .split(separator: " ")
            .map(String.init)
    }

    /// True when every query token appears in `haystack`. `haystack` must
    /// already be folded (see `haystack(...)`); the query is folded here so
    /// callers with a one-off string need not fold twice. A token may match
    /// in any field, so "miles kind" finds artist Miles Davis on album Kind
    /// of Blue, while a token that appears nowhere refuses the row.
    public static func matches(query: String, haystack: String) -> Bool {
        let queryTokens = tokens(query)
        guard !queryTokens.isEmpty else { return true }
        return queryTokens.allSatisfy { haystack.contains($0) }
    }

    /// Convenience for a one-off set of fields: folds and joins them, then
    /// matches as above. The browser's per-track path uses pre-folded
    /// haystacks instead; this exists for short, cold strings.
    public static func matches(query: String, fields: [String]) -> Bool {
        matches(query: query, haystack: haystack(
            title: fields.first,
            artist: fields.dropFirst().first,
            album: fields.dropFirst(2).first,
            filename: fields.dropFirst(3).first))
    }
}
