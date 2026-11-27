// DenPod companion — one count, five kinds of thing (§7.6).
//
// §7.6:
//
//   "It then sums everything pending into one count in the bottom-left corner,
//    across music, games, settings, podcasts and audiobooks. Nothing is written
//    while that count grows; the person is free to change their mind."
//
// The count is the point of the connected state, so the kinds are not decoration:
// a library that showed music only would answer a smaller question than the one a
// person is asking before a large transfer ("how much is waiting?"). They are
// listed in the order §7.6 lists them, because that list is also the order the
// corner's breakdown is shown in when someone opens it.
//
// This module plans the three audio kinds. Games and settings are lines another
// plan contributes — the same `PlanItem` in the same `SyncPlan`, so the count has
// one arithmetic and not two.

import Foundation

/// The five kinds of thing a sync can carry, in §7.6's order.
public enum LibraryKind: String, CaseIterable, Hashable, Sendable {
    case music
    case games
    case settings
    case podcasts
    case audiobooks

    /// §7.6's order, kept as a property so the corner's breakdown and the design
    /// cannot drift apart.
    public static var designOrder: [LibraryKind] { allCases }

    /// The kinds this module builds lines for. The rest arrive from the plans
    /// that own them.
    public static var audioKinds: [LibraryKind] { [.music, .podcasts, .audiobooks] }
}
