// DenPod companion — Roadmap #9: the Mastering Vault.
//
// Different masterings of the same album do not begin or end at the same
// millisecond, and they do not play at the same loudness. The vault keeps
// those edition facts next to the canonical group:
//
//   * `alignEnvelopes` finds the millisecond shift between two editions' RMS
//     envelope streams with normalized cross-correlation (vDSP dot products),
//     so the offset is measured from the audio rather than inferred from tags.
//   * `loudnessAdjustmentDB` turns reference/candidate RMS into the gain that
//     matches the candidate to the reference, clamped to ±18 dB.
//   * `mappedPositionMS` translates a playback position from one edition to
//     another using their relative alignment offsets, so switching editions
//     mid-song keeps the same musical moment.
//   * `MasteringVaultStore` persists `VaultTrackGroup` records as JSON under
//     `~/Library/Application Support/DenPod/MasteringVault/` (or an injected
//     directory in tests).
//
// Offset convention: `VaultEdition.timeOffsetMS` is the edition's timeline
// offset relative to the reference edition, meaning
// `editionPositionMS = referencePositionMS + timeOffsetMS`. A positive offset
// therefore marks a mastering whose musical moment arrives later (for example,
// extra leading silence), and `mappedPositionMS` applies
// `toPosition = fromPosition + to.timeOffsetMS - from.timeOffsetMS`.

import Accelerate
import Foundation

public struct VaultEdition: Identifiable, Equatable, Codable, Sendable {
    public let id: String
    public let label: String
    public let year: Int?
    public let contentHashHex: String
    /// Offset of this edition's timeline relative to the reference edition.
    public let timeOffsetMS: Int32
    /// Loudness match relative to the reference edition, in decibels.
    public let gainAdjustmentDB: Double
    public let dynamicsScore: UInt8?

    public init(id: String, label: String, year: Int? = nil,
                contentHashHex: String, timeOffsetMS: Int32 = 0,
                gainAdjustmentDB: Double = 0,
                dynamicsScore: UInt8? = nil) {
        self.id = id
        self.label = label
        self.year = year
        self.contentHashHex = contentHashHex
        self.timeOffsetMS = timeOffsetMS
        self.gainAdjustmentDB = gainAdjustmentDB
        self.dynamicsScore = dynamicsScore
    }
}

public struct VaultTrackGroup: Identifiable, Equatable, Codable, Sendable {
    public let id: String
    public let canonicalTitle: String
    public let artist: String
    public let album: String
    public let editions: [VaultEdition]

    public init(id: String, canonicalTitle: String, artist: String,
                album: String, editions: [VaultEdition] = []) {
        self.id = id
        self.canonicalTitle = canonicalTitle
        self.artist = artist
        self.album = album
        self.editions = editions
    }
}

public enum MasteringVault {
    public static let gainClampDB: Double = 18.0

    // MARK: - Envelope alignment

    /// Find the millisecond shift that best aligns `candidate` to `reference`.
    ///
    /// Each input element is one RMS-envelope step of `hopMS` milliseconds;
    /// a positive returned offset means the candidate's matching musical
    /// moment sits later in its timeline (`candidate[i + lag] ≈ reference[i]`).
    /// `maxLagSteps` bounds the search to ±`maxLagSteps` envelope steps. The
    /// correlation is normalized by both overlap norms, so gain differences
    /// between masterings do not change the winning lag. A zero-energy or
    /// empty input returns `(0, 0)`.
    public static func alignEnvelopes(reference: [Float],
                                      candidate: [Float],
                                      hopMS: Int,
                                      maxLagSteps: Int = 50)
        -> (offsetMS: Int32, correlation: Double) {
        guard !reference.isEmpty, !candidate.isEmpty,
              hopMS > 0, maxLagSteps >= 0 else { return (0, 0) }

        let minimumOverlap = min(3, min(reference.count, candidate.count))
        let limit = min(maxLagSteps, max(reference.count, candidate.count))
        var bestLag = 0
        var bestCorrelation = -Double.infinity
        var found = false

        for lag in -limit...limit {
            let startReference = max(0, -lag)
            let startCandidate = startReference + lag
            let overlap = min(reference.count - startReference,
                              candidate.count - startCandidate)
            guard overlap >= minimumOverlap,
                  startReference >= 0, startCandidate >= 0 else { continue }

            var dot: Float = 0
            var referenceSquares: Float = 0
            var candidateSquares: Float = 0
            reference.withUnsafeBufferPointer { referencePointer in
                candidate.withUnsafeBufferPointer { candidatePointer in
                    guard let referenceBase = referencePointer.baseAddress,
                          let candidateBase = candidatePointer.baseAddress
                    else { return }
                    let r = referenceBase + startReference
                    let c = candidateBase + startCandidate
                    vDSP_dotpr(r, 1, c, 1, &dot, vDSP_Length(overlap))
                    vDSP_svesq(r, 1, &referenceSquares, vDSP_Length(overlap))
                    vDSP_svesq(c, 1, &candidateSquares, vDSP_Length(overlap))
                }
            }

            let energy = Double(referenceSquares) * Double(candidateSquares)
            let correlation: Double
            if energy > 0, energy.isFinite {
                let raw = Double(dot) / energy.squareRoot()
                correlation = max(-1.0, min(1.0, raw))
            } else {
                correlation = 0
            }

            let clearlyBetter = correlation > bestCorrelation + 1e-12
            let tied = !clearlyBetter &&
                       abs(correlation - bestCorrelation) <= 1e-12
            let closerTie = tied &&
                (abs(lag) < abs(bestLag) ||
                 (abs(lag) == abs(bestLag) && lag < bestLag))
            if !found || clearlyBetter || closerTie {
                found = true
                bestLag = lag
                bestCorrelation = correlation
            }
        }

        guard found else { return (0, 0) }
        // `hopMS` is a public input, so lag × hop can overflow Int64 before
        // the Int32 clamp is reached; report the overflow and clamp to the
        // Int32 ends instead of trapping on the multiply.
        let product = Int64(bestLag).multipliedReportingOverflow(by: Int64(hopMS))
        let offsetMS: Int32
        if product.overflow {
            offsetMS = bestLag < 0 ? Int32.min : Int32.max
        } else {
            offsetMS = Int32(clamping: product.partialValue)
        }
        return (offsetMS, bestCorrelation)
    }

    // MARK: - Loudness matching

    /// Gain in dB that raises `candidateRMS` to `referenceRMS`, clamped to
    /// ±18 dB. Invalid or silent inputs return 0 rather than infinity/NaN.
    public static func loudnessAdjustmentDB(referenceRMS: Double,
                                            candidateRMS: Double) -> Double {
        guard referenceRMS.isFinite, candidateRMS.isFinite,
              referenceRMS > 0, candidateRMS > 0 else { return 0 }
        let ratio = referenceRMS / candidateRMS
        guard ratio.isFinite, ratio > 0 else { return 0 }
        let decibels = 20.0 * log10(ratio)
        guard decibels.isFinite else { return 0 }
        return max(-gainClampDB, min(gainClampDB, decibels))
    }

    // MARK: - Edition position mapping

    /// Translate a playback position from one edition to another while
    /// preserving the relative alignment offsets.
    public static func mappedPositionMS(fromPositionMS: UInt32,
                                        fromEdition: VaultEdition,
                                        toEdition: VaultEdition) -> UInt32 {
        let shifted = Int64(fromPositionMS)
            + Int64(toEdition.timeOffsetMS)
            - Int64(fromEdition.timeOffsetMS)
        return UInt32(clamping: shifted)
    }
}

/// JSON persistence for the Mastering Vault.
public struct MasteringVaultStore: Sendable {
    public static let fileName = "vault.json"

    public let baseURL: URL

    public init(baseURL: URL = MasteringVaultStore.defaultBaseURL()) {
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
            .appendingPathComponent("MasteringVault", isDirectory: true)
    }

    public var fileURL: URL {
        baseURL.appendingPathComponent(Self.fileName)
    }

    /// Load every stored group. A missing file is an empty vault; malformed
    /// JSON — including a zero-byte file, which is not valid JSON — throws so
    /// a corrupt vault is never silently replaced. Every read-modify-write
    /// operation (`upsert`, `addEdition`, `removeGroup`) loads through here
    /// first, so they all refuse to overwrite a corrupt vault.
    public func load() throws -> [VaultTrackGroup] {
        let url = fileURL
        guard FileManager.default.fileExists(atPath: url.path) else {
            return []
        }
        let data = try Data(contentsOf: url)
        return try JSONDecoder().decode([VaultTrackGroup].self, from: data)
    }

    /// Atomically replace the vault with `groups`.
    public func save(_ groups: [VaultTrackGroup]) throws {
        try FileManager.default.createDirectory(at: baseURL,
                                                withIntermediateDirectories: true)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        let data = try encoder.encode(groups)
        try data.write(to: fileURL, options: .atomic)
    }

    /// Insert or replace one group by identifier, returning the vault as saved.
    @discardableResult
    public func upsert(_ group: VaultTrackGroup) throws -> [VaultTrackGroup] {
        var groups = try load()
        if let index = groups.firstIndex(where: { $0.id == group.id }) {
            groups[index] = group
        } else {
            groups.append(group)
        }
        try save(groups)
        return groups
    }

    public func group(id: String) throws -> VaultTrackGroup? {
        try load().first { $0.id == id }
    }

    public func group(containingHashHex hashHex: String) throws -> VaultTrackGroup? {
        try load().first { group in
            group.editions.contains { $0.contentHashHex == hashHex }
        }
    }

    @discardableResult
    public func removeGroup(id: String) throws -> [VaultTrackGroup] {
        var groups = try load()
        groups.removeAll { $0.id == id }
        try save(groups)
        return groups
    }

    /// Append one edition to an existing group. Returns nil when the group does
    /// not exist, instead of creating a half-populated group by accident.
    @discardableResult
    public func addEdition(_ edition: VaultEdition,
                           toGroupID groupID: String) throws -> VaultTrackGroup? {
        var groups = try load()
        guard let index = groups.firstIndex(where: { $0.id == groupID }) else {
            return nil
        }
        let old = groups[index]
        var editions = old.editions
        if let editionIndex = editions.firstIndex(where: { $0.id == edition.id }) {
            editions[editionIndex] = edition
        } else {
            editions.append(edition)
        }
        let updated = VaultTrackGroup(id: old.id,
                                      canonicalTitle: old.canonicalTitle,
                                      artist: old.artist,
                                      album: old.album,
                                      editions: editions)
        groups[index] = updated
        try save(groups)
        return updated
    }
}
