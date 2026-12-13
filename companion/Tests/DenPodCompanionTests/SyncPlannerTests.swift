// DenPod companion — the sync planner and queue at library scale.
//
// `PlannerTests` and `QueueTests` hold the sentences of §7.7 on small
// examples. This suite holds the arithmetic those examples imply at the
// size a real library reaches: a destination collision check that scans
// every path already admitted is O(N²) faster than the sync it feeds, and
// a queue that shifts its remainder on every completion is the same. The
// batches here are large enough that the quadratic versions are visibly
// slow, and every assertion is about the plan the linear versions should
// have produced — same items, same refusals, same held spellings.

import XCTest
@testable import DenPodCompanion

final class SyncPlannerTests: XCTestCase {

    // MARK: - helpers

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func track(_ value: Int, path: String, bytes: UInt64 = 1_000)
        -> Track
    {
        Track(contentHash: hash(value), path: path, bytes: bytes,
              format: .flac, sampleRate: 44_100, bitDepth: 16)
    }

    private func entry(_ value: Int, path: String, bytes: UInt64 = 1_000)
        -> DeviceEntry
    {
        DeviceEntry(sourceHash: hash(value), path: path, bytes: bytes)
    }

    private func snapshot(_ entries: [DeviceEntry],
                          free: UInt64 = 1_000_000_000) -> DeviceSnapshot
    {
        DeviceSnapshot(entries: entries, freeBytes: free)
    }

    // MARK: - the planner at scale

    /// 20,000 distinct destinations: every collision check misses, which is
    /// the worst case for a scan and the common case for a set. The elapsed
    /// bound is generous — it refuses only a planner that has fallen back
    /// to quadratic behaviour on any machine a sync might run on.
    func testLargeBatchPlannerAdmitsEveryDistinctDestination() {
        let count = 20_000
        let library = (0..<count).map {
            track($0, path: "Music/track-\($0).flac")
        }

        let start = Date()
        let plan = SyncPlanner.plan(library: library, device: snapshot([]))
        let elapsed = Date().timeIntervalSince(start)

        XCTAssertEqual(plan.items.count, count)
        XCTAssertEqual(plan.items.map(\.path),
                       (0..<count).map { "Music/track-\($0).flac" },
                       "the library's order survives 20,000 lines")
        XCTAssertTrue(plan.refusals.isEmpty)
        XCTAssertEqual(plan.requiredBytes, UInt64(count) * 1_000)
        XCTAssertLessThan(elapsed, 60,
                          "planning \(count) copies took \(elapsed) s")
        print("SCALE planner: \(count) copies planned in "
            + "\(String(format: "%.2f", elapsed)) s")
    }

    /// The collision the folded-path set exists for, at the far end of a
    /// large held set: the refusal names the first spelling the plan held,
    /// exactly as the linear scan's first match did.
    func testLargeBatchPlannerRefusesCaseVariantsAgainstHeldPaths() {
        let count = 5_000
        let held = (0..<count).map { entry($0, path: "Music/Kept-\($0).flac") }
        var library = (0..<count).map {
            track($0, path: "Music/Kept-\($0).flac")
        }
        library.append(track(90_001, path: "music/kept-0.flac", bytes: 2_000))
        library.append(track(90_002, path: "Music/Kept-4999.flac", bytes: 2_000))
        library.append(track(90_003, path: "Music/Fresh.flac", bytes: 2_000))

        let plan = SyncPlanner.plan(library: library, device: snapshot(held))

        XCTAssertEqual(plan.refusals, [
            .transferOntoHeldPath(heldPath: "Music/Kept-0.flac",
                                  path: "music/kept-0.flac"),
            .transferOntoHeldPath(heldPath: "Music/Kept-4999.flac",
                                  path: "Music/Kept-4999.flac"),
        ])
        XCTAssertEqual(plan.items.map(\.path), ["Music/Fresh.flac"],
                       "one refused line is not a refused plan")
        XCTAssertEqual(plan.requiredBytes, 2_000)
    }

    /// Two copies onto one folded destination, buried in a large batch: the
    /// earlier line keeps the path and the later is refused by its spelling.
    func testLargeBatchPlannerRefusesTheLaterOfTwoCopiesOntoOneDestination() {
        let count = 5_000
        var library = (0..<count).map {
            track($0, path: "Music/song-\($0).flac")
        }
        library.append(track(90_001, path: "MUSIC/SONG-2500.FLAC", bytes: 2_000))

        let plan = SyncPlanner.plan(library: library, device: snapshot([]))

        XCTAssertEqual(plan.items.count, count)
        XCTAssertEqual(plan.refusals, [
            .transferOntoHeldPath(heldPath: "Music/song-2500.flac",
                                  path: "MUSIC/SONG-2500.FLAC"),
        ])
        XCTAssertEqual(plan.requiredBytes, UInt64(count) * 1_000)
    }

    // MARK: - the queue at scale

    private func queuePlan(_ values: Range<Int>) -> SyncPlan {
        SyncPlan(
            items: values.map {
                PlanItem(action: .copy, sourceHash: hash($0),
                         path: "Music/\($0).flac", bytes: 100)
            },
            requiredBytes: 0, freedBytes: 0, unknownSizes: 0, freeBytes: 0)
    }

    /// 10,000 items through the head-index queue: in order, the one failed
    /// file retried once at the very back, and nothing left outstanding.
    func testLargeQueueDrainsInOrderWithTheRetryAtTheBack() {
        let count = 10_000
        var queue = SyncQueue(plan: queuePlan(0..<count))
        XCTAssertEqual(queue.outstanding, count)

        XCTAssertEqual(queue.next()?.path, "Music/0.flac")
        queue.complete(.failed)
        XCTAssertEqual(queue.outstanding, count,
                       "a failed item goes to the back, not out of the queue")

        let start = Date()
        var handedOut: [String] = []
        handedOut.reserveCapacity(count)
        while let next = queue.next() {
            handedOut.append(next.path)
            queue.complete(.succeeded)
        }
        let elapsed = Date().timeIntervalSince(start)

        let expected = (1..<count).map { "Music/\($0).flac" } + ["Music/0.flac"]
        XCTAssertEqual(handedOut, expected)
        XCTAssertTrue(queue.isFinished)
        XCTAssertEqual(queue.outstanding, 0)
        XCTAssertEqual(queue.completed, count)
        XCTAssertEqual(queue.attempted, count + 1, "one retry, handed out once more")
        XCTAssertTrue(queue.failures.isEmpty)
        XCTAssertLessThan(elapsed, 60,
                          "draining \(count) items took \(elapsed) s")
        print("SCALE queue: \(count) items drained in "
            + "\(String(format: "%.2f", elapsed)) s")
    }

    /// Every item failing twice at scale: each is tried exactly twice, listed
    /// once in the order the queue gave up on it, and the sync still finishes.
    func testLargeQueueFinishesWhenEveryItemFailsTwice() {
        let count = 2_000
        var queue = SyncQueue(plan: queuePlan(0..<count))

        var handedOut = 0
        while queue.next() != nil {
            handedOut += 1
            queue.complete(.failed)
        }

        XCTAssertEqual(handedOut, 2 * count)
        XCTAssertEqual(queue.attempted, 2 * count)
        XCTAssertEqual(queue.completed, 0)
        XCTAssertEqual(queue.failed.map(\.path),
                       (0..<count).map { "Music/\($0).flac" })
        XCTAssertTrue(queue.failures.allSatisfy {
            $0.attempts == SyncQueue.maxAttempts
        })
        XCTAssertTrue(queue.isFinished)
        XCTAssertEqual(queue.outstanding, 0)
    }
}
