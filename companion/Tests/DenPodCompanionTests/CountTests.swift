// DenPod companion — §7.6's one count, and the breakdown behind it.
//
// The section asks for one number in the corner over music, games, settings,
// podcasts and audiobooks, and calls that number the point of the connected
// state. The cases here are the arithmetic consequences:
//
//   * the parts sum back to the whole, always, for any mix;
//   * a removal is pending work and is counted;
//   * the count is derived from a plan that is a value — nothing is written while
//     it grows (§7.6) — so recomputing the same plan gives the same number;
//   * the breakdown is in §7.6's own order and drops empty kinds instead of
//     printing zeroes.

import XCTest
@testable import DenPodCompanion

final class CountTests: XCTestCase {

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func line(_ value: Int, kind: LibraryKind,
                      action: Action = .copy) -> PlanItem {
        PlanItem(action: action, sourceHash: hash(value),
                 path: "Music/\(value).flac", bytes: 1_000, kind: kind)
    }

    private func plan(_ items: [PlanItem], freeBytes: UInt64 = 10_000) -> SyncPlan {
        let required = items.reduce(UInt64(0)) { $0 + ($1.bytes ?? 0) }
        return SyncPlan(items: items, requiredBytes: required, freedBytes: 0,
                        unknownSizes: 0, freeBytes: freeBytes)
    }

    // MARK: - one count, five kinds

    func testTheCountSpansEveryKind() {
        let items = LibraryKind.designOrder.enumerated().map { line($0.offset, kind: $0.element) }
        XCTAssertEqual(plan(items).pendingCount, 5)
    }

    func testThePartsSumBackToTheWhole() {
        let items = [line(1, kind: .music), line(2, kind: .music),
                     line(3, kind: .games), line(4, kind: .settings),
                     line(5, kind: .podcasts), line(6, kind: .audiobooks),
                     line(7, kind: .audiobooks)]
        let plan = plan(items)
        let parts = LibraryKind.designOrder
            .map { plan.pendingCount(of: $0) }
            .reduce(0, +)
        XCTAssertEqual(parts, plan.pendingCount)
        XCTAssertEqual(plan.pendingCount(of: .audiobooks), 2)
        XCTAssertEqual(plan.pendingCount(of: .podcasts), 1)
    }

    func testTheBreakdownIsInTheDesignsOrderAndOmitsEmptyKinds() {
        let plan = plan([line(1, kind: .audiobooks), line(2, kind: .music)])
        XCTAssertEqual(plan.pendingByKind.map(\.kind), [.music, .audiobooks])
        XCTAssertEqual(plan.pendingByKind.map(\.count), [1, 1])
        XCTAssertTrue(self.plan([]).pendingByKind.isEmpty)
    }

    // MARK: - what counts

    func testARemovalIsPendingWork() {
        // The press performs the removal, so leaving it out of the count would
        // make the corner disagree with the queue behind the button.
        let plan = plan([line(1, kind: .music, action: .remove),
                         line(2, kind: .music)])
        XCTAssertEqual(plan.pendingCount, 2)
        XCTAssertEqual(plan.transfers.count, 1)
    }

    func testARenameIsPendingWorkWithoutBeingATransfer() {
        let plan = plan([line(1, kind: .podcasts, action: .rename(from: "old/path"))])
        XCTAssertEqual(plan.pendingCount, 1)
        XCTAssertTrue(plan.transfers.isEmpty)
    }

    func testTheCountComesFromThePlanAndNotFromAnIncrement() {
        let items = [line(1, kind: .music), line(2, kind: .games)]
        let once = plan(items).pendingCount
        let twice = plan(items).pendingCount
        XCTAssertEqual(once, twice)
        XCTAssertEqual(once, items.count)
    }

    func testAPlanWithNothingPendingCountsZero() {
        XCTAssertEqual(plan([]).pendingCount, 0)
        XCTAssertTrue(plan([]).isEmpty)
    }

    // MARK: - the five kinds are the design's, in its order

    func testTheKindsAreTheOnesTheSectionNames() {
        XCTAssertEqual(LibraryKind.designOrder.map(\.rawValue),
                       ["music", "games", "settings", "podcasts", "audiobooks"])
        XCTAssertEqual(LibraryKind.audioKinds, [.music, .podcasts, .audiobooks])
    }

    // MARK: - the kind survives the planner, not just the value type

    func testAPlannedLibraryKeepsItsKinds() {
        let music = Track(contentHash: hash(1), path: "Music/a.flac", bytes: 1_000,
                          format: .flac, sampleRate: 44_100, bitDepth: 16)
        let podcast = Track(contentHash: hash(2), path: "Podcasts/b.m4a", bytes: 2_000,
                            format: .aacLC, sampleRate: 44_100, bitDepth: 16,
                            kind: .podcasts)
        let plan = SyncPlanner.plan(library: [music, podcast],
                                    device: DeviceSnapshot(entries: [], freeBytes: 0))
        XCTAssertEqual(plan.pendingCount, 2)
        XCTAssertEqual(plan.pendingByKind.map(\.kind), [.music, .podcasts])
        XCTAssertEqual(plan.pendingCount(of: .music), 1)
    }

    /// A conversion is still the kind it came from. The planner relabelled one as
    /// music for a while, which left the total right and the breakdown wrong — the
    /// failure §7.6's "one count" is meant to prevent, one heading down.
    func testAConvertedAudiobookKeepsItsKindInTheCount() {
        let book = Track(contentHash: hash(1), path: "Audiobooks/a.opus", bytes: 1_000,
                         format: .opus, sampleRate: 44_100, bitDepth: 16,
                         kind: .audiobooks)
        let plan = SyncPlanner.plan(library: [book],
                                    device: DeviceSnapshot(entries: [], freeBytes: 0))
        XCTAssertEqual(plan.items.map(\.action), [.convert(to: .alac)])
        XCTAssertEqual(plan.pendingCount, 1)
        XCTAssertEqual(plan.pendingByKind.map(\.kind), [.audiobooks])
        XCTAssertEqual(plan.pendingByKind.map(\.count), [1])
    }

    func testARemovalKeepsTheKindTheDeviceRecorded() {
        let held = DeviceEntry(sourceHash: hash(9), path: "Audiobooks/c.m4b",
                               bytes: 3_000, kind: .audiobooks)
        let plan = SyncPlanner.plan(library: [],
                                    device: DeviceSnapshot(entries: [held], freeBytes: 0))
        XCTAssertEqual(plan.pendingCount(of: .audiobooks), 1)
        XCTAssertEqual(plan.transfers.count, 0)
    }
}
