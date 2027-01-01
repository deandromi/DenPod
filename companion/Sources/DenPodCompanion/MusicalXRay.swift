// DenPod companion — Musical X-Ray: who played what on each recording.
//
// A track's credits are stored in ordinary tags as free text with a dozen
// spellings: ID3v2.4's `TIPL`/`TMCL` alternating role/person list, Vorbis
// `PERFORMER=Name (instrument)` and `PRODUCER=Name` comments, and MusicBrainz
// relationship labels. This file normalises those spellings into one small
// role vocabulary and builds an in-memory index over the companion's local
// credit records. It reads no files and touches no network.

import Foundation

// MARK: - persistent store

/// Why a Musical X-Ray store operation refused to touch the file on disk.
public enum MusicalXRayStoreError: Error, Equatable, LocalizedError {
    /// The store file exists but could not be read at all.
    case unreadableFile(URL)
    /// The store file exists but is not valid credit-record JSON — including
    /// a zero-byte file. Writes are refused so recoverable bytes are never
    /// silently replaced by a list that reads as empty.
    case corruptFile(URL)

    public var errorDescription: String? {
        switch self {
        case .unreadableFile(let url):
            return "the Musical X-Ray store at \(url.path) exists but could not be read"
        case .corruptFile(let url):
            return "the Musical X-Ray store at \(url.path) is not valid JSON; " +
                "refusing to overwrite it"
        }
    }
}

/// The companion's permanent JSON store for Musical X-Ray credit records.
///
/// The file lives at
/// `~/Library/Application Support/DenPod/MusicalXRay/credits.json`
/// unless `baseURL` names another directory (tests always name one). Writes
/// are atomic and fail closed: a corrupt existing file is never silently
/// replaced.
public struct MusicalXRayStore: Sendable {
    public static let fileName = "credits.json"
    public static let directoryName = "MusicalXRay"

    public let baseURL: URL

    public var fileURL: URL {
        baseURL.appendingPathComponent(Self.fileName, isDirectory: false)
    }

    public init(baseURL: URL = MusicalXRayStore.defaultBaseURL()) {
        self.baseURL = baseURL
    }

    public static func defaultBaseURL() -> URL {
        let manager = FileManager.default
        let support = manager.urls(for: .applicationSupportDirectory,
                                   in: .userDomainMask).first
            ?? manager.homeDirectoryForCurrentUser
                .appendingPathComponent("Library/Application Support",
                                        isDirectory: true)
        return support
            .appendingPathComponent("DenPod", isDirectory: true)
            .appendingPathComponent(directoryName, isDirectory: true)
    }

    /// Every stored credit record in stored order. A missing, empty or
    /// unreadable file is an empty list. This safe load never throws; use
    /// `loadAllStrict()` when the caller must tell "no store yet" apart from
    /// "the store on disk is corrupt".
    public func loadAll() -> [TrackCreditsRecord] {
        guard let data = try? Data(contentsOf: fileURL), !data.isEmpty
        else { return [] }
        return (try? JSONDecoder().decode([TrackCreditsRecord].self, from: data))
            ?? []
    }

    /// Every stored credit record, or an explicit error when the file on disk
    /// exists but cannot be read or decoded. A missing file is an empty list;
    /// an existing file that is unreadable, zero-byte or not valid JSON throws
    /// `MusicalXRayStoreError` instead of reading as empty, so callers can
    /// refuse to overwrite recoverable bytes.
    public func loadAllStrict() throws -> [TrackCreditsRecord] {
        guard FileManager.default.fileExists(atPath: fileURL.path) else {
            return []
        }
        let data: Data
        do {
            data = try Data(contentsOf: fileURL)
        } catch {
            throw MusicalXRayStoreError.unreadableFile(fileURL)
        }
        guard !data.isEmpty else {
            throw MusicalXRayStoreError.corruptFile(fileURL)
        }
        do {
            return try JSONDecoder().decode([TrackCreditsRecord].self, from: data)
        } catch {
            throw MusicalXRayStoreError.corruptFile(fileURL)
        }
    }

    /// Replace the entire store with `records`, atomically.
    ///
    /// Throws `MusicalXRayStoreError.corruptFile` without writing when the
    /// existing store file cannot be decoded, so a corrupt `credits.json` is
    /// never silently replaced by a list holding only the new records.
    public func save(_ records: [TrackCreditsRecord]) throws {
        // Fail closed: verify the existing file decodes before overwriting.
        _ = try loadAllStrict()
        try FileManager.default.createDirectory(
            at: baseURL, withIntermediateDirectories: true)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        let data = try encoder.encode(records)
        try data.write(to: fileURL, options: .atomic)
    }
}

/// The roles a credit can carry after normalisation.
public enum CreditRole: String, CaseIterable, Codable, Hashable, Sendable {
    case vocals
    case backingVocals
    case guitar
    case bass
    case drums
    case keyboards
    case strings
    case brass
    case producer
    case engineer
    case mixing
    case mastering
    case composer
    case lyricist
    case other

    /// The label a person sees in the UI.
    public var displayName: String {
        switch self {
        case .vocals: return "Vocals"
        case .backingVocals: return "Backing Vocals"
        case .guitar: return "Guitar"
        case .bass: return "Bass"
        case .drums: return "Drums"
        case .keyboards: return "Keyboards"
        case .strings: return "Strings"
        case .brass: return "Brass"
        case .producer: return "Producer"
        case .engineer: return "Engineer"
        case .mixing: return "Mixing"
        case .mastering: return "Mastering"
        case .composer: return "Composer"
        case .lyricist: return "Lyricist"
        case .other: return "Other"
        }
    }

    /// Map a raw role label from ID3, Vorbis or MusicBrainz to a role.
    ///
    /// Matching is case- and diacritic-insensitive and uses whole words, so
    /// `"drummer"`, `"bassist"`, `"backing singer"` and `"produced by"` all
    /// land on their canonical role while `"organic"` does not become an
    /// organ player. When a label names several roles, the earliest named role
    /// wins; equal positions prefer the longer phrase and then the canonical
    /// order above.
    public static func parse(_ raw: String) -> CreditRole {
        let tokens = tokenize(raw)
        guard !tokens.isEmpty else { return .other }

        var best: (start: Int, length: Int, order: Int, role: CreditRole)?
        for (order, rule) in phraseRules.enumerated() {
            for phraseText in rule.phrases {
                let phrase = tokenize(phraseText)
                guard !phrase.isEmpty, phrase.count <= tokens.count else {
                    continue
                }
                guard let start = firstIndex(of: phrase, in: tokens) else {
                    continue
                }
                let candidate = (start: start, length: phrase.count,
                                 order: order, role: rule.role)
                if let current = best {
                    let better = start < current.start
                        || (start == current.start
                            && (phrase.count > current.length
                                || (phrase.count == current.length
                                    && order < current.order)))
                    if better { best = candidate }
                } else {
                    best = candidate
                }
            }
        }
        return best?.role ?? .other
    }

    private static func tokenize(_ raw: String) -> [String] {
        LibrarySearch.folded(raw).split(whereSeparator: {
            !($0.isLetter || $0.isNumber)
        }).map(String.init)
    }

    private static func firstIndex(of phrase: [String],
                                   in tokens: [String]) -> Int? {
        guard phrase.count <= tokens.count else { return nil }
        let last = tokens.count - phrase.count
        for start in 0...last {
            var matched = true
            for offset in 0..<phrase.count
            where tokens[start + offset] != phrase[offset] {
                matched = false
                break
            }
            if matched { return start }
        }
        return nil
    }

    private static let phraseRules: [(role: CreditRole, phrases: [String])] = [
        (.mastering, [
            "mastering", "mastered", "master", "mastering engineer",
            "mastered by", "mastering studio", "audio mastering"
        ]),
        (.mixing, [
            "mixing", "mixed", "mix", "mixer", "remix", "remixed",
            "remixer", "mixing engineer", "mix engineer", "mixed by",
            "remix engineer"
        ]),
        (.producer, [
            "producer", "producers", "produced", "production",
            "produced by", "co producer", "coproducer",
            "executive producer", "assistant producer"
        ]),
        (.engineer, [
            "engineer", "engineers", "engineered", "engineering",
            "engineer", "recording engineer", "audio engineer",
            "sound engineer", "recorded by", "recording",
            "tracking engineer", "assistant engineer"
        ]),
        (.backingVocals, [
            "backing vocals", "backing vocal", "backing singer",
            "backing singers", "background vocals", "background vocal",
            "backup vocals", "backup singer", "harmony vocals",
            "harmony vocal", "vocals background", "vocal background",
            "vocals backing", "bgv", "bvs", "bv", "choir",
            "chorus"
        ]),
        (.lyricist, [
            "lyricist", "lyricists", "lyrics", "lyric", "words by",
            "lyrics by", "libretto"
        ]),
        (.composer, [
            "composer", "composers", "composed", "composition",
            "composed by", "songwriter", "songwriters", "written by",
            "writer", "writers", "music by", "music composed",
            "music", "score"
        ]),
        (.vocals, [
            "vocals", "vocal", "vocalist", "vocalists", "singer",
            "singers", "lead vocals", "lead vocal", "lead singer",
            "voice", "feat", "featuring", "ft"
        ]),
        (.bass, [
            "bass", "basses", "bassist", "bassists",
            "bass guitar", "electric bass", "acoustic bass",
            "double bass", "upright bass", "string bass",
            "five string bass", "6 string bass", "bass synth",
            "synth bass"
        ]),
        (.drums, [
            "drums", "drum", "drummer", "drummers", "drum kit",
            "drumkit", "percussion", "percussionist",
            "percussionists", "drum programming", "drum machine",
            "trap drums", "brushes"
        ]),
        (.keyboards, [
            "keyboards", "keyboard", "keyboardist", "keyboardists",
            "keys", "piano", "pianist", "pianos", "organ",
            "organist", "synthesizer", "synthesizers", "synth",
            "synths", "synthesiser", "synthesisers",
            "electric piano", "rhodes", "clavinet", "harpsichord",
            "mellotron", "accordion", "wurlitzer"
        ]),
        (.strings, [
            "strings", "string", "string section", "string quartet",
            "string arrangements", "violin", "violinist", "violins",
            "viola", "violist", "cello", "cellist", "cellos",
            "harp", "harpist", "fiddle", "mandolin", "banjo",
            "ukulele", "orchestra", "orchestral", "orchestration"
        ]),
        (.brass, [
            "brass", "brass section", "horns", "horn",
            "french horn", "trumpet", "trumpets", "trumpeter",
            "trombone", "trombones", "trombonist", "tuba",
            "tuba player", "flugelhorn", "sax", "saxophone",
            "saxophones", "saxophonist", "saxophone solo"
        ]),
        (.guitar, [
            "guitar", "guitars", "guitarist", "guitarists",
            "electric guitar", "acoustic guitar", "rhythm guitar",
            "lead guitar", "slide guitar", "steel guitar",
            "lap steel", "pedal steel", "classical guitar",
            "12 string guitar", "guitar solo"
        ])
    ]
}

/// One person's contribution to a recording.
public struct TrackCredit: Equatable, Hashable, Codable, Sendable {
    public let person: String
    public let role: CreditRole
    public let detail: String?

    public init(person: String, role: CreditRole, detail: String? = nil) {
        self.person = person
        self.role = role
        self.detail = detail
    }
}

/// The credits for one recording, keyed to its index hash.
public struct TrackCreditsRecord: Equatable, Codable, Sendable {
    public let contentHashHex: String
    public let title: String
    public let artist: String
    public let album: String
    public let credits: [TrackCredit]

    public init(contentHashHex: String, title: String, artist: String,
                album: String, credits: [TrackCredit]) {
        self.contentHashHex = contentHashHex
        self.title = title
        self.artist = artist
        self.album = album
        self.credits = credits
    }
}

/// A searchable view over local credit records.
///
/// Records are keyed to their content hash: the distinct-recording counts in
/// `allPeople()` and `collaborators(forPerson:)` treat two records carrying
/// the same `contentHashHex` as one recording, so a duplicated record never
/// inflates a person's recording count.
public struct MusicalXRayIndex: Equatable, Sendable {
    public let records: [TrackCreditsRecord]

    public init(records: [TrackCreditsRecord]) {
        self.records = records
    }

    /// Every credited person, alphabetically by folded name, with the number
    /// of distinct recordings they appear on and their distinct roles.
    /// Recordings are distinct by content hash: two records carrying the same
    /// `contentHashHex` are the same recording and count once, however many
    /// times they appear in `records`.
    public func allPeople()
        -> [(person: String, recordingCount: Int, roles: [CreditRole])] {
        struct Entry {
            var person: String
            var recordingIdentities: Set<String>
            var roles: Set<CreditRole>
        }
        var byKey: [String: Entry] = [:]

        for (recordIndex, record) in records.enumerated() {
            let identity = Self.recordingIdentity(record, index: recordIndex)
            for credit in record.credits {
                let name = credit.person
                    .trimmingCharacters(in: .whitespacesAndNewlines)
                let key = LibrarySearch.folded(name)
                guard !key.isEmpty else { continue }
                var entry = byKey[key] ?? Entry(person: name,
                                                recordingIdentities: [],
                                                roles: [])
                if entry.person.isEmpty { entry.person = name }
                entry.recordingIdentities.insert(identity)
                entry.roles.insert(credit.role)
                byKey[key] = entry
            }
        }

        return byKey.keys.sorted().compactMap { key in
            guard let entry = byKey[key] else { return nil }
            let roles = entry.roles.sorted {
                let left = CreditRole.allCases.firstIndex(of: $0) ?? .max
                let right = CreditRole.allCases.firstIndex(of: $1) ?? .max
                return left < right
            }
            return (person: entry.person,
                    recordingCount: entry.recordingIdentities.count,
                    roles: roles)
        }
    }

    /// Every recording where `name` appears, optionally restricted to one role.
    /// Matching folds case and diacritics; input record order is preserved.
    public func recordings(forPerson name: String,
                           role: CreditRole? = nil) -> [TrackCreditsRecord] {
        let target = LibrarySearch.folded(name)
        guard !target.isEmpty else { return [] }
        return records.filter { record in
            record.credits.contains { credit in
                LibrarySearch.folded(credit.person) == target
                    && (role == nil || credit.role == role)
            }
        }
    }

    /// People who share at least one recording with `name`, ordered by most
    /// shared recordings first and then alphabetically by folded name. Shared
    /// recordings are distinct by content hash, so duplicate records for the
    /// same recording count once.
    public func collaborators(forPerson name: String)
        -> [(person: String, sharedRecordings: Int)] {
        let target = LibrarySearch.folded(name)
        guard !target.isEmpty else { return [] }

        struct Entry {
            var person: String
            var recordIdentities: Set<String>
        }
        var byKey: [String: Entry] = [:]

        for (recordIndex, record) in records.enumerated() {
            let hasTarget = record.credits.contains {
                LibrarySearch.folded($0.person) == target
            }
            guard hasTarget else { continue }
            let identity = Self.recordingIdentity(record, index: recordIndex)

            var othersOnRecord: [String: String] = [:]
            for credit in record.credits {
                let display = credit.person
                    .trimmingCharacters(in: .whitespacesAndNewlines)
                let key = LibrarySearch.folded(display)
                guard !key.isEmpty, key != target else { continue }
                if othersOnRecord[key] == nil {
                    othersOnRecord[key] = display
                }
            }
            for (key, display) in othersOnRecord {
                var entry = byKey[key] ?? Entry(person: display,
                                                recordIdentities: [])
                if entry.person.isEmpty { entry.person = display }
                entry.recordIdentities.insert(identity)
                byKey[key] = entry
            }
        }

        return byKey.keys.sorted().compactMap { key in
            guard let entry = byKey[key] else { return nil }
            return (person: entry.person,
                    sharedRecordings: entry.recordIdentities.count)
        }.sorted { lhs, rhs in
            if lhs.sharedRecordings != rhs.sharedRecordings {
                return lhs.sharedRecordings > rhs.sharedRecordings
            }
            return LibrarySearch.folded(lhs.person)
                < LibrarySearch.folded(rhs.person)
        }
    }

    /// The identity one record contributes to distinct-recording counts: its
    /// content hash, compared case-insensitively, so duplicate records for the
    /// same recording count once. A record with no hash cannot be proven to be
    /// a duplicate of anything, so it counts as its own recording rather than
    /// merging with every other hashless record.
    private static func recordingIdentity(_ record: TrackCreditsRecord,
                                          index: Int) -> String {
        let hash = record.contentHashHex
            .trimmingCharacters(in: .whitespacesAndNewlines)
            .lowercased()
        return hash.isEmpty ? "index:\(index)" : "hash:\(hash)"
    }

    // MARK: - tag parsing

    /// Parse ID3v2.4 `TIPL`/`TMCL` text pairs. The list alternates role and
    /// person; an odd trailing role without a person is ignored.
    public static func parseID3InvolvedPeople(rawPairs: [String]) -> [TrackCredit] {
        var credits: [TrackCredit] = []
        var index = 0
        while index + 1 < rawPairs.count {
            let rawRole = rawPairs[index]
                .trimmingCharacters(in: .whitespacesAndNewlines)
            let person = rawPairs[index + 1]
                .trimmingCharacters(in: .whitespacesAndNewlines)
            index += 2
            guard !person.isEmpty else { continue }
            let role = CreditRole.parse(rawRole)
            let detail = role == .other && !rawRole.isEmpty ? rawRole : nil
            credits.append(TrackCredit(person: person, role: role,
                                       detail: detail))
        }
        return credits
    }

    /// Parse Vorbis comments such as `PERFORMER=Tony Levin (bass)` and
    /// `PRODUCER=Brian Eno`. Keys compare case-insensitively; tags whose key
    /// is not a credit role (artist, title, …) are ignored.
    public static func parseVorbisPerformerTags(
        _ tags: [(key: String, value: String)]) -> [TrackCredit] {
        var credits: [TrackCredit] = []
        for tag in tags {
            let value = tag.value
                .trimmingCharacters(in: .whitespacesAndNewlines)
            guard !value.isEmpty else { continue }
            let key = LibrarySearch.folded(tag.key)
            guard !key.isEmpty else { continue }

            if key == "performer" {
                credits.append(contentsOf: parsePerformerValue(value))
                continue
            }

            let role = CreditRole.parse(key)
            guard role != .other else { continue }
            credits.append(TrackCredit(person: value, role: role, detail: nil))
        }
        return credits
    }

    private static func parsePerformerValue(_ raw: String) -> [TrackCredit] {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return [] }

        guard let open = trimmed.lastIndex(of: "("),
              let close = trimmed.lastIndex(of: ")"),
              open < close,
              trimmed[trimmed.index(after: close)...]
                .trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
        else {
            return [TrackCredit(person: trimmed, role: .other, detail: nil)]
        }

        let person = trimmed[..<open]
            .trimmingCharacters(in: .whitespacesAndNewlines)
        guard !person.isEmpty else { return [] }

        let roleText = trimmed[trimmed.index(after: open)..<close]
            .trimmingCharacters(in: .whitespacesAndNewlines)
        let separated = roleText
            .replacingOccurrences(of: " and ", with: ",",
                                  options: [.caseInsensitive])
            .replacingOccurrences(of: " & ", with: ",")
        let components = separated
            .components(separatedBy: CharacterSet(charactersIn: ",/;&+"))
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }

        guard !components.isEmpty else {
            let detail = roleText.isEmpty ? nil : roleText
            return [TrackCredit(person: person, role: .other, detail: detail)]
        }

        var credits: [TrackCredit] = []
        var seenRoles = Set<CreditRole>()
        for component in components {
            let role = CreditRole.parse(component)
            guard seenRoles.insert(role).inserted else { continue }
            credits.append(TrackCredit(person: person, role: role,
                                       detail: component))
        }
        return credits
    }
}
