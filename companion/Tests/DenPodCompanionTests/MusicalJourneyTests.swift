import XCTest
@testable import DenPodCompanion

final class MusicalJourneyTests: XCTestCase {
    private func dna(hash: UInt64,
                     bands: [UInt8] = [32, 32, 32, 32, 32, 32, 32, 32],
                     energy: UInt8 = 100,
                     dynamics: UInt8 = 100,
                     bpm: UInt8 = 120,
                     pulse: UInt8 = 100) -> SonicDNA {
        SonicDNA(hash: hash,
                 waveform: [UInt8](repeating: 0, count: 74),
                 bands: bands,
                 energy: energy,
                 dynamics: dynamics,
                 bpm: bpm,
                 pulse: pulse)
    }

    private func candidate(hash: UInt64,
                           durationMS: UInt32 = 60_000,
                           title: String? = nil,
                           artist: String = "Artist",
                           path: String? = nil,
                           bands: [UInt8] = [32, 32, 32, 32, 32, 32, 32, 32],
                           energy: UInt8 = 100,
                           dynamics: UInt8 = 100,
                           bpm: UInt8 = 120,
                           pulse: UInt8 = 100) -> JourneyCandidate {
        JourneyCandidate(hash: hash,
                         title: title ?? "Track \(hash)",
                         artist: artist,
                         path: path ?? "Music/track-\(hash).mp3",
                         durationMS: durationMS,
                         dna: dna(hash: hash, bands: bands, energy: energy,
                                  dynamics: dynamics, bpm: bpm, pulse: pulse))
    }

    func testSameStartAndEndReturnsSingleTrack() {
        let start = candidate(hash: 1, durationMS: 123_000)
        let plan = MusicalJourney.build(from: start, to: start, targetMinutes: 10,
                                        pool: [candidate(hash: 2), candidate(hash: 3)])
        XCTAssertEqual(plan.tracks, [start])
        XCTAssertEqual(plan.totalDurationMS, 123_000)
        XCTAssertEqual(plan.targetDurationMS, 600_000)
        XCTAssertTrue(plan.stepDistances.isEmpty)
        XCTAssertEqual(plan.averageSmoothness, 1.0, accuracy: 0.0001)
        XCTAssertEqual(plan.m3uText,
                       "#EXTM3U\n#EXTINF:123,Artist - Track 1\nMusic/track-1.mp3\n")
    }

    func testInterpolationIsMonotonicFromStartToEnd() {
        let start = candidate(hash: 1, bands: [0, 0, 0, 0, 0, 0, 0, 0],
                              energy: 0, dynamics: 0, bpm: 60, pulse: 0)
        let end = candidate(hash: 5, bands: [255, 255, 255, 255, 255, 255, 255, 255],
                            energy: 255, dynamics: 255, bpm: 200, pulse: 255)
        let pool = [
            candidate(hash: 3, bands: [120, 120, 120, 120, 120, 120, 120, 120],
                      energy: 120, dynamics: 120, bpm: 130, pulse: 120),
            candidate(hash: 2, bands: [50, 50, 50, 50, 50, 50, 50, 50],
                      energy: 50, dynamics: 50, bpm: 85, pulse: 50),
            candidate(hash: 4, bands: [220, 220, 220, 220, 220, 220, 220, 220],
                      energy: 220, dynamics: 220, bpm: 180, pulse: 220),
        ]
        // Five one-minute tracks = five minutes; three intermediates fit.
        let plan = MusicalJourney.build(from: start, to: end, targetMinutes: 5, pool: pool)
        XCTAssertEqual(plan.tracks.count, 5)
        XCTAssertEqual(plan.tracks.first, start)
        XCTAssertEqual(plan.tracks.last, end)
        XCTAssertEqual(plan.tracks.map(\.hash), [1, 2, 3, 4, 5])
        let energies = plan.tracks.map(\.dna.energy)
        for pair in zip(energies, energies.dropFirst()) {
            XCTAssertLessThan(pair.0, pair.1)
        }
        XCTAssertEqual(plan.stepDistances.count, plan.tracks.count - 1)
    }

    func testDurationTargetingNeverOvershootsAndHasNoDuplicates() {
        let start = candidate(hash: 1, durationMS: 120_000)
        let end = candidate(hash: 2, durationMS: 180_000)
        let pool = [
            start,
            end,
            candidate(hash: 3, durationMS: 200_000, energy: 140),
            candidate(hash: 3, durationMS: 999_000, energy: 10), // duplicate hash
            candidate(hash: 4, durationMS: 240_000, energy: 160),
            candidate(hash: 5, durationMS: 180_000, energy: 60),
            candidate(hash: 6, durationMS: 210_000, energy: 200),
            candidate(hash: 7, durationMS: 30_000, energy: 120),
        ]
        let targetMinutes = 12
        let plan = MusicalJourney.build(from: start, to: end, targetMinutes: targetMinutes,
                                        pool: pool)
        XCTAssertEqual(plan.targetDurationMS, UInt64(targetMinutes) * 60_000)
        XCTAssertLessThanOrEqual(plan.totalDurationMS, plan.targetDurationMS)
        XCTAssertEqual(plan.tracks.first?.hash, start.hash)
        XCTAssertEqual(plan.tracks.last?.hash, end.hash)
        let hashes = plan.tracks.map(\.hash)
        XCTAssertEqual(Set(hashes).count, hashes.count)
        XCTAssertEqual(plan.totalDurationMS,
                       plan.tracks.reduce(UInt64(0)) { $0 + UInt64($1.durationMS) })
        // The plan should use most of the budget, not collapse to the endpoints.
        XCTAssertGreaterThan(plan.tracks.count, 2)
        XCTAssertGreaterThan(plan.totalDurationMS,
                             UInt64(targetMinutes) * 60_000 - 240_000)
    }

    func testBudgetPreventsOvershootWithOversizedTracks() {
        let start = candidate(hash: 10, durationMS: 120_000)
        let end = candidate(hash: 11, durationMS: 120_000)
        let huge = candidate(hash: 12, durationMS: 900_000)
        let plan = MusicalJourney.build(from: start, to: end, targetMinutes: 5,
                                        pool: [huge])
        XCTAssertEqual(plan.tracks.map(\.hash), [10, 11])
        XCTAssertEqual(plan.totalDurationMS, 240_000)
        XCTAssertLessThanOrEqual(plan.totalDurationMS, plan.targetDurationMS)
    }

    func testSmoothnessAndStepDistancesMatchAdjacentFingerprints() {
        let start = candidate(hash: 1, bands: [10, 10, 10, 10, 10, 10, 10, 10], energy: 40)
        let end = candidate(hash: 4, bands: [240, 240, 240, 240, 240, 240, 240, 240], energy: 240)
        let midA = candidate(hash: 2, bands: [60, 60, 60, 60, 60, 60, 60, 60], energy: 100)
        let midB = candidate(hash: 3, bands: [180, 180, 180, 180, 180, 180, 180, 180], energy: 180)
        let plan = MusicalJourney.build(from: start, to: end, targetMinutes: 4,
                                        pool: [midA, midB, midB])
        let expected = zip(plan.tracks, plan.tracks.dropFirst()).map { pair in
            pair.0.dna.distance(to: pair.1.dna)
        }
        XCTAssertEqual(plan.stepDistances.count, expected.count)
        for (lhs, rhs) in zip(plan.stepDistances, expected) {
            XCTAssertEqual(lhs, rhs, accuracy: 0.000_000_1)
        }
        let average = expected.reduce(0, +) / Double(max(1, expected.count))
        XCTAssertEqual(plan.averageSmoothness, 1.0 / (1.0 + average), accuracy: 0.000_000_1)
        XCTAssertGreaterThan(plan.averageSmoothness, 0)
        XCTAssertLessThanOrEqual(plan.averageSmoothness, 1)
    }

    func testM3UOutputIsCleanExtendedM3U() {
        let start = candidate(hash: 1, durationMS: 185_400,
                              title: "Say\nHello", artist: "The Band",
                              path: "Music/01 Say Hello.mp3")
        let end = candidate(hash: 2, durationMS: 240_000,
                            title: "Finale", artist: "Band Two",
                            path: "Music/finale.mp3")
        let plan = MusicalJourney.build(from: start, to: end, targetMinutes: 10,
                                        pool: [])
        let lines = plan.m3uText.components(separatedBy: "\n")
        XCTAssertEqual(lines.first, "#EXTM3U")
        XCTAssertEqual(lines.dropFirst().first, "#EXTINF:185,The Band - Say Hello")
        XCTAssertEqual(lines.dropFirst(2).first, "Music/01 Say Hello.mp3")
        XCTAssertTrue(plan.m3uText.hasSuffix("\n"))
        XCTAssertFalse(plan.m3uText.contains("\r"))
        XCTAssertTrue(plan.m3uText.contains("#EXTINF:240,Band Two - Finale\nMusic/finale.mp3\n"))
    }
}
