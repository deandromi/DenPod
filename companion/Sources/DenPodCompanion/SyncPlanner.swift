// DenPod companion — the arithmetic of §7.7, in one pure function.
//
// Everything the sync decides comes out of here: what is already there, what is
// sent as it is, what is reduced, what is converted, what is removed, what a
// rename costs (nothing), how much room the plan needs, and the count §7.6 puts
// in the corner. Nothing in this file touches a disk, a window or a GPU, which
// is what makes it testable and what makes "everything is calculated before
// anything starts" a fact of the type rather than a promise about the code.

import Foundation

public enum SyncPlanner {

    /// Decide a whole sync.
    ///
    /// - Parameters:
    ///   - library: the Mac's library, in the order it should be written (§9.11:
    ///     albums contiguous, in play order). The plan keeps that order inside
    ///     each group of actions.
    ///   - device: what the device holds and how much room is left.
    ///   - transformedBytes: for tracks whose [`Transformation`] is not
    ///     `.none`, what the rewritten file will occupy. A missing entry means
    ///     the size is not known yet, and the plan says so rather than guess.
    public static func plan(library: [Track],
                            device: DeviceSnapshot,
                            transformedBytes: [ContentHash: UInt64] = [:])
        -> SyncPlan
    {
        // One entry per source hash. A second device file claiming the same
        // source is a leftover of an interrupted sync, and leaving it there would
        // make the device hold two of one track — so it is removed rather than
        // silently preferred.
        var bySource: [ContentHash: DeviceEntry] = [:]
        var duplicates: [DeviceEntry] = []
        for entry in device.entries {
            if bySource[entry.sourceHash] == nil {
                bySource[entry.sourceHash] = entry
            } else {
                duplicates.append(entry)
            }
        }

        var copies: [PlanItem] = []
        var reductions: [PlanItem] = []
        var conversions: [PlanItem] = []
        var renames: [PlanItem] = []

        for track in library {
            if let held = bySource.removeValue(forKey: track.contentHash) {
                // §7.7: the content is what identifies a track, so a different
                // path is a move and not a transfer.
                if held.path != track.path {
                    renames.append(PlanItem(action: .rename(from: held.path),
                                             sourceHash: track.contentHash,
                                             path: track.path, bytes: nil,
                                             kind: track.kind))
                }
                continue
            }

            switch track.transformation {
            case .none:
                copies.append(PlanItem(action: .copy,
                                       sourceHash: track.contentHash,
                                       path: track.path, bytes: track.bytes,
                                       kind: track.kind))
            case let .reduce(rate, depth):
                reductions.append(PlanItem(action: .reduce(rate: rate,
                                                           depth: depth),
                                            sourceHash: track.contentHash,
                                            path: track.path,
                                            bytes: transformedBytes[track.contentHash],
                                            kind: track.kind))
            case let .convert(target):
                conversions.append(PlanItem(action: .convert(to: target),
                                             sourceHash: track.contentHash,
                                             path: track.path,
                                             bytes: transformedBytes[track.contentHash]))
            }
        }

        // Whatever the device still holds was not consumed by a library track:
        // the library does not have it any more, or it is a duplicate.
        var removals: [PlanItem] = []
        var freed: UInt64 = 0
        for entry in bySource.values.sorted(by: { $0.path < $1.path }) + duplicates {
            removals.append(PlanItem(action: .remove, sourceHash: entry.sourceHash,
                                      path: entry.path, bytes: 0,
                                      kind: entry.kind))
            freed += entry.bytes
        }

        // §7.7: "Playable files go first; the queue is then topped up as
        // conversions finish." The order here is that sentence, with the two
        // actions that move no data after the ones that do.
        let items = copies + reductions + conversions + renames + removals

        var required: UInt64 = 0
        var unknown = 0
        for item in items where item.transfers {
            if let bytes = item.bytes {
                required += bytes
            } else {
                unknown += 1
            }
        }

        return SyncPlan(items: items, requiredBytes: required, freedBytes: freed,
                        unknownSizes: unknown, freeBytes: device.freeBytes)
    }
}
