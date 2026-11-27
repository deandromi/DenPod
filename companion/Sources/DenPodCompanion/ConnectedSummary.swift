// DenPod companion — §7.6's connected state, as data.
//
// §7.6:
//
//   "It then sums everything pending into one count in the bottom-left corner,
//    across music, games, settings, podcasts and audiobooks. Nothing is written
//    while that count grows; the person is free to change their mind."
//
// The screens are frozen (§3.2), so this file draws nothing and chooses no corner.
// It is the number that corner will show, the breakdown behind it, and the
// refusals that belong beside it, made as a value before there is anywhere to put
// them. A number that exists only inside a view is a number that cannot be tested,
// cannot be checked against the plan it describes, and grows a second arithmetic
// the first time a view needs a total.
//
// Two rules are load-bearing:
//
//  1. **It is computed from the plan, and it does not count anything itself.**
//     Every field comes from `SyncPlan`, so the corner and the queue cannot
//     disagree about what is waiting, and there is exactly one arithmetic (§3.1.2
//     of the repository rules, applied to a count). A plan is a value and building
//     a summary writes nothing, which is what makes §7.6's "nothing is written
//     while that count grows" a property of the type instead of a promise about
//     the code.
//  2. **A refusal travels beside the count, never inside it.** §7.6 asks "how much
//     is waiting?", and a refused line is not waiting: pressing the button would
//     not change it. Counting it would overstate the work the press does; dropping
//     it would hide that something the person asked for is not going to happen.
//     It is a third list, the same `PlanRefusal` the plan and the report already
//     keep, so there is one vocabulary for it and not two.

/// What the connected state shows before the press.
///
/// One count over everything pending, the same count split by kind, and the lines
/// the plan declined — the answer to §7.6's question with the one thing that
/// question would otherwise hide kept next to it.
///
/// It has no initialiser that takes the parts apart. The only way to make one is
/// from a `SyncPlan`, so a summary whose breakdown does not sum to its count
/// cannot be built in the first place.
public struct ConnectedSummary: Equatable, Sendable {
    /// One row of the breakdown: a kind of thing, and how many of its lines are
    /// waiting.
    public struct KindCount: Equatable, Hashable, Sendable {
        public let kind: LibraryKind
        public let count: Int

        public init(kind: LibraryKind, count: Int) {
            self.kind = kind
            self.count = count
        }
    }

    /// §7.6's one number: everything pending, summed across the kinds the plan
    /// carries. It is `SyncPlan.pendingCount` unchanged, removals and renames
    /// included, because the press performs them too.
    public let pendingCount: Int

    /// The same number split by kind, in §7.6's own order (music, games, settings,
    /// podcasts, audiobooks), with the kinds that have nothing pending omitted. The
    /// counts here always sum to `pendingCount`; that is not a test of this file
    /// but a consequence of both coming from the plan.
    public let pendingByKind: [KindCount]

    /// The lines the planner declined, unchanged and in the plan's order: each one
    /// is a fact about what can not happen, and §7.6's count is only honest if it
    /// is shown beside the number rather than folded into it.
    public let refusals: [PlanRefusal]

    /// Summarise one plan. Nothing here reads the device, the disk or the library:
    /// the plan already did, and this is the reading of its answer.
    public init(plan: SyncPlan) {
        pendingCount = plan.pendingCount
        pendingByKind = plan.pendingByKind.map {
            KindCount(kind: $0.kind, count: $0.count)
        }
        refusals = plan.refusals
    }

    /// Is there anything for the press to do? A plan that is empty is what a second
    /// sync in a row must produce (§7.7), and it is a summary with a zero count and
    /// an empty breakdown — not five zero rows.
    public var isEmpty: Bool { pendingCount == 0 }
}
