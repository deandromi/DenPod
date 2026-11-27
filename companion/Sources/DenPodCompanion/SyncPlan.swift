// DenPod companion — what a sync is going to do, before it does any of it.
//
// §7.7's second paragraph is the whole reason this type exists: "Everything is
// calculated before anything starts. What will fit, what will be reduced in
// quality, what the device already has, and what will be converted. If it does
// not fit, the app says so before the transfer with a number."
//
// So a plan is a value, not a stream: nothing here can start a transfer, and the
// app's sync control is what turns one into work. That separation is also what
// makes §7.6's count honest — the number in the corner is `pendingCount`, not an
// estimate that grows as the app discovers more.

/// One thing a sync will do.
public enum Action: Equatable, Sendable {
    /// Send the file as it is.
    case copy

    /// Send it rewritten in the same container, fewer bits or a lower rate
    /// (§7.7, §11.5, §11.6).
    case reduce(rate: UInt32?, depth: UInt16?)

    /// Send it in a container the device decodes (§11.3).
    case convert(to: AudioFormat)

    /// The device already has this content under another name. No transfer: the
    /// file is moved, and §7.7's "a renamed file is not a new transfer" is kept.
    case rename(from: String)

    /// The device holds it and the library does not.
    case remove
}

/// One line of a plan.
public struct PlanItem: Equatable, Sendable {
    public let action: Action

    /// The library file this line is about. For a removal it is the source hash
    /// from the device's record, which is the only handle the library no longer
    /// has.
    public let sourceHash: ContentHash

    /// Where it ends up on the music volume, `/`-separated, no leading slash.
    public let path: String

    /// What it will occupy on the device once the action is done, or nil when
    /// the transformation's size is not known yet.
    ///
    /// This is nil rather than a guess on purpose (§14.2): a reduction's output
    /// size is a property of the encoder and the material, and no one has
    /// measured it. A plan that guessed would put a made-up number in front of a
    /// person at the exact moment they are deciding whether to press the button.
    public let bytes: UInt64?

    /// Which of §7.6's five kinds this line belongs to. It exists for the count,
    /// not for the transfer: the same line moves the same bytes either way, but
    /// the corner's number has to answer for everything that is waiting, and a
    /// breakdown that cannot be summed back to that number is a second truth.
    public let kind: LibraryKind

    public init(action: Action, sourceHash: ContentHash, path: String,
                bytes: UInt64?, kind: LibraryKind = .music) {
        self.action = action
        self.sourceHash = sourceHash
        self.path = path
        self.bytes = bytes
        self.kind = kind
    }

    /// Does this line move data onto the device?
    public var transfers: Bool {
        switch action {
        case .copy, .reduce, .convert: return true
        case .rename, .remove: return false
        }
    }
}

/// Whether the plan fits, and the number §7.7 asks for when it does not.
public enum Fit: Equatable, Sendable {
    /// Everything fits, with this much room left over.
    case fits(spareBytes: UInt64)

    /// Too much by this many bytes: *"this is 14 GB too much"*.
    case exceeds(bytes: UInt64)

    /// Some output sizes are not known, so no claim is made. `spareBytes` is
    /// what is left after the transfers whose size is known, which may be
    /// negative when those alone overflow.
    case unknown(spareBytes: Int64, unknownSizes: Int)

    public var doesFit: Bool {
        if case .fits = self { return true }
        return false
    }
}

/// A line the planner declined to put in the plan, and the reason it gives.
///
/// This is not a failure: nothing was attempted, so nothing can fail. It is the
/// plan's own record that one line of the arithmetic did not become work, kept so
/// that the app can say so instead of the line vanishing (§7.7's "everything is
/// calculated before anything starts" is only honest if the calculation can name
/// what it dropped).
public enum PlanRefusal: Equatable, Sendable {
    /// The device already holds this content, and the path the library asks for is
    /// the path it holds under a different case — `Music/A.flac` for
    /// `Music/a.flac`.
    ///
    /// The music volume is HFS+ (§9.4), which resolves paths case-insensitively,
    /// so the two spellings are one file. `SyncExecutor` resolves the destination
    /// onto the source and refuses with `destinationOccupied` — correctly, because
    /// there is no second file to move onto. A plan that emitted the rename would
    /// therefore produce a failure for a track that is already correct on the
    /// device, which is a lie in §7.7's failure list. So the planner refuses it
    /// here, by name, and the device keeps the spelling it has.
    ///
    /// `heldPath` is what the device holds; `path` is what the library asks for.
    case caseOnlyRename(heldPath: String, path: String)

    /// A transfer whose destination the volume resolves onto a path this plan
    /// still holds when the transfer would run.
    ///
    /// The plan runs every transfer before every rename (`items`), so the file a
    /// rename is about to move is still on the volume while the copies, reductions
    /// and conversions write. The music volume is HFS+ (§9.4) and resolves paths
    /// case-insensitively, so a copy to `Music/a.flac` writes the file held at
    /// `Music/A.flac`: it truncates the file the rename is about to move, and the
    /// rename then reads content that is not the track it was told to move. The
    /// truncation itself was a successful write, so the loss is silent until the
    /// rename fails its hash check, and by then the original bytes are gone.
    ///
    /// The line is refused, not reordered. The plan's order is what makes `fit` a
    /// true running balance (§7.7's removals-first arithmetic), so the later line
    /// gives way by name and the rest of the plan runs. Unlike `caseOnlyRename`,
    /// this costs one sync and not the line: once the rename has moved the held
    /// file, the path is free and the next plan sends it.
    ///
    /// The same reason covers the other shape of a folded destination: two
    /// transfers whose paths the volume resolves as one file cannot both exist,
    /// and the later one would truncate what the earlier one wrote. The earlier
    /// line keeps the path; the later one is refused.
    ///
    /// `heldPath` is the path the plan holds — a device file a library track
    /// keeps, a rename's source, or the destination of an earlier transfer;
    /// `path` is what the refused line asked for. A removal is not in this set:
    /// removals run first and vacate their paths, which is why the plan keeps
    /// them in front.
    case transferOntoHeldPath(heldPath: String, path: String)
}

/// A whole sync, decided in one go.
public struct SyncPlan: Sendable {
    /// In the order the sync should run them, and the order is load-bearing: every
    /// removal precedes every transfer.
    ///
    /// That is what makes `fit` a true statement rather than a hope. `fit`
    /// subtracts `freedBytes`, and a byte is only free once the removal that gives
    /// it back has run; a plan that counted a removal and then copied before it
    /// would run out of room halfway, which is the one thing §7.7 says a sync never
    /// does. Transfers that move no data — renames — sit after the ones that do,
    /// as §7.7's "playable files go first" puts them.
    public let items: [PlanItem]

    /// Lines the planner refused, with the reason. They are not in `items`: a
    /// refused line is not pending work, because pressing the button would change
    /// nothing. They are also not silent.
    public let refusals: [PlanRefusal]

    /// Bytes the transfers will occupy, over the lines whose size is known.
    public let requiredBytes: UInt64

    /// Bytes the removals give back. They are given back before the transfers
    /// begin: see `items`.
    public let freedBytes: UInt64

    /// How many transfer lines have no size yet.
    public let unknownSizes: Int

    /// Free bytes on the device's music volume when the plan was made.
    public let freeBytes: UInt64

    public init(items: [PlanItem], requiredBytes: UInt64, freedBytes: UInt64,
                unknownSizes: Int, freeBytes: UInt64,
                refusals: [PlanRefusal] = []) {
        self.items = items
        self.refusals = refusals
        self.requiredBytes = requiredBytes
        self.freedBytes = freedBytes
        self.unknownSizes = unknownSizes
        self.freeBytes = freeBytes
    }

    /// §7.6's one number in the corner: everything pending, summed across the
    /// five kinds. A removal is pending work too — the press performs it — so it
    /// is counted; a number that left removals out would disagree with the queue
    /// the person is about to run. A refused line is not counted, because the
    /// press would not change it: it is in `refusals`, where it has a name.
    public var pendingCount: Int { items.count }

    /// The same number, for one kind. The parts must sum back to the whole, and
    /// the suite says so.
    public func pendingCount(of kind: LibraryKind) -> Int {
        items.reduce(0) { $0 + ($1.kind == kind ? 1 : 0) }
    }

    /// The count per kind, in §7.6's order, with the kinds that have nothing
    /// pending omitted — so an empty breakdown is an empty list and not five
    /// zeroes.
    public var pendingByKind: [(kind: LibraryKind, count: Int)] {
        LibraryKind.designOrder.compactMap { kind in
            let count = pendingCount(of: kind)
            return count == 0 ? nil : (kind, count)
        }
    }

    public var transfers: [PlanItem] { items.filter(\.transfers) }

    /// The fit, computed from the arithmetic above and nothing else.
    ///
    /// One subtraction, and it is a true running balance because the plan runs its
    /// removals first (`items`): by the time the first transfer needs a byte, every
    /// byte in `freedBytes` is already on the volume. A plan whose fit depends on a
    /// removal is therefore a plan that fits, not one that discovers the shortage
    /// at the halfway point §7.7 forbids.
    public var fit: Fit {
        let net = Int64(requiredBytes) - Int64(freedBytes)
        let spare = Int64(freeBytes) - net
        if unknownSizes > 0 {
            return .unknown(spareBytes: spare, unknownSizes: unknownSizes)
        }
        if spare < 0 { return .exceeds(bytes: UInt64(-spare)) }
        return .fits(spareBytes: UInt64(spare))
    }

    /// Is there nothing to do? A plan that is empty is what a second sync in a
    /// row must produce, and it is a test.
    public var isEmpty: Bool { items.isEmpty }
}
