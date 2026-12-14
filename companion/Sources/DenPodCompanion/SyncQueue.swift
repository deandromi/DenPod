// DenPod companion — §7.7's patience, as a queue.
//
// "A file that fails goes once to the back of the queue and gets one last try.
// If it fails again the sync finishes anyway, and the failures are listed at the
// end. One broken file never holds the library hostage."
//
// That is a state machine and it is smaller than the transfer it drives, which is
// why it lives here: the app's sync control only has to ask for the next item and
// report what happened, and the policy — one retry, never block, list the
// failures — cannot be forgotten in a `catch` block somewhere. It is also the part
// of an interrupted sync that is testable without a cable (§7.7's "interruption
// resumes" is the plan being recomputed, not a saved queue).
//
// It is not thread-safe and does not pretend to be: §7.7's sync is one queue with
// conversions filling gaps, and the one thread that owns the queue is the app's.

/// What happened to the item the queue handed out.
public enum SyncOutcome: Equatable, Sendable {
    case succeeded
    case failed
}

public struct SyncQueue: Sendable {

    /// A file that failed twice, kept so the sync can list it when it is done.
    public struct Failure: Equatable, Sendable {
        public let item: PlanItem
        public let attempts: Int
    }

    /// §7.7 gives a failed file one last try: two attempts, and the second failure
    /// is final.
    static let maxAttempts = 2

    private struct Pending: Sendable {
        let item: PlanItem
        var attempted: Bool
    }

    private var pending: [Pending]
    /// Index of the next item to hand out. Advancing the head is O(1);
    /// `removeFirst()` would shift every remaining element on each
    /// completion, making a whole sync O(N²).
    private var pendingHead = 0
    private var inFlight: Bool
    private var cancelled = false
    public private(set) var failures: [Failure]
    public private(set) var completed: Int
    public private(set) var attempted: Int

    public init(plan: SyncPlan) {
        self.pending = plan.items.map { Pending(item: $0, attempted: false) }
        self.pendingHead = 0
        self.inFlight = false
        self.failures = []
        self.completed = 0
        self.attempted = 0
    }

    /// Was this queue cancelled?
    public var wasCancelled: Bool { cancelled }

    /// Alias for `wasCancelled`, matching `SyncReport.cancelled`.
    public var isCancelled: Bool { cancelled }

    /// How many items are still to be handed out, including retries.
    public var outstanding: Int { pending.count - pendingHead }

    /// Everything has run: nothing is left and nothing is in flight. A
    /// cancelled queue is finished immediately; its abandoned items are neither
    /// retried nor reported as file failures.
    public var isFinished: Bool { cancelled || (outstanding == 0 && !inFlight) }

    /// Cancel the sync. Nothing else is handed out, an in-flight item's late
    /// outcome is ignored rather than corrupting the counters or scheduling a
    /// retry, and everything already completed or failed stays reported.
    ///
    /// Cancellation is not a file failure (§7.7's retry is for a broken file,
    /// not for a person pressing Stop or unplugging the cable), so the item
    /// abandoned in flight is not appended to `failures` and `completed` only
    /// counts work that finished before the cancel.
    public mutating func cancel() {
        guard !cancelled else { return }
        cancelled = true
        pending.removeAll(keepingCapacity: false)
        pendingHead = 0
        inFlight = false
    }

    /// The next thing to do, or nil when the sync is over or cancelled.
    ///
    /// Asking twice without answering is a programming error rather than an
    /// empty queue, so the second call returns nil and changes nothing: the
    /// caller has lost an item, and finishing one item short is worse than
    /// stopping.
    public mutating func next() -> PlanItem? {
        guard !cancelled, !inFlight, pendingHead < pending.count else {
            return nil
        }
        inFlight = true
        attempted += 1
        return pending[pendingHead].item
    }

    /// Answer for the item `next()` handed out. Ignored when nothing is in
    /// flight or after `cancel()`, so a late callback from a cancelled transfer
    /// cannot corrupt the order of what is left.
    public mutating func complete(_ outcome: SyncOutcome) {
        guard !cancelled, inFlight, pendingHead < pending.count else { return }
        var current = pending[pendingHead]
        pendingHead += 1
        inFlight = false

        switch outcome {
        case .succeeded:
            completed += 1
        case .failed:
            if current.attempted {
                // One last try is what `attempted` records; a second failure is
                // final, and §7.7 says the sync finishes anyway.
                failures.append(Failure(item: current.item,
                                        attempts: Self.maxAttempts))
            } else {
                // To the back, once. Appending past the head keeps the
                // retry behind everything still outstanding.
                current.attempted = true
                pending.append(current)
            }
        }

        if pendingHead == pending.count {
            // Nothing is outstanding: drop the consumed prefix so a long
            // sync does not retain every item it already handed out. Each
            // element is dropped once, so this stays amortised O(1) per item.
            pending.removeAll(keepingCapacity: false)
            pendingHead = 0
        }
    }

    /// Everything the sync could not do, in the order it gave up on them.
    public var failed: [PlanItem] { failures.map(\.item) }
}
