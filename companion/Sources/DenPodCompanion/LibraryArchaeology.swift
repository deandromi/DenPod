// DenPod companion — Library Archaeology (roadmap #13).
//
// Ask the companion to look for missing tracks, mismatched covers, duplicate
// recordings under different names, distinct masterings, suspected upsampling,
// damaged audio and inconsistent disc numbering. Review the findings before
// deciding what to do. The scan leaves the original files untouched.
//
// The metadata checks are pure arithmetic over what the caller already holds.
// The optional audio pass opens source files for reading only (AVAudioFile)
// and samples windows with a Hann-windowed Accelerate FFT; it never writes,
// renames or modifies a file on disk.

import Accelerate
import AVFoundation
import Foundation

// MARK: - public model

/// The seven kinds of archaeological finding a scan can report.
public enum ArchaeologyCategory: String, CaseIterable, Codable, Hashable, Sendable {
    case missingTracks
    case inconsistentDiscNumbering
    case mismatchedCovers
    case duplicateRecordings
    case distinctMasterings
    case suspectedUpsampling
    case damagedAudio

    /// A plain-language heading for the category, suitable for a report.
    public var displayName: String {
        switch self {
        case .missingTracks: return "Missing tracks"
        case .inconsistentDiscNumbering: return "Inconsistent disc numbering"
        case .mismatchedCovers: return "Mismatched covers"
        case .duplicateRecordings: return "Duplicate recordings"
        case .distinctMasterings: return "Distinct masterings"
        case .suspectedUpsampling: return "Suspected upsampling"
        case .damagedAudio: return "Damaged audio"
        }
    }
}

/// How much attention a finding deserves. Ordered from least to most urgent.
public enum ArchaeologySeverity: String, Codable, Comparable, Hashable, Sendable {
    case info
    case warning
    case critical

    private var rank: Int {
        switch self {
        case .info: return 0
        case .warning: return 1
        case .critical: return 2
        }
    }

    public static func < (lhs: ArchaeologySeverity, rhs: ArchaeologySeverity) -> Bool {
        lhs.rank < rhs.rank
    }
}

/// Everything the scanner knows about one track without opening its file.
public struct ArchaeologyTrackInput: Equatable, Sendable {
    /// SHA-256 of the track file's bytes; the track's identity (§7.7).
    public let contentHash: ContentHash

    /// Path inside the library, used in findings and explanations.
    public let path: String

    public let title: String?
    public let artist: String?
    public let album: String?

    /// One-based track number, or nil when the tag is absent.
    public let trackNumber: Int?

    /// One-based disc number, or nil/0 when the tag is absent.
    public let discNumber: Int?

    /// The number of discs the album declares, or nil when unknown.
    public let discTotal: Int?

    /// Track duration in milliseconds, or nil when unknown.
    public let durationMS: Int?

    /// The sample rate the library reports for the track.
    public let sampleRateHz: UInt32?

    /// SHA-256 of the cover art the track carries, when it carries one.
    public let coverHash: ContentHash?

    /// Optional Sonic DNA fingerprint, used by the duplicate and mastering checks.
    public let sonicDNA: SonicDNA?

    /// Location of the audio file on the Mac. Only read when `checkAudioFiles`
    /// is true, and only opened for reading.
    public let fileURL: URL?

    public init(contentHash: ContentHash,
                path: String,
                title: String? = nil,
                artist: String? = nil,
                album: String? = nil,
                trackNumber: Int? = nil,
                discNumber: Int? = nil,
                discTotal: Int? = nil,
                durationMS: Int? = nil,
                sampleRateHz: UInt32? = nil,
                coverHash: ContentHash? = nil,
                sonicDNA: SonicDNA? = nil,
                fileURL: URL? = nil) {
        self.contentHash = contentHash
        self.path = path
        self.title = title
        self.artist = artist
        self.album = album
        self.trackNumber = trackNumber
        self.discNumber = discNumber
        self.discTotal = discTotal
        self.durationMS = durationMS
        self.sampleRateHz = sampleRateHz
        self.coverHash = coverHash
        self.sonicDNA = sonicDNA
        self.fileURL = fileURL
    }
}

/// One issue found during a scan, with ordinary-language evidence for review.
public struct ArchaeologyFinding: Identifiable, Equatable, Sendable {
    public let id: String
    public let category: ArchaeologyCategory
    public let severity: ArchaeologySeverity
    public let title: String
    public let explanation: String
    public let affectedPaths: [String]
    public let affectedHashes: [ContentHash]

    public init(id: String = UUID().uuidString,
                category: ArchaeologyCategory,
                severity: ArchaeologySeverity,
                title: String,
                explanation: String,
                affectedPaths: [String],
                affectedHashes: [ContentHash]) {
        self.id = id
        self.category = category
        self.severity = severity
        self.title = title
        self.explanation = explanation
        self.affectedPaths = affectedPaths
        self.affectedHashes = affectedHashes
    }
}

/// The complete result of one non-destructive library scan.
public struct ArchaeologyReport: Equatable, Sendable {
    public let scannedTrackCount: Int
    public let findings: [ArchaeologyFinding]
    public let countsByCategory: [ArchaeologyCategory: Int]
    public let summaryText: String

    public init(scannedTrackCount: Int, findings: [ArchaeologyFinding]) {
        let ordered = Self.ordered(findings)
        self.scannedTrackCount = scannedTrackCount
        self.findings = ordered

        var counts: [ArchaeologyCategory: Int] = [:]
        for category in ArchaeologyCategory.allCases {
            counts[category] = 0
        }
        for finding in ordered {
            counts[finding.category, default: 0] += 1
        }
        self.countsByCategory = counts
        self.summaryText = Self.makeSummary(scannedTrackCount: scannedTrackCount,
                                            findings: ordered,
                                            counts: counts)
    }

    private static func ordered(_ findings: [ArchaeologyFinding]) -> [ArchaeologyFinding] {
        findings.sorted { lhs, rhs in
            if lhs.severity != rhs.severity { return lhs.severity > rhs.severity }
            let lhsCategory = ArchaeologyCategory.allCases.firstIndex(of: lhs.category) ?? 0
            let rhsCategory = ArchaeologyCategory.allCases.firstIndex(of: rhs.category) ?? 0
            if lhsCategory != rhsCategory { return lhsCategory < rhsCategory }
            if lhs.title != rhs.title { return lhs.title < rhs.title }
            return lhs.id < rhs.id
        }
    }

    private static func makeSummary(scannedTrackCount: Int,
                                    findings: [ArchaeologyFinding],
                                    counts: [ArchaeologyCategory: Int]) -> String {
        let trackWord = scannedTrackCount == 1 ? "track" : "tracks"
        guard !findings.isEmpty else {
            return "Scanned \(scannedTrackCount) \(trackWord). No issues found."
        }
        let findingWord = findings.count == 1 ? "finding" : "findings"
        let presentCategories = ArchaeologyCategory.allCases.filter { (counts[$0] ?? 0) > 0 }
        let categoryWord = presentCategories.count == 1 ? "category" : "categories"
        let breakdown = presentCategories.map { category in
            "\(category.displayName): \(counts[category] ?? 0)"
        }.joined(separator: ", ")
        return "Scanned \(scannedTrackCount) \(trackWord). Found \(findings.count) \(findingWord) "
            + "across \(presentCategories.count) \(categoryWord): \(breakdown)."
    }
}

// MARK: - the scanner

public enum LibraryArchaeology {

    // The thresholds are named once so the reasoning is inspectable.
    public static let duplicateDurationToleranceMS = 3_000
    public static let duplicateMaximumDistance = 0.08
    public static let duplicateMaximumDynamicsDifference = 18

    public static let masteringMinimumDynamicsDifference = 28
    public static let masteringMaximumProfileDistance = 0.12

    public static let upsamplingEnergyFractionThreshold = 0.995

    /// Scan a library snapshot and return plain-language findings. The call is
    /// synchronous, deterministic and read-only: no source file is written,
    /// renamed, moved or modified.
    public static func scan(_ inputs: [ArchaeologyTrackInput],
                            checkAudioFiles: Bool = false) -> ArchaeologyReport {
        var findings: [ArchaeologyFinding] = []
        findings.append(contentsOf: albumFindings(inputs))
        findings.append(contentsOf: pairFindings(inputs))

        if checkAudioFiles {
            findings.append(contentsOf: audioFindings(inputs))
        }

        return ArchaeologyReport(scannedTrackCount: inputs.count, findings: findings)
    }

    // MARK: album-level checks

    private static func albumFindings(_ inputs: [ArchaeologyTrackInput]) -> [ArchaeologyFinding] {
        var grouped: [String: [ArchaeologyTrackInput]] = [:]
        for track in inputs {
            let key = normalised(track.album)
            guard !key.isEmpty else { continue }
            grouped[key, default: []].append(track)
        }

        var findings: [ArchaeologyFinding] = []
        for key in grouped.keys.sorted() {
            guard let tracks = grouped[key] else { continue }
            let albumName = displayAlbum(tracks)
            let sortedTracks = tracks.sorted { lhs, rhs in
                lhs.path == rhs.path ? lhs.contentHash.hex < rhs.contentHash.hex : lhs.path < rhs.path
            }

            findings.append(contentsOf: missingTrackFindings(albumKey: key,
                                                             albumName: albumName,
                                                             tracks: sortedTracks))
            findings.append(contentsOf: discNumberingFindings(albumKey: key,
                                                              albumName: albumName,
                                                              tracks: sortedTracks))
            findings.append(contentsOf: coverFindings(albumKey: key,
                                                      albumName: albumName,
                                                      tracks: sortedTracks))
        }
        return findings
    }

    private static func missingTrackFindings(albumKey: String,
                                             albumName: String,
                                             tracks: [ArchaeologyTrackInput]) -> [ArchaeologyFinding] {
        var byDisc: [Int: [ArchaeologyTrackInput]] = [:]
        for track in tracks {
            let disc = track.discNumber.flatMap { $0 > 0 ? $0 : nil } ?? 1
            byDisc[disc, default: []].append(track)
        }

        var findings: [ArchaeologyFinding] = []
        for disc in byDisc.keys.sorted() {
            guard let discTracks = byDisc[disc] else { continue }
            var presentNumbers: Set<Int> = []
            for track in discTracks {
                if let number = track.trackNumber, number > 0 {
                    presentNumbers.insert(number)
                }
            }
            guard let highest = presentNumbers.max(), highest > 0 else { continue }
            let missing = (1...highest).filter { !presentNumbers.contains($0) }
            guard !missing.isEmpty else { continue }

            let presentSorted = presentNumbers.sorted()
            let missingLabel = missing.count == 1
                ? "track \(missing[0])"
                : "tracks \(numberList(missing))"
            let explanation = "\"\(albumName)\" (disc \(disc)) appears to be missing \(missingLabel). "
                + "The tracks found on this disc are numbered \(numberList(presentSorted))."
            let (paths, hashes) = affected(discTracks)
            let noun = missing.count == 1 ? "track" : "tracks"
            findings.append(ArchaeologyFinding(
                id: "\(ArchaeologyCategory.missingTracks.rawValue):\(albumKey):disc\(disc)",
                category: .missingTracks,
                severity: .warning,
                title: "Missing \(noun) in \"\(albumName)\"",
                explanation: explanation,
                affectedPaths: paths,
                affectedHashes: hashes))
        }
        return findings
    }

    private static func discNumberingFindings(albumKey: String,
                                              albumName: String,
                                              tracks: [ArchaeologyTrackInput]) -> [ArchaeologyFinding] {
        let withDisc = tracks.filter { ($0.discNumber ?? 0) > 0 }
        let withoutDisc = tracks.filter { ($0.discNumber ?? 0) <= 0 }
        let mixedPresence = !withDisc.isEmpty && !withoutDisc.isEmpty

        let positiveDiscs = Set(withDisc.compactMap(\.discNumber))
        let maxDisc = positiveDiscs.max() ?? 0
        let declaredTotal = tracks.compactMap(\.discTotal).filter { $0 > 0 }.max() ?? 0

        let exceeding = tracks.filter { track in
            guard let disc = track.discNumber, disc > 0 else { return false }
            if let total = track.discTotal, total > 0, disc > total { return true }
            if declaredTotal > 0, disc > declaredTotal { return true }
            return false
        }

        let expectedMax = max(maxDisc, declaredTotal)
        let missingDiscs: [Int]
        if positiveDiscs.isEmpty || expectedMax == 0 {
            missingDiscs = []
        } else {
            missingDiscs = (1...expectedMax).filter { !positiveDiscs.contains($0) }
        }

        guard mixedPresence || !exceeding.isEmpty || !missingDiscs.isEmpty else { return [] }

        var parts: [String] = []
        if mixedPresence {
            parts.append("Some tracks in this album have a disc number and others do not.")
        }
        if !exceeding.isEmpty {
            let discs = Array(Set(exceeding.compactMap(\.discNumber))).sorted()
            let subject = discs.count == 1
                ? "Disc number \(discs[0]) exceeds"
                : "Disc numbers \(numberList(discs)) exceed"
            let totalText = declaredTotal > 0
                ? "the declared disc total of \(declaredTotal)"
                : "the disc total on that track"
            parts.append("\(subject) \(totalText).")
        }
        if !missingDiscs.isEmpty {
            let present = positiveDiscs.sorted()
            let subject = missingDiscs.count == 1
                ? "Disc \(missingDiscs[0]) is missing"
                : "Discs \(numberList(missingDiscs)) are missing"
            let presentText = present.count == 1
                ? "the album has disc \(present[0])"
                : "the album has discs \(numberList(present))"
            parts.append("\(subject); \(presentText).")
        }

        let (paths, hashes) = affected(tracks)
        return [ArchaeologyFinding(
            id: "\(ArchaeologyCategory.inconsistentDiscNumbering.rawValue):\(albumKey)",
            category: .inconsistentDiscNumbering,
            severity: .warning,
            title: "Inconsistent disc numbering in \"\(albumName)\"",
            explanation: "\"\(albumName)\": " + parts.joined(separator: " "),
            affectedPaths: paths,
            affectedHashes: hashes)]
    }

    private static func coverFindings(albumKey: String,
                                      albumName: String,
                                      tracks: [ArchaeologyTrackInput]) -> [ArchaeologyFinding] {
        let covered = tracks.filter { $0.coverHash != nil }
        let distinctCovers = Set(covered.compactMap(\.coverHash))
        guard distinctCovers.count > 1 else { return [] }

        let (paths, hashes) = affected(covered)
        let explanation = "\"\(albumName)\" has \(distinctCovers.count) different cover images "
            + "attached to its tracks. Tracks in the same album usually share one cover."
        return [ArchaeologyFinding(
            id: "\(ArchaeologyCategory.mismatchedCovers.rawValue):\(albumKey)",
            category: .mismatchedCovers,
            severity: .warning,
            title: "Mismatched covers in \"\(albumName)\"",
            explanation: explanation,
            affectedPaths: paths,
            affectedHashes: hashes)]
    }

    // MARK: pairwise checks

    private struct PreparedTrack {
        let input: ArchaeologyTrackInput
        let titleKey: String
        let artistKey: String
        let albumKey: String
    }

    private struct IndexPair: Hashable {
        let low: Int
        let high: Int

        init(_ first: Int, _ second: Int) {
            low = min(first, second)
            high = max(first, second)
        }
    }

    private static func pairFindings(_ inputs: [ArchaeologyTrackInput]) -> [ArchaeologyFinding] {
        guard inputs.count > 1 else { return [] }
        let prepared = inputs.map { track in
            PreparedTrack(input: track,
                          titleKey: normalised(track.title),
                          artistKey: normalised(track.artist),
                          albumKey: normalised(track.album))
        }

        var findings: [ArchaeologyFinding] = []
        findings.append(contentsOf: duplicateFindings(prepared))
        findings.append(contentsOf: masteringFindings(prepared))
        return findings
    }

    private static func duplicateFindings(_ prepared: [PreparedTrack]) -> [ArchaeologyFinding] {
        let timed = prepared.indices.compactMap { index -> (index: Int, duration: Int)? in
            let track = prepared[index].input
            guard track.sonicDNA != nil,
                  let duration = track.durationMS, duration > 0 else { return nil }
            return (index, duration)
        }.sorted { lhs, rhs in
            lhs.duration == rhs.duration ? lhs.index < rhs.index : lhs.duration < rhs.duration
        }

        guard timed.count > 1 else { return [] }
        var findings: [ArchaeologyFinding] = []
        for i in 0..<(timed.count - 1) {
            let first = timed[i]
            var j = i + 1
            while j < timed.count {
                let second = timed[j]
                let durationDifference = second.duration - first.duration
                if durationDifference > duplicateDurationToleranceMS { break }
                j += 1

                let lhs = prepared[first.index]
                let rhs = prepared[second.index]
                guard lhs.titleKey != rhs.titleKey || lhs.albumKey != rhs.albumKey else { continue }
                guard let lhsDNA = lhs.input.sonicDNA,
                      let rhsDNA = rhs.input.sonicDNA else { continue }
                let dynamicsDifference = abs(Int(lhsDNA.dynamics) - Int(rhsDNA.dynamics))
                guard dynamicsDifference < duplicateMaximumDynamicsDifference else { continue }
                let distance = lhsDNA.distance(to: rhsDNA)
                guard distance.isFinite, distance < duplicateMaximumDistance else { continue }

                let labelA = displayTitle(lhs.input)
                let labelB = displayTitle(rhs.input)
                let albumA = displayAlbumName(lhs.input)
                let albumB = displayAlbumName(rhs.input)
                let seconds = String(format: "%.1f", Double(durationDifference) / 1000.0)
                let explanation = "\"\(labelA)\" from \"\(albumA)\" and \"\(labelB)\" from "
                    + "\"\(albumB)\" are \(seconds) seconds apart in length and their sound "
                    + "fingerprints are almost identical. They may be the same recording under "
                    + "different names or on different albums."
                let (paths, hashes) = affected([lhs.input, rhs.input])
                findings.append(ArchaeologyFinding(
                    id: "\(ArchaeologyCategory.duplicateRecordings.rawValue):\(paths.joined(separator: "|"))",
                    category: .duplicateRecordings,
                    severity: .warning,
                    title: "Possible duplicate recordings: \"\(labelA)\" and \"\(labelB)\"",
                    explanation: explanation,
                    affectedPaths: paths,
                    affectedHashes: hashes))
            }
        }
        return findings
    }

    private static func masteringFindings(_ prepared: [PreparedTrack]) -> [ArchaeologyFinding] {
        var candidates: Set<IndexPair> = []

        // Same or very similar title and artist.
        var byArtist: [String: [Int]] = [:]
        for index in prepared.indices where prepared[index].input.sonicDNA != nil {
            let artist = prepared[index].artistKey
            guard !artist.isEmpty else { continue }
            byArtist[artist, default: []].append(index)
        }
        for group in byArtist.values where group.count > 1 {
            for i in 0..<(group.count - 1) {
                let a = group[i]
                for j in (i + 1)..<group.count {
                    let b = group[j]
                    guard let lhsDNA = prepared[a].input.sonicDNA,
                          let rhsDNA = prepared[b].input.sonicDNA else { continue }
                    let dynamicsDifference = abs(Int(lhsDNA.dynamics) - Int(rhsDNA.dynamics))
                    guard dynamicsDifference >= masteringMinimumDynamicsDifference else { continue }
                    guard titlesAreSimilar(prepared[a].titleKey, prepared[b].titleKey) else { continue }
                    candidates.insert(IndexPair(a, b))
                }
            }
        }

        // Same spectral profile within a three-second duration window.
        let timed = prepared.indices.compactMap { index -> (index: Int, duration: Int)? in
            let track = prepared[index].input
            guard track.sonicDNA != nil,
                  let duration = track.durationMS, duration > 0 else { return nil }
            return (index, duration)
        }.sorted { lhs, rhs in
            lhs.duration == rhs.duration ? lhs.index < rhs.index : lhs.duration < rhs.duration
        }

        if timed.count > 1 {
            for i in 0..<(timed.count - 1) {
                let first = timed[i]
                var j = i + 1
                while j < timed.count {
                    let second = timed[j]
                    if second.duration - first.duration > duplicateDurationToleranceMS { break }
                    j += 1
                    guard let lhsDNA = prepared[first.index].input.sonicDNA,
                          let rhsDNA = prepared[second.index].input.sonicDNA else { continue }
                    let dynamicsDifference = abs(Int(lhsDNA.dynamics) - Int(rhsDNA.dynamics))
                    guard dynamicsDifference >= masteringMinimumDynamicsDifference else { continue }
                    let distance = lhsDNA.distance(to: rhsDNA)
                    guard distance.isFinite,
                          distance < masteringMaximumProfileDistance else { continue }
                    candidates.insert(IndexPair(first.index, second.index))
                }
            }
        }

        let orderedCandidates = candidates.sorted { lhs, rhs in
            let lhsPath = prepared[lhs.low].input.path
            let rhsPath = prepared[rhs.low].input.path
            if lhsPath != rhsPath { return lhsPath < rhsPath }
            let lhsHighPath = prepared[lhs.high].input.path
            let rhsHighPath = prepared[rhs.high].input.path
            if lhsHighPath != rhsHighPath { return lhsHighPath < rhsHighPath }
            if lhs.low != rhs.low { return lhs.low < rhs.low }
            return lhs.high < rhs.high
        }

        var findings: [ArchaeologyFinding] = []
        for pair in orderedCandidates {
            let lhs = prepared[pair.low]
            let rhs = prepared[pair.high]
            guard let lhsDNA = lhs.input.sonicDNA,
                  let rhsDNA = rhs.input.sonicDNA else { continue }
            let dynamicsDifference = abs(Int(lhsDNA.dynamics) - Int(rhsDNA.dynamics))
            guard dynamicsDifference >= masteringMinimumDynamicsDifference else { continue }

            let identityMatches = !lhs.artistKey.isEmpty
                && lhs.artistKey == rhs.artistKey
                && titlesAreSimilar(lhs.titleKey, rhs.titleKey)
            let durationIsClose: Bool
            if let lhsDuration = lhs.input.durationMS, lhsDuration > 0,
               let rhsDuration = rhs.input.durationMS, rhsDuration > 0 {
                durationIsClose = abs(lhsDuration - rhsDuration) <= duplicateDurationToleranceMS
            } else {
                durationIsClose = false
            }
            let spectralMatches = durationIsClose
                && lhsDNA.distance(to: rhsDNA) < masteringMaximumProfileDistance
            guard identityMatches || spectralMatches else { continue }

            let labelA = displayTitle(lhs.input)
            let labelB = displayTitle(rhs.input)
            let title = labelA == labelB
                ? "Distinct masterings: \"\(labelA)\""
                : "Distinct masterings: \"\(labelA)\" and \"\(labelB)\""
            let artist = trimmed(lhs.input.artist).isEmpty
                ? trimmed(rhs.input.artist)
                : trimmed(lhs.input.artist)
            let artistPhrase = artist.isEmpty ? "" : " by \(artist)"
            let explanation = "\"\(labelA)\" and \"\(labelB)\"\(artistPhrase) appear to be "
                + "different masterings. Their dynamics measurements differ by "
                + "\(dynamicsDifference) out of 255, which usually means one is much more "
                + "compressed than the other, such as an original dynamic master next to a "
                + "loudness-war remaster."
            let (paths, hashes) = affected([lhs.input, rhs.input])
            findings.append(ArchaeologyFinding(
                id: "\(ArchaeologyCategory.distinctMasterings.rawValue):\(paths.joined(separator: "|"))",
                category: .distinctMasterings,
                severity: .info,
                title: title,
                explanation: explanation,
                affectedPaths: paths,
                affectedHashes: hashes))
        }
        return findings
    }

    // MARK: audio-file checks

    private struct AudioInspection {
        let damageDescription: String?
        let upsamplingDescription: String?
    }

    private static let audioWindowSize = 4_096
    private static let audioWindowLog2 = 12
    private static let audioMaxWindows = 8
    private static let losslessExtensions: Set<String> = [
        "wav", "wave", "aif", "aiff", "flac", "alac"
    ]

    private static func audioFindings(_ inputs: [ArchaeologyTrackInput]) -> [ArchaeologyFinding] {
        var findings: [ArchaeologyFinding] = []
        for track in inputs {
            guard track.fileURL != nil else { continue }
            let inspection = inspectAudio(track)
            if let damage = inspection.damageDescription {
                let label = displayTitle(track)
                let (paths, hashes) = affected([track])
                findings.append(ArchaeologyFinding(
                    id: "\(ArchaeologyCategory.damagedAudio.rawValue):\(track.path)",
                    category: .damagedAudio,
                    severity: .critical,
                    title: "Damaged or unreadable audio: \"\(label)\"",
                    explanation: "\"\(track.path)\" could not be decoded: \(damage)",
                    affectedPaths: paths,
                    affectedHashes: hashes))
            } else if let upsampling = inspection.upsamplingDescription {
                let label = displayTitle(track)
                let (paths, hashes) = affected([track])
                findings.append(ArchaeologyFinding(
                    id: "\(ArchaeologyCategory.suspectedUpsampling.rawValue):\(track.path)",
                    category: .suspectedUpsampling,
                    severity: .warning,
                    title: "Suspected upsampling: \"\(label)\"",
                    explanation: upsampling,
                    affectedPaths: paths,
                    affectedHashes: hashes))
            }
        }
        return findings
    }

    /// Open a source file for reading, decode sampled windows and inspect the
    /// average spectrum. Nothing here creates or mutates a file.
    private static func inspectAudio(_ track: ArchaeologyTrackInput) -> AudioInspection {
        guard let url = track.fileURL else {
            return AudioInspection(damageDescription: nil, upsamplingDescription: nil)
        }

        if let truncation = wavTruncationDescription(url) {
            return AudioInspection(damageDescription: truncation, upsamplingDescription: nil)
        }

        let file: AVAudioFile
        do {
            file = try AVAudioFile(forReading: url,
                                   commonFormat: .pcmFormatFloat32,
                                   interleaved: false)
        } catch {
            return AudioInspection(
                damageDescription: "the file could not be opened as audio (\(error.localizedDescription)).",
                upsamplingDescription: nil)
        }

        let format = file.processingFormat
        let length = file.length
        let channels = Int(format.channelCount)
        let sampleRate = format.sampleRate
        guard length > 0, channels > 0, sampleRate.isFinite, sampleRate > 0 else {
            return AudioInspection(
                damageDescription: "the file contains no decodable audio frames.",
                upsamplingDescription: nil)
        }

        guard let buffer = AVAudioPCMBuffer(pcmFormat: format,
                                            frameCapacity: AVAudioFrameCount(audioWindowSize)) else {
            return AudioInspection(
                damageDescription: "the audio decoder could not allocate a reading buffer.",
                upsamplingDescription: nil)
        }
        guard let sampleChannels = buffer.floatChannelData else {
            return AudioInspection(
                damageDescription: "the audio decoder returned no float samples.",
                upsamplingDescription: nil)
        }

        let half = audioWindowSize / 2
        var spectrum = [Double](repeating: 0, count: half)
        var window = [Float](repeating: 0, count: audioWindowSize)
        var real = [Float](repeating: 0, count: audioWindowSize)
        var imag = [Float](repeating: 0, count: audioWindowSize)
        var power = [Float](repeating: 0, count: half)
        vDSP_hann_window(&window, vDSP_Length(audioWindowSize), Int32(vDSP_HANN_NORM))
        let plan = vDSP_create_fftsetup(vDSP_Length(audioWindowLog2), FFTRadix(kFFTRadix2))
        defer {
            if let plan { vDSP_destroy_fftsetup(plan) }
        }

        let totalWindows = max(1, Int((length + Int64(audioWindowSize) - 1) / Int64(audioWindowSize)))
        let windowCount = min(audioMaxWindows, totalWindows)
        var positions: [AVAudioFramePosition] = []
        if windowCount <= 1 || length <= Int64(audioWindowSize) {
            positions = [0]
        } else {
            let maxStart = max(0, length - Int64(audioWindowSize))
            for index in 0..<windowCount {
                positions.append(maxStart * Int64(index) / Int64(windowCount - 1))
            }
        }

        var decodedAnyWindow = false
        for position in positions {
            let remaining = length - position
            guard remaining > 0 else { continue }
            let requested = AVAudioFrameCount(min(Int64(audioWindowSize), remaining))
            file.framePosition = position
            do {
                try file.read(into: buffer, frameCount: requested)
            } catch {
                return AudioInspection(
                    damageDescription: "decoding failed at frame \(position) (\(error.localizedDescription)).",
                    upsamplingDescription: nil)
            }
            let frames = Int(buffer.frameLength)
            if frames <= 0 {
                return AudioInspection(
                    damageDescription: "no audio frames could be decoded at frame \(position).",
                    upsamplingDescription: nil)
            }
            if frames < Int(requested) {
                return AudioInspection(
                    damageDescription: "the file ended early: decoded \(frames) of \(requested) frames at frame \(position).",
                    upsamplingDescription: nil)
            }
            decodedAnyWindow = true

            if let plan {
                for channel in 0..<channels {
                    let channelSamples = sampleChannels[channel]
                    real.withUnsafeMutableBufferPointer { realBuffer in
                        imag.withUnsafeMutableBufferPointer { imagBuffer in
                            vDSP_vclr(realBuffer.baseAddress!, 1, vDSP_Length(audioWindowSize))
                            vDSP_vclr(imagBuffer.baseAddress!, 1, vDSP_Length(audioWindowSize))
                            vDSP_vmul(channelSamples, 1,
                                      window, 1,
                                      realBuffer.baseAddress!, 1,
                                      vDSP_Length(frames))
                            var split = DSPSplitComplex(realp: realBuffer.baseAddress!,
                                                        imagp: imagBuffer.baseAddress!)
                            vDSP_fft_zip(plan, &split, 1,
                                         vDSP_Length(audioWindowLog2),
                                         FFTDirection(FFT_FORWARD))
                            vDSP_zvmags(&split, 1, &power, 1, vDSP_Length(half))
                        }
                    }
                    for bin in 1..<half {
                        spectrum[bin] += Double(power[bin])
                    }
                }
            }
        }

        guard decodedAnyWindow else {
            return AudioInspection(
                damageDescription: "no audio frames could be decoded.",
                upsamplingDescription: nil)
        }

        guard let upsampling = upsamplingDescription(sampleRate: sampleRate,
                                                     spectrum: spectrum,
                                                     url: url) else {
            return AudioInspection(damageDescription: nil, upsamplingDescription: nil)
        }
        return AudioInspection(damageDescription: nil, upsamplingDescription: upsampling)
    }

    /// AVAudioFile can clamp a truncated WAV to the bytes present and decode it
    /// as a shorter file. Read only the RIFF header and compare its declared
    /// size with the file's actual size so a cut-off recording is still caught.
    private static func wavTruncationDescription(_ url: URL) -> String? {
        guard let handle = try? FileHandle(forReadingFrom: url) else { return nil }
        defer { try? handle.close() }
        guard let header = try? handle.read(upToCount: 12), header.count == 12 else { return nil }
        let bytes = Array(header)
        guard bytes[0] == 0x52, bytes[1] == 0x49, bytes[2] == 0x46, bytes[3] == 0x46, // RIFF
              bytes[8] == 0x57, bytes[9] == 0x41, bytes[10] == 0x56, bytes[11] == 0x45 else { // WAVE
            return nil
        }
        let declared = UInt64(bytes[4])
            | (UInt64(bytes[5]) << 8)
            | (UInt64(bytes[6]) << 16)
            | (UInt64(bytes[7]) << 24)
        guard declared > 0, declared != 0xFFFF_FFFF else { return nil }
        let attributes = try? FileManager.default.attributesOfItem(atPath: url.path)
        let actual = (attributes?[.size] as? NSNumber)?.uint64Value ?? 0
        let expected = declared + 8
        guard actual < expected else { return nil }
        return "the WAV header declares \(expected) bytes but only \(actual) bytes are present, so the file is truncated."
    }

    private static func upsamplingDescription(sampleRate: Double,
                                              spectrum: [Double],
                                              url: URL) -> String? {
        let total = spectrum.dropFirst().reduce(0, +)
        guard total.isFinite, total > 1e-12 else { return nil }

        let isHighResolution = sampleRate >= 88_200
        let isLosslessExtension = losslessExtensions.contains(url.pathExtension.lowercased())
        let limit: Double
        if isHighResolution {
            limit = 20_000
        } else if sampleRate >= 44_100 && isLosslessExtension {
            limit = 16_000
        } else {
            return nil
        }

        var belowLimit = 0.0
        for (bin, value) in spectrum.enumerated() {
            let frequency = Double(bin) * sampleRate / Double(audioWindowSize)
            if frequency < limit {
                belowLimit += value
            }
        }
        let fraction = belowLimit / total
        guard fraction.isFinite, fraction >= upsamplingEnergyFractionThreshold else { return nil }

        let percentage = String(format: "%.1f", fraction * 100)
        let rateText = "\(Int(sampleRate.rounded())) Hz"
        if isHighResolution {
            return "The file is stored at \(rateText), but \(percentage)% of its audio energy "
                + "lies below \(Int(limit)) Hz. That sharp cutoff suggests it may have been "
                + "upsampled from a lower-resolution source."
        }
        return "The lossless file is stored at \(rateText), but \(percentage)% of its audio "
            + "energy lies below \(Int(limit)) Hz. That cutoff suggests it may have been "
            + "converted from a low-bitrate lossy source."
    }

    // MARK: text and collection helpers

    private static func normalised(_ value: String?) -> String {
        guard let value else { return "" }
        return LibrarySearch.folded(value)
    }

    private static func trimmed(_ value: String?) -> String {
        value?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
    }

    private static func displayTitle(_ track: ArchaeologyTrackInput) -> String {
        let title = trimmed(track.title)
        if !title.isEmpty { return title }
        let file = URL(fileURLWithPath: track.path).lastPathComponent
        return file.isEmpty ? "Untitled track" : file
    }

    private static func displayAlbumName(_ track: ArchaeologyTrackInput) -> String {
        let album = trimmed(track.album)
        return album.isEmpty ? "unknown album" : album
    }

    private static func displayAlbum(_ tracks: [ArchaeologyTrackInput]) -> String {
        for track in tracks {
            let album = trimmed(track.album)
            if !album.isEmpty { return album }
        }
        return "Untitled album"
    }

    private static func numberList(_ numbers: [Int]) -> String {
        numbers.map(String.init).joined(separator: ", ")
    }

    private static func affected(_ tracks: [ArchaeologyTrackInput]) -> ([String], [ContentHash]) {
        let ordered = tracks.sorted { lhs, rhs in
            lhs.path == rhs.path ? lhs.contentHash.hex < rhs.contentHash.hex : lhs.path < rhs.path
        }
        var paths: [String] = []
        var hashes: [ContentHash] = []
        var seenPaths: Set<String> = []
        var seenHashes: Set<ContentHash> = []
        for track in ordered {
            if seenPaths.insert(track.path).inserted {
                paths.append(track.path)
            }
            if seenHashes.insert(track.contentHash).inserted {
                hashes.append(track.contentHash)
            }
        }
        return (paths, hashes)
    }

    private static func titlesAreSimilar(_ lhs: String, _ rhs: String) -> Bool {
        guard !lhs.isEmpty, !rhs.isEmpty else { return false }
        if lhs == rhs { return true }
        let shorter = min(lhs.count, rhs.count)
        guard shorter >= 4 else { return false }
        let allowed = max(1, shorter / 10)
        return editDistance(lhs, rhs) <= allowed
    }

    private static func editDistance(_ lhs: String, _ rhs: String) -> Int {
        let a = Array(lhs)
        let b = Array(rhs)
        if a.isEmpty { return b.count }
        if b.isEmpty { return a.count }
        var previous = Array(0...b.count)
        var current = [Int](repeating: 0, count: b.count + 1)
        for i in 1...a.count {
            current[0] = i
            for j in 1...b.count {
                let cost = a[i - 1] == b[j - 1] ? 0 : 1
                current[j] = min(previous[j] + 1,
                                 current[j - 1] + 1,
                                 previous[j - 1] + cost)
            }
            swap(&previous, &current)
        }
        return previous[b.count]
    }
}
