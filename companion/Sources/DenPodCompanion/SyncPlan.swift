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

/// A whole sync, decided in one go.
public struct SyncPlan: Sendable {
    /// In the order the sync should run them.
    public let items: [PlanItem]

    /// Bytes the transfers will occupy, over the lines whose size is known.
    public let requiredBytes: UInt64

    /// Bytes the removals give back.
    public let freedBytes: UInt64

    /// How many transfer lines have no size yet.
    public let unknownSizes: Int

    /// Free bytes on the device's music volume when the plan was made.
    public let freeBytes: UInt64

    public init(items: [PlanItem], requiredBytes: UInt64, freedBytes: UInt64,
                unknownSizes: Int, freeBytes: UInt64) {
        self.items = items
        self.requiredBytes = requiredBytes
        self.freedBytes = freedBytes
        self.unknownSizes = unknownSizes
        self.freeBytes = freeBytes
    }

    /// §7.6's one number in the corner: everything pending, summed across the
    /// five kinds. A removal is pending work too — the press performs it — so it
    /// is counted; a number that left removals out would disagree with the queue
    /// the person is about to run.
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
