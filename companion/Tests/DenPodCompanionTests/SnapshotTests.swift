// DenPod companion — the device as the next plan sees it, after one run.
//
// `SyncReport.placed` is what one run wrote, not the whole volume: an incremental
// sync (§7.7) leaves every file it did not name exactly where it was, and none of
// those files is in the report. The merge that puts the two back together is the
// seam between a finished run and the next plan, so it is tested as arithmetic:
// the report corrects the device it was handed, and a failed line corrects nothing.
//
// The last case is the one that matters to a person: the merged snapshot is what
// makes a second sync a comparison against the device rather than a re-transfer of
// everything the first sync did not mention.

import XCTest
@testable import DenPodCompanion

final class SnapshotTests: XCTestCase {

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func entry(_ value: Int, path: String, bytes: UInt64 = 1_000,
                       kind: LibraryKind = .music) -> DeviceEntry {
        DeviceEntry(sourceHash: hash(value), path: path, bytes: bytes, kind: kind)
    }

    private func item(_ value: Int, path: String, action: Action = .copy,
                      bytes: UInt64? = 1_000, kind: LibraryKind = .music) -> PlanItem {
        PlanItem(action: action, sourceHash: hash(value), path: path,
                 bytes: bytes, kind: kind)
    }

    private func report(_ lines: [(PlanItem, SyncItemResult)],
                        refusal: SyncRefusal? = nil) -> SyncReport {
        SyncReport(refusal: refusal,
                   entries: lines.map { SyncReport.Entry(item: $0.0, result: $0.1) })
    }

    // MARK: - what the run did not touch

    func testTheMergeKeepsTheFilesTheRunDidNotName() {
        let kept = [entry(1, path: "Music/a.flac"),
                    entry(2, path: "Music/b.flac", bytes: 2_000)]
        let added = item(3, path: "Music/c.flac")
        let report = report([(added, .copied(bytes: 7))])

        // The report alone is one file; the volume holds three. That difference is
        // the whole reason the merge exists.
        XCTAssertEqual(report.placed.map(\.path), ["Music/c.flac"])

        let snapshot = report.deviceSnapshot(keeping: kept, freeBytes: 5_000)

        XCTAssertEqual(snapshot.freeBytes, 5_000)
        XCTAssertEqual(snapshot.entries.map(\.path),
                       ["Music/a.flac", "Music/b.flac", "Music/c.flac"])
        XCTAssertEqual(snapshot.entries.map(\.sourceHash),
                       [hash(1), hash(2), hash(3)])
        // The untouched entry keeps what was measured on the device, and the new
        // one carries the size this run measured rather than the plan's estimate.
        XCTAssertEqual(snapshot.entries.map(\.bytes), [1_000, 2_000, 7])
    }

    // MARK: - what the run took away

    func testASuccessfulRemovalDoesNotComeBackInTheSnapshot() {
        let kept = [entry(1, path: "Music/a.flac"),
                    entry(2, path: "Music/b.flac")]
        let removal = item(2, path: "Music/b.flac", action: .remove, bytes: 0)

        let snapshot = report([(removal, .removed(bytes: 2_000))])
            .deviceSnapshot(keeping: kept, freeBytes: 5_000)

        // A removal is defined by the end state, and the merged snapshot is what
        // the next plan is computed from: if the entry survived, the next plan
        // would propose the same removal forever.
        XCTAssertEqual(snapshot.entries.map(\.path), ["Music/a.flac"])
        XCTAssertEqual(snapshot.entries.map(\.sourceHash), [hash(1)])
    }

    func testARenameLeavesTheNewPathAndNotTheOldOne() {
        let kept = [entry(1, path: "Music/old name.flac")]
        let from = "Music/old name.flac"
        let rename = item(1, path: "Music/new name.flac",
                          action: .rename(from: from), bytes: nil)

        let snapshot = report([(rename, .renamed(from: from, bytes: 1_234))])
            .deviceSnapshot(keeping: kept, freeBytes: 5_000)

        XCTAssertEqual(snapshot.entries.map(\.path), ["Music/new name.flac"])
        XCTAssertEqual(snapshot.entries.map(\.bytes), [1_234])
        XCTAssertEqual(snapshot.entries.map(\.sourceHash), [hash(1)])
    }

    // MARK: - what the run did not do

    func testAFailedLineLeavesExactlyWhatTheDeviceKept() {
        let kept = [entry(1, path: "Music/a.flac")]
        let failedCopy = item(2, path: "Music/b.flac")
        let failedRemoval = item(1, path: "Music/a.flac", action: .remove, bytes: 0)

        let snapshot = report([
            (failedCopy, .failed(.notPrepared(reason: nil))),
            (failedRemoval, .failed(.io(reason: "the disk said no"))),
        ]).deviceSnapshot(keeping: kept, freeBytes: 5_000)

        // §7.7's "interruption resumes" recomputes from the device, so a failure
        // must not be recorded as something that happened: the file is still there
        // with the size it had, and nothing is there at the path that failed.
        XCTAssertEqual(snapshot.entries.map(\.path), ["Music/a.flac"])
        XCTAssertEqual(snapshot.entries.map(\.bytes), [1_000])
    }

    // MARK: - the point

    /// After a run that added one track to a volume holding two, the next plan is
    /// computed from the merge and finds nothing to do — §7.7's incremental sync.
    /// Computed from `placed` alone it would copy the untouched two again, which is
    /// the full transfer the section refuses.
    func testTheMergedSnapshotMakesASecondPlanSeeTheWholeDevice() {
        let a = entry(1, path: "Music/a.flac")
        let b = entry(2, path: "Music/b.flac")
        let added = item(3, path: "Music/c.flac")
        let report = report([(added, .copied(bytes: 7))])

        let merged = report.deviceSnapshot(keeping: [a, b], freeBytes: 1_000_000)
        let libraryTracks = zip([1, 2, 3],
                                ["Music/a.flac", "Music/b.flac", "Music/c.flac"])
            .map { value, path in
                Track(contentHash: hash(value), path: path, bytes: 1_000,
                      format: .flac, sampleRate: 44_100, bitDepth: 16)
            }

        let mergedPlan = SyncPlanner.plan(library: libraryTracks, device: merged)
        XCTAssertTrue(mergedPlan.isEmpty,
                      "everything the device holds was seen, so nothing is pending")

        let fromPlacedOnly = SyncPlanner.plan(
            library: libraryTracks,
            device: DeviceSnapshot(entries: report.placed, freeBytes: 1_000_000))
        XCTAssertEqual(fromPlacedOnly.pendingCount, 2,
                       "the two untouched files are exactly what a placed-only reader loses")
    }
}
