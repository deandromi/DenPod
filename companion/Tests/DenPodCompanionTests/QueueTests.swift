// DenPod companion — §7.7's patience, tested as the state machine it is.
//
// "A file that fails goes once to the back of the queue and gets one last try.
// If it fails again the sync finishes anyway, and the failures are listed at the
// end." Three sentences, and each one is a case below.

import XCTest
@testable import DenPodCompanion

final class QueueTests: XCTestCase {

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func item(_ value: Int) -> PlanItem {
        PlanItem(action: .copy, sourceHash: hash(value),
                 path: "Music/\(value).flac", bytes: 100)
    }

    private func plan(_ values: [Int]) -> SyncPlan {
        SyncPlan(items: values.map(item), requiredBytes: 0, freedBytes: 0,
                 unknownSizes: 0, freeBytes: 0)
    }

    func testRunsInOrderAndFinishes() {
        var queue = SyncQueue(plan: plan([1, 2, 3]))

        XCTAssertEqual(queue.next()?.path, "Music/1.flac")
        queue.complete(.succeeded)
        XCTAssertEqual(queue.next()?.path, "Music/2.flac")
        queue.complete(.succeeded)
        XCTAssertEqual(queue.next()?.path, "Music/3.flac")
        queue.complete(.succeeded)

        XCTAssertTrue(queue.isFinished)
        XCTAssertEqual(queue.completed, 3)
        XCTAssertEqual(queue.attempted, 3)
        XCTAssertTrue(queue.failures.isEmpty)
        XCTAssertNil(queue.next())
    }

    /// The failure goes to the back, once, and the other files are not delayed.
    func testFailureGoesToTheBackOnce() {
        var queue = SyncQueue(plan: plan([1, 2, 3]))

        XCTAssertEqual(queue.next()?.path, "Music/1.flac")
        queue.complete(.failed)

        XCTAssertEqual(queue.next()?.path, "Music/2.flac")
        queue.complete(.succeeded)
        XCTAssertEqual(queue.next()?.path, "Music/3.flac")
        queue.complete(.succeeded)

        XCTAssertEqual(queue.next()?.path, "Music/1.flac", "the one last try")
        queue.complete(.succeeded)

        XCTAssertTrue(queue.isFinished)
        XCTAssertEqual(queue.completed, 3)
        XCTAssertTrue(queue.failures.isEmpty)
    }

    /// A second failure is final, and the sync finishes anyway.
    func testSecondFailureIsListedAndTheSyncFinishes() {
        var queue = SyncQueue(plan: plan([1, 2]))

        XCTAssertEqual(queue.next()?.path, "Music/1.flac")
        queue.complete(.failed)
        XCTAssertEqual(queue.next()?.path, "Music/2.flac")
        queue.complete(.succeeded)
        XCTAssertEqual(queue.next()?.path, "Music/1.flac")
        queue.complete(.failed)

        XCTAssertTrue(queue.isFinished)
        XCTAssertEqual(queue.completed, 1)
        XCTAssertEqual(queue.failed.map(\.path), ["Music/1.flac"])
        XCTAssertEqual(queue.failures.first?.attempts, SyncQueue.maxAttempts)
    }

    /// One broken file never holds the library hostage: the queue keeps handing
    /// out work after a failure, in the same pass.
    func testAFailureDoesNotStopTheQueue() {
        var queue = SyncQueue(plan: plan([1, 2, 3, 4]))

        _ = queue.next()
        queue.complete(.failed)
        var handedOut: [String] = []
        while let next = queue.next() {
            handedOut.append(next.path)
            queue.complete(.succeeded)
        }

        XCTAssertEqual(handedOut, ["Music/2.flac", "Music/3.flac",
                                   "Music/4.flac", "Music/1.flac"])
        XCTAssertTrue(queue.isFinished)
    }

    func testAskingTwiceWithoutAnsweringDoesNotHandOutTwice() {
        var queue = SyncQueue(plan: plan([1, 2]))

        XCTAssertEqual(queue.next()?.path, "Music/1.flac")
        XCTAssertNil(queue.next(), "an item is already in flight")
        queue.complete(.succeeded)
        XCTAssertEqual(queue.next()?.path, "Music/2.flac")
    }

    func testAnswerWithoutAQuestionIsIgnored() {
        var queue = SyncQueue(plan: plan([1]))

        queue.complete(.succeeded)
        XCTAssertEqual(queue.completed, 0)
        XCTAssertEqual(queue.next()?.path, "Music/1.flac")
    }

    func testEmptyPlanIsFinishedImmediately() {
        var queue = SyncQueue(plan: plan([]))
        XCTAssertTrue(queue.isFinished)
        XCTAssertEqual(queue.outstanding, 0)
        XCTAssertNil(queue.next())
    }
}
