// DenPod companion — §7.6's connected state, as the tests see it.
//
// The cases are the arithmetic consequences of the section:
//
//   * one plan that carries more than one kind sums into one count, and the
//     breakdown beside it still sums back to that count, in §7.6's order;
//   * a plan with nothing to do counts zero and has no rows, not five zeroes;
//   * a refusal is carried beside the count and is not counted, because the press
//     would not perform it;
//   * a second, changed plan produces its own summary — the first one is a value,
//     not a view onto the latest plan, and no refusal is carried over.
//
// The count itself is proved in `CountTests`; these cases are about the connected
// summary being the value the corner can show, and they deliberately do not
// re-count anything: if the summary and the plan could disagree, the tests would
// be checking a second arithmetic.

import XCTest
@testable import DenPodCompanion

final class ConnectedSummaryTests: XCTestCase {

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func line(_ value: Int, kind: LibraryKind,
                      action: Action = .copy) -> PlanItem {
        PlanItem(action: action, sourceHash: hash(value),
                 path: "Music/\(value).flac", bytes: 1_000, kind: kind)
    }

    private func plan(_ items: [PlanItem], freeBytes: UInt64 = 10_000,
                      refusals: [PlanRefusal] = []) -> SyncPlan {
        let required = items.reduce(UInt64(0)) { $0 + ($1.bytes ?? 0) }
        return SyncPlan(items: items, requiredBytes: required, freedBytes: 0,
                        unknownSizes: 0, freeBytes: freeBytes, refusals: refusals)
    }

    // MARK: - one count, the breakdown beside it

    func testOnePlanAcrossKindsSumsIntoOneCountWithTheBreakdownIntact() {
        let plan = plan([
            line(1, kind: .music),
            line(2, kind: .games, action: .remove),
            line(3, kind: .podcasts),
            line(4, kind: .audiobooks),
            line(5, kind: .audiobooks),
        ])

        let summary = ConnectedSummary(plan: plan)

        XCTAssertEqual(summary.pendingCount, 5)
        // §7.6's order, and settings — which has nothing pending — is absent
        // rather than a zero row.
        XCTAssertEqual(summary.pendingByKind.map(\.kind),
                       [.music, .games, .podcasts, .audiobooks])
        XCTAssertEqual(summary.pendingByKind.map(\.count), [1, 1, 1, 2])
        XCTAssertEqual(summary.pendingByKind.reduce(0) { $0 + $1.count },
                       summary.pendingCount)
        XCTAssertFalse(summary.isEmpty)
    }

    func testTheSummaryIsThePlansOwnCount() {
        let plan = plan([line(1, kind: .music), line(2, kind: .podcasts)])
        let summary = ConnectedSummary(plan: plan)
        XCTAssertEqual(summary.pendingCount, plan.pendingCount)
        XCTAssertEqual(summary.pendingByKind.map(\.kind),
                       plan.pendingByKind.map(\.kind))
        XCTAssertEqual(summary.pendingByKind.map(\.count),
                       plan.pendingByKind.map(\.count))
    }

    // MARK: - nothing waiting

    func testAPlanWithNothingPendingCountsZero() {
        let summary = ConnectedSummary(plan: plan([]))
        XCTAssertEqual(summary.pendingCount, 0)
        XCTAssertTrue(summary.pendingByKind.isEmpty)
        XCTAssertTrue(summary.refusals.isEmpty)
        XCTAssertTrue(summary.isEmpty)
    }

    // MARK: - a refusal is beside the number, not inside it

    func testARefusalIsCarriedBesideTheCountAndIsNotCounted() {
        let refusal = PlanRefusal.caseOnlyRename(heldPath: "Music/A.flac",
                                                 path: "Music/a.flac")
        let plan = plan([line(1, kind: .music)], refusals: [refusal])

        let summary = ConnectedSummary(plan: plan)

        // The press would copy the one line and change nothing about the refused
        // one, so the count is one and the refusal is the second fact.
        XCTAssertEqual(summary.pendingCount, 1)
        XCTAssertEqual(summary.refusals, [refusal])
        XCTAssertEqual(summary.refusals, plan.refusals)
    }

    func testAZeroCountStillCarriesWhatWillNotHappen() {
        let refusal = PlanRefusal.caseOnlyRename(heldPath: "Music/A.flac",
                                                 path: "Music/a.flac")
        let summary = ConnectedSummary(plan: plan([], refusals: [refusal]))

        XCTAssertEqual(summary.pendingCount, 0)
        XCTAssertTrue(summary.pendingByKind.isEmpty)
        XCTAssertEqual(summary.refusals, [refusal])
        XCTAssertTrue(summary.isEmpty,
                      "nothing is waiting; the refusal says why one thing is not")
    }

    /// The refusal is a vocabulary, not one case: the summary carries every
    /// reason the plan kept, in the plan's order, and still counts only the work
    /// the press would perform. A second reason kind is a second fact beside the
    /// number, not a reason to change the number.
    func testASecondReasonKindIsCarriedBesideTheCountAndNotCounted() {
        let copy = PlanRefusal.transferOntoHeldPath(heldPath: "Music/Held.flac",
                                                    path: "Music/held.flac")
        let rename = PlanRefusal.caseOnlyRename(heldPath: "Music/A.flac",
                                                path: "Music/a.flac")
        let plan = plan([line(1, kind: .music)], refusals: [copy, rename])

        let summary = ConnectedSummary(plan: plan)

        XCTAssertEqual(summary.pendingCount, 1)
        XCTAssertEqual(summary.refusals, [copy, rename])
        XCTAssertEqual(summary.refusals, plan.refusals)
    }

    // MARK: - a second plan, a second summary

    func testASecondChangedPlanRecomputesItsOwnCountAndRefusals() {
        let refusal = PlanRefusal.caseOnlyRename(heldPath: "Music/A.flac",
                                                 path: "Music/a.flac")
        let first = ConnectedSummary(plan: plan([
            line(1, kind: .music),
            line(2, kind: .podcasts),
        ], refusals: [refusal]))

        let second = ConnectedSummary(plan: plan([
            line(3, kind: .audiobooks),
        ]))

        XCTAssertEqual(first.pendingCount, 2)
        XCTAssertEqual(second.pendingCount, 1)
        XCTAssertEqual(second.pendingByKind.map(\.kind), [.audiobooks])
        XCTAssertEqual(second.pendingByKind.map(\.count), [1])
        XCTAssertTrue(second.refusals.isEmpty,
                      "the refusals belong to the plan that made them")
        // The earlier summary is a value, not a view onto the latest plan.
        XCTAssertEqual(first.pendingCount, 2)
        XCTAssertEqual(first.refusals, [refusal])
    }

    // MARK: - a plan the planner really made

    /// The summary is only worth anything if it summarises the plan the app will
    /// press, so one case goes through `SyncPlanner` rather than building items by
    /// hand: two kinds pending, one line the volume refuses, and one removal.
    func testAPlannedSyncSummarisesWithItsKindsAndItsRefusal() {
        let held = DeviceEntry(sourceHash: self.hash(9), path: "Music/Held.flac",
                               bytes: 1_000)
        let kept = DeviceEntry(sourceHash: self.hash(10), path: "Audiobooks/old.m4b",
                               bytes: 2_000, kind: .audiobooks)
        let music = Track(contentHash: self.hash(11), path: "Music/a.flac",
                          bytes: 1_000, format: .flac, sampleRate: 44_100,
                          bitDepth: 16)
        let podcast = Track(contentHash: self.hash(12), path: "Podcasts/b.m4a",
                            bytes: 1_000, format: .aacLC, sampleRate: 44_100,
                            bitDepth: 16, kind: .podcasts)
        let recased = Track(contentHash: held.sourceHash, path: "Music/held.flac",
                            bytes: 1_000, format: .flac, sampleRate: 44_100,
                            bitDepth: 16)

        let plan = SyncPlanner.plan(library: [music, podcast, recased],
                                    device: DeviceSnapshot(entries: [held, kept],
                                                           freeBytes: 100_000))
        let summary = ConnectedSummary(plan: plan)

        // Two copies, one removal, one refused rename: the removal is pending work
        // and the refusal is not.
        XCTAssertEqual(summary.pendingCount, 3)
        XCTAssertEqual(summary.pendingByKind.map(\.kind),
                       [.music, .podcasts, .audiobooks])
        XCTAssertEqual(summary.pendingByKind.map(\.count), [1, 1, 1])
        XCTAssertEqual(summary.refusals.count, 1)
        if case .caseOnlyRename(heldPath: "Music/Held.flac", path: "Music/held.flac")
            = summary.refusals[0] {} else {
            XCTFail("the refusal lost its reason on the way to the summary")
        }
    }
}
