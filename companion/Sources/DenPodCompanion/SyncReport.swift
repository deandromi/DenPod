// DenPod companion — what a sync reports about the volume.
//
// `SyncFailure`, `SyncItemResult`, `SyncRefusal` and `SyncReport` are pure
// values: the executor fills them from what the disk said, and the app builds
// §7.7's failure list, §9.9's index and the next device snapshot from them.
// Refusals (nothing was attempted) and failures (the disk said no) stay apart.

import Foundation

/// Why one line of the plan did not happen.
public enum SyncFailure: Equatable, Sendable {
    /// The item's path is not one this volume may have: absolute, empty, carrying
    /// `.` or `..`, or reaching outside the volume through a symlink.
    case planRefused(path: String)

    /// A file the plan named is not on the volume — a rename's source, a removal's
    /// target, or a source the app pointed at.
    case notOnVolume(path: String)

    /// The file the app pointed at is not a regular file on the Mac.
    case uploadMissing(path: String)

    /// A transferring line with nothing to write: a reduction or conversion whose
    /// artefact has not been produced, or a copy the app has not located.
    ///
    /// `reason` is the producer's own sentence when it tried and refused — the
    /// engine's message, not a paraphrase — and nil when no such file exists yet.
    /// The optional is not vagueness: "nothing exists" and "the bytes exist and
    /// could not be made" are different facts, and §7.7's failure list shows the
    /// second one.
    case notPrepared(reason: String?)

    /// A rename whose destination already holds something. Refused rather than
    /// merged: the plan named two files and moving one onto the other is a
    /// deletion the plan did not ask for.
    case destinationOccupied(path: String)

    /// The bytes are not the content the plan named. A written file that fails
    /// this check has been removed; nothing left on the volume failed it.
    case hashMismatch(expected: ContentHash, actual: ContentHash)

    /// The disk refused. `reason` is the system's sentence, kept verbatim for the
    /// failure list.
    case io(reason: String)

    /// Cancellation stopped the item before it finished. Any temporary file
    /// was removed and an already-published destination was left untouched;
    /// `SyncExecutor.execute(_ plan:)` omits a cancelled line from its entries
    /// and sets `SyncReport.cancelled` instead of listing it among failures.
    case cancelled
}

/// What one line of the plan did.
public enum SyncItemResult: Equatable, Sendable {
    /// Written, verified, and this many bytes now occupy the path.
    case copied(bytes: UInt64)

    /// Moved inside the volume, verified before it moved. The bytes are unchanged,
    /// which is why §7.7 calls this no transfer.
    case renamed(from: String, bytes: UInt64)

    /// Gone, and this many bytes were given back.
    case removed(bytes: UInt64)

    case failed(SyncFailure)
}

/// Why a whole plan was refused before any of it ran.
public enum SyncRefusal: Equatable, Sendable {
    /// §7.7: "the app says so before the transfer with a number … and never
    /// discovers it halfway through." The number is the excess; when the plan has
    /// unknown sizes it is the excess the known bytes already prove, and therefore
    /// a lower bound.
    case doesNotFit(bytes: UInt64)

    /// Conversion output has not been measured, so no removal or transfer may
    /// start on the assumption that it will fit.
    case unknownSizes(Int)
}

/// What the volume looks like after a run, in the plan's own order.
public struct SyncReport: Equatable, Sendable {
    public struct Entry: Equatable, Sendable {
        public let item: PlanItem
        public let result: SyncItemResult

        public var succeeded: Bool {
            if case .failed = result { return false }
            return true
        }
    }

    /// Set when the whole plan was refused before anything ran; `entries` is then
    /// empty. This is the executor's own refusal, and it is about the run: the plan
    /// did not fit, so none of it happened.
    ///
    /// It is not `planRefusals`. This one stops the sync; those are lines the
    /// planner declined while it was still deciding, before a byte was written.
    public let refusal: SyncRefusal?

    public let entries: [Entry]

    /// The plan's own refusals, carried through unchanged: lines the planner
    /// declined, each with the reason it gave. §7.7's "everything is calculated
    /// before anything starts" is only honest if the calculation can name what it
    /// dropped, and until this list reached the report that name existed only for
    /// whoever read `SyncPlan`.
    ///
    /// Kept apart from `failures` on purpose, and the separation is the point:
    /// **a refusal is not a failure.** Nothing was attempted, so nothing can fail,
    /// and the executor had no opinion — the planner decided the line was not work.
    /// A failure is the opposite: the executor tried and the disk said no. An app
    /// that merged the two would tell a person a track failed when the device in
    /// fact already holds its content under the other spelling, which is exactly
    /// the lie `PlanRefusal` exists to prevent.
    ///
    /// The list belongs to the plan and not to the run, so it is carried whatever
    /// the run did — including a `.doesNotFit` `refusal`, where nothing ran at all.
    /// The lines are facts about the plan, and the plan is the same plan whether or
    /// not it was allowed to start.
    public let planRefusals: [PlanRefusal]

    /// True when cancellation stopped the run before every item was attempted.
    /// `entries` holds only the lines that fully finished (or genuinely failed)
    /// before the stop; a line rolled back by cancellation is omitted, and no
    /// remaining line is attempted. A cancelled run is not complete and its
    /// abandoned lines are not file failures.
    public let cancelled: Bool

    public init(refusal: SyncRefusal?, entries: [Entry],
                planRefusals: [PlanRefusal] = [],
                cancelled: Bool = false) {
        self.refusal = refusal
        self.entries = entries
        self.planRefusals = planRefusals
        self.cancelled = cancelled
    }

    /// Alias for `cancelled`, matching `SyncQueue.wasCancelled`.
    public var wasCancelled: Bool { cancelled }

    /// Did the plan run at all?
    public var ran: Bool { refusal == nil }

    /// Everything the executor tried and the volume did not get, for §7.7's list at
    /// the end of the sync. A line the planner declined never got here, because
    /// nothing was tried; it is in `planRefusals`.
    public var failures: [Entry] { entries.filter { !$0.succeeded } }

    public var failedItems: [PlanItem] { failures.map(\.item) }

    /// Every item happened. An empty plan is complete; a refused one is not.
    ///
    /// A plan refusal does not change this, and that is deliberate: a refused line
    /// was never an item, so no line of the plan is left undone. The app reads
    /// `planRefusals` for what the plan declined to name. Calling the run
    /// incomplete instead would put a track that is already correct on the device
    /// into §7.7's failure list, which is the misreport the two lists exist to keep
    /// apart. A cancelled run is likewise not complete, with `cancelled` naming
    /// the reason rather than a fabricated failure.
    public var isComplete: Bool {
        refusal == nil && !cancelled && failures.isEmpty
    }

    /// Each file this run put on the device or moved to a new path, with the size
    /// measured from the disk rather than copied from the plan. It is what the next
    /// snapshot — and §9.9's index — is made from, which is what makes a second
    /// sync a comparison against reality instead of against a guess.
    ///
    /// It is **not the whole device**, and reading it as one is the mistake
    /// `deviceSnapshot(keeping:freeBytes:)` exists to prevent: a plan that names one
    /// file says nothing about the files it did not name, so a sync that touched a
    /// track leaves a report whose `placed` list has one entry on a volume with
    /// thousands. Removals are absent on purpose: their success is the file being
    /// gone. A reduction or a conversion keeps the item's `sourceHash`, because that
    /// is the identity §7.7 says the device is compared against, while `bytes` is
    /// the artefact's real size.
    public var placed: [DeviceEntry] {
        entries.compactMap { entry in
            let isAAC320 = entry.item.action.isBlanketAAC320
            switch entry.result {
            case let .copied(bytes):
                return DeviceEntry(sourceHash: entry.item.sourceHash,
                                   path: entry.item.path, bytes: bytes,
                                   kind: entry.item.kind,
                                   format: isAAC320 ? .aacLC : nil,
                                   bitrateKilobits: isAAC320 ? 320 : nil)
            case let .renamed(_, bytes):
                return DeviceEntry(sourceHash: entry.item.sourceHash,
                                   path: entry.item.path, bytes: bytes,
                                   kind: entry.item.kind)
            case .removed, .failed:
                return nil
            }
        }
    }

    /// The device as the next plan must see it: what this run measured, applied to
    /// what the device kept.
    ///
    /// A sync is incremental by default (§7.7), so a report describes one run and
    /// not one volume: every file this plan did not name is still on the device and
    /// appears in no `placed` list. A reader that built the next snapshot from
    /// `placed` alone would forget those files and propose them all over again —
    /// the full transfer §7.7's incremental sync exists to avoid — and would keep
    /// proposing a removal it had already carried out.
    ///
    /// So this is not a union. `kept` is the device as it stood; each entry of the
    /// report then corrects it:
    ///
    ///   * a copy or a successful removal takes whatever was at the item's path
    ///     away (the copy's new file is then added from `placed`);
    ///   * a rename takes the old path away as well, because the file is no longer
    ///     there, and adds the new path from `placed`;
    ///   * a failed line changed nothing, so `kept` keeps exactly what it had —
    ///     which is the behaviour §7.7's "interruption resumes" depends on: the
    ///     next plan recomputes from the device, so a failure must not be recorded
    ///     as a success.
    ///
    /// `placed` is the source of every entry this run added, sizes included, so the
    /// merge cannot invent a measurement the executor did not take.
    ///
    /// `freeBytes` is read from the mounted volume by the caller: this module never
    /// asks the disk, and how much room is left is not something a plan can carry.
    ///
    /// The result is sorted by path so two readers of the same state hold the same
    /// list, whatever order the plan or the volume produced.
    public func deviceSnapshot(keeping kept: [DeviceEntry],
                               freeBytes: UInt64,
                               keepingLyrics keptLyrics: [LyricsDeviceEntry] = [])
        -> DeviceSnapshot
    {
        var byPath: [String: DeviceEntry] = [:]
        for entry in kept { byPath[entry.path] = entry }

        // Sidecars merge in their own list, for the reason `LyricsDeviceEntry`
        // states: a `.lrc` in the audio list would be planned as a track on
        // the next sync. The split is by the path's extension — the same
        // `.lrc` the firmware derives — and a placed sidecar lands here,
        // never in `byPath`.
        var lyricsByPath: [String: LyricsDeviceEntry] = [:]
        for entry in keptLyrics { lyricsByPath[entry.path] = entry }

        for entry in entries {
            let isLyrics = entry.item.path.lowercased().hasSuffix(".lrc")
            switch entry.result {
            case .copied, .removed:
                byPath.removeValue(forKey: entry.item.path)
                if isLyrics { lyricsByPath.removeValue(forKey: entry.item.path) }
            case let .renamed(from, _):
                byPath.removeValue(forKey: from)
                byPath.removeValue(forKey: entry.item.path)
                if isLyrics {
                    lyricsByPath.removeValue(forKey: from)
                    lyricsByPath.removeValue(forKey: entry.item.path)
                }
            case .failed:
                break
            }
        }

        for entry in placed {
            if entry.path.lowercased().hasSuffix(".lrc") {
                lyricsByPath[entry.path] = LyricsDeviceEntry(
                    sourceHash: entry.sourceHash, path: entry.path,
                    bytes: entry.bytes, kind: entry.kind)
            } else {
                byPath[entry.path] = entry
            }
        }

        return DeviceSnapshot(
            entries: byPath.values.sorted { $0.path < $1.path },
            freeBytes: freeBytes,
            lyricsEntries: lyricsByPath.values.sorted { $0.path < $1.path })
    }
}
