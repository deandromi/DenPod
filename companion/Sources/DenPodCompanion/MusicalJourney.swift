// DenPod companion — Roadmap #2: a musical journey between two fingerprints.
//
// A journey is a path through SonicDNA space, not a sorted playlist. The
// endpoints are fixed by the person; the intermediate tracks are chosen slot by
// slot against a linear interpolation between the endpoints, with a transition
// term so consecutive tracks stay acoustically close. Duration is a budget, not
// a promise to overshoot: the plan never exceeds the requested number of
// minutes when the endpoints and pool allow it.

import Foundation

/// One track that can appear in a journey. `dna` is the only acoustic input;
/// names and paths are carried for display and M3U export, never for selection.
public struct JourneyCandidate: Equatable, Sendable {
    public let hash: UInt64
    public let title: String
    public let artist: String
    public let path: String
    public let durationMS: UInt32
    public let dna: SonicDNA

    public init(hash: UInt64, title: String, artist: String, path: String,
                durationMS: UInt32, dna: SonicDNA) {
        self.hash = hash
        self.title = title
        self.artist = artist
        self.path = path
        self.durationMS = durationMS
        self.dna = dna
    }
}

/// The result of `MusicalJourney.build`. `stepDistances` has one value per
/// adjacent pair of tracks in `tracks`; `averageSmoothness` is 1 for a
/// zero-step plan and falls toward 0 as the average step distance grows.
public struct JourneyPlan: Equatable, Sendable {
    public let tracks: [JourneyCandidate]
    public let totalDurationMS: UInt64
    public let targetDurationMS: UInt64
    public let stepDistances: [Double]
    public let averageSmoothness: Double
    public let m3uText: String

    public init(tracks: [JourneyCandidate], totalDurationMS: UInt64,
                targetDurationMS: UInt64, stepDistances: [Double],
                averageSmoothness: Double, m3uText: String) {
        self.tracks = tracks
        self.totalDurationMS = totalDurationMS
        self.targetDurationMS = targetDurationMS
        self.stepDistances = stepDistances
        self.averageSmoothness = averageSmoothness
        self.m3uText = m3uText
    }
}

public enum MusicalJourney {
    /// Build a journey from `start` to `end` inside `targetMinutes`.
    ///
    /// The start and end tracks are always the first and last entries (a
    /// same-hash journey is just `[start]`). Intermediate slots are estimated
    /// from the average duration of the eligible pool, filled one by one
    /// against the interpolated fingerprint, and never allowed to push the
    /// plan past `targetMinutes * 60_000` milliseconds.
    public static func build(from start: JourneyCandidate,
                             to end: JourneyCandidate,
                             targetMinutes: Int,
                             pool: [JourneyCandidate]) -> JourneyPlan {
        let minutes = UInt64(max(0, targetMinutes))
        let (targetDurationMS, overflow) = minutes.multipliedReportingOverflow(by: 60_000)
        let effectiveTarget = overflow ? UInt64.max : targetDurationMS

        if start.hash == end.hash {
            let plan = makePlan(tracks: [start], targetDurationMS: effectiveTarget)
            return plan
        }

        // One copy per hash, and neither endpoint may appear as an intermediate.
        var seen: Set<UInt64> = [start.hash, end.hash]
        var eligible: [JourneyCandidate] = []
        for candidate in pool where seen.insert(candidate.hash).inserted {
            eligible.append(candidate)
        }

        let baseDuration = UInt64(start.durationMS) + UInt64(end.durationMS)
        let remaining = effectiveTarget > baseDuration
            ? effectiveTarget - baseDuration : 0
        var selected: [JourneyCandidate] = [start]
        var used: Set<UInt64> = [start.hash]

        if remaining > 0 && !eligible.isEmpty {
            let totalPoolDuration = eligible.reduce(0.0) { $0 + Double($1.durationMS) }
            let averageDuration = totalPoolDuration / Double(eligible.count)
            var slotCount: Int
            if averageDuration > 0 {
                let estimate = Double(remaining) / averageDuration
                slotCount = estimate >= Double(eligible.count)
                    ? eligible.count : Int(estimate)
            } else {
                slotCount = min(eligible.count, 8)
            }
            if slotCount == 0,
               let shortest = eligible.map(\.durationMS).min(),
               UInt64(shortest) <= remaining {
                // The average did not fit, but a short track does.
                slotCount = 1
            }
            slotCount = min(slotCount, eligible.count)

            let startFeature = JourneyFeature(dna: start.dna)
            let endFeature = JourneyFeature(dna: end.dna)
            var previous = start
            var usedIntermediateDuration: UInt64 = 0

            if slotCount > 0 {
                for slot in 1...slotCount {
                    let t = Double(slot) / Double(slotCount + 1)
                    let target = JourneyFeature.interpolate(startFeature, endFeature, t: t)
                    let budget = remaining - usedIntermediateDuration

                    let fitting = eligible.filter {
                        !used.contains($0.hash) && UInt64($0.durationMS) <= budget
                    }
                    guard !fitting.isEmpty else { break }

                    let best = fitting.min { lhs, rhs in
                        let lhsCost = cost(candidate: lhs, target: target, previous: previous)
                        let rhsCost = cost(candidate: rhs, target: target, previous: previous)
                        if lhsCost == rhsCost {
                            return lhs.hash < rhs.hash
                        }
                        return lhsCost < rhsCost
                    }!
                    used.insert(best.hash)
                    usedIntermediateDuration += UInt64(best.durationMS)
                    selected.append(best)
                    previous = best
                }
            }
        }

        selected.append(end)
        return makePlan(tracks: selected, targetDurationMS: effectiveTarget)
    }

    // MARK: - planning helpers

    private static func cost(candidate: JourneyCandidate,
                             target: JourneyFeature,
                             previous: JourneyCandidate) -> Double {
        let targetDistance = JourneyFeature(dna: candidate.dna).distance(to: target)
        let transitionDistance = previous.dna.distance(to: candidate.dna)
        return targetDistance + 0.45 * transitionDistance
    }

    private static func makePlan(tracks: [JourneyCandidate],
                                 targetDurationMS: UInt64) -> JourneyPlan {
        let totalDurationMS = tracks.reduce(UInt64(0)) { $0 + UInt64($1.durationMS) }
        var stepDistances: [Double] = []
        if tracks.count > 1 {
            stepDistances.reserveCapacity(tracks.count - 1)
            for index in 0..<(tracks.count - 1) {
                stepDistances.append(tracks[index].dna.distance(to: tracks[index + 1].dna))
            }
        }
        let averageSmoothness: Double
        if stepDistances.isEmpty {
            averageSmoothness = 1.0
        } else {
            let averageDistance = stepDistances.reduce(0.0, +) / Double(stepDistances.count)
            averageSmoothness = 1.0 / (1.0 + averageDistance)
        }
        return JourneyPlan(tracks: tracks,
                           totalDurationMS: totalDurationMS,
                           targetDurationMS: targetDurationMS,
                           stepDistances: stepDistances,
                           averageSmoothness: averageSmoothness,
                           m3uText: makeM3U(tracks: tracks))
    }

    private static func sanitize(_ value: String) -> String {
        // Flatten the full Unicode newline class (CR, LF, VT, FF, NEL,
        // U+2028, U+2029), not just CR/LF, so neither M3U labels nor paths
        // can carry an embedded line separator that splits the export.
        var flattened = String()
        flattened.reserveCapacity(value.utf8.count)
        for scalar in value.unicodeScalars {
            if CharacterSet.newlines.contains(scalar) {
                flattened.append(" ")
            } else {
                flattened.unicodeScalars.append(scalar)
            }
        }
        return flattened
    }

    private static func makeM3U(tracks: [JourneyCandidate]) -> String {
        var lines = ["#EXTM3U"]
        for track in tracks {
            let seconds = track.durationMS / 1000
            let artist = sanitize(track.artist)
            let title = sanitize(track.title)
            let label: String
            if artist.isEmpty {
                label = title
            } else if title.isEmpty {
                label = artist
            } else {
                label = "\(artist) - \(title)"
            }
            lines.append("#EXTINF:\(seconds),\(label)")
            lines.append(sanitize(track.path))
        }
        return lines.joined(separator: "\n") + "\n"
    }
}

/// A normalized 12-dimensional view of a fingerprint: eight spectral bands,
/// energy, dynamics, pulse and bpm, each in 0...1. Distance mirrors the
/// weighting of `SonicDNA.distance` so the interpolation and transition terms
/// are on comparable scales.
private struct JourneyFeature {
    let bands: [Double]
    let energy: Double
    let dynamics: Double
    let pulse: Double
    let bpm: Double

    init(dna: SonicDNA) {
        var values = [Double](repeating: 0, count: 8)
        for index in 0..<min(8, dna.bands.count) {
            values[index] = Double(dna.bands[index]) / 255.0
        }
        self.bands = values
        self.energy = Double(dna.energy) / 255.0
        self.dynamics = Double(dna.dynamics) / 255.0
        self.pulse = Double(dna.pulse) / 255.0
        self.bpm = Double(dna.bpm) / 255.0
    }

    private init(bands: [Double], energy: Double, dynamics: Double,
                 pulse: Double, bpm: Double) {
        self.bands = bands
        self.energy = energy
        self.dynamics = dynamics
        self.pulse = pulse
        self.bpm = bpm
    }

    static func interpolate(_ lhs: JourneyFeature, _ rhs: JourneyFeature,
                            t: Double) -> JourneyFeature {
        let clamped = min(1.0, max(0.0, t))
        func mix(_ a: Double, _ b: Double) -> Double {
            a + (b - a) * clamped
        }
        let bands = (0..<8).map { mix(lhs.bands[$0], rhs.bands[$0]) }
        return JourneyFeature(bands: bands,
                              energy: mix(lhs.energy, rhs.energy),
                              dynamics: mix(lhs.dynamics, rhs.dynamics),
                              pulse: mix(lhs.pulse, rhs.pulse),
                              bpm: mix(lhs.bpm, rhs.bpm))
    }

    func distance(to other: JourneyFeature) -> Double {
        var score = 0.0
        for index in 0..<8 {
            let delta = bands[index] - other.bands[index]
            score += delta * delta
        }
        score += abs(energy - other.energy) * 0.5
        score += abs(dynamics - other.dynamics) * 0.5
        score += abs(pulse - other.pulse) * 0.5
        score += abs(bpm - other.bpm) * 0.5
        return score
    }
}
