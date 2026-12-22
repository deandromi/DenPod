// DenPod companion — §7.7's transfer, one plan item at a time.
//
// `SyncPlan` is what a sync will do, `SyncPlanner` decides it and `SyncQueue` owns
// §7.7's patience. This is the third piece those three leave out: the part that
// touches the music volume. Two sentences in the design are about the disk rather
// than about arithmetic, and both are enforced here rather than intended:
//
//   * §9.4: "only the companion ever writes the music volume", and §9.1 gives the
//     files on it a single writer. Every byte that arrives there passes through
//     this file or through nothing, so a path the plan did not name is a path the
//     executor does not touch — not on a scan, not on a cleanup pass, not as an
//     "orphan".
//   * §7.7: "Everything is calculated before anything starts." The executor has
//     no opinion about what should be on the device. It is handed a plan and
//     performs it; when the plan says it does not fit, nothing runs at all.
//
// Three rules are load-bearing:
//
//  1. **Nothing unnamed.** Every path is resolved inside the volume and refused
//     when it is absolute, empty, carries `.` or `..`, or leaves the volume
//     through a symlink. The only things created are the files a plan item names
//     and the directories implied by those names. A deletion or a move is
//     performed only after the file at that path is shown to hold the content the
//     item names by hash, so a stale entry in the device's index cannot make the
//     executor delete the wrong music.
//  2. **A write is verified.** Every file written is closed, read back and hashed,
//     and the hash must be the one the item is identified by. A write that fails
//     that check is removed, so the volume ends up holding exactly what the
//     report says it holds — not a file that would be indexed as music and play
//     as noise.
//  3. **A failure is a sentence, not a silence.** Each item's outcome is reported
//     with the path and, where it applies, both hashes. §7.7's failure list and
//     §8.5's failure records are built from this report; the app's index (§9.9) is
//     written from it too. A line the planner had already refused is not a failure
//     — nothing was attempted, so nothing failed — and it travels beside the
//     failures with the reason the planner gave, because a refusal that reached no
//     one's eyes is the same lie as a silent failure.
//
// What it deliberately does not do:
//
//   * **It does not decode, reduce or convert.** `.reduce` and `.convert` lines
//     run only when the source answers `.prepared` with the artefact's own hash
//     (`SyncUpload`). `.absent` and `.refused` both fail the line as
//     `.notPrepared(reason:)` and nothing is written, because writing the source
//     file under a converted file's name would be a lie the device would try to
//     play. The two answers differ in the report: a refusal carries the producer's
//     sentence, and §7.7's failure list is this report and no other.
//   * **It does not retry.** §7.7's "one last try" is `SyncQueue`'s state machine;
//     the executor performs one attempt per item and reports it. The app's loop
//     asks the queue for the next item, executes it, and answers with the result.
//   * **It does not write the index.** The index describes the device after the
//     sync; it is the companion's next step, and `SyncReport.placed` is the
//     measured list it is built from.
//
// A cover is a file, not a special case (§9.10): a plan line names it, and the
// executor copies it like any other line. Nothing here reads an extension.

import Foundation

/// The bytes one plan item should upload, and the hash they must have.
public struct SyncUpload: Equatable, Sendable {
    /// The file to read on the Mac.
    public let file: URL

    /// The SHA-256 the written file must have. For a `.copy` this is the item's
    /// own `sourceHash`, because a copy does not change the bytes. For a
    /// reduction or a conversion it is the hash of the file the transcoder
    /// produced, which the plan cannot carry: `PlanItem.bytes` is nil for those
    /// for the same reason (§7.7 — no one has measured the output yet).
    public let hash: ContentHash

    public init(file: URL, hash: ContentHash) {
        self.file = file
        self.hash = hash
    }
}

/// What a source answers for one line of the plan.
///
/// Three answers and not an optional, because two of them are different facts:
/// `absent` means no such file exists yet (the app has not located the copy, or
/// the line is not this source's work), while `refused` means the bytes were
/// attempted and could not be made, with the engine's own sentence. §7.7's failure
/// list shows the second; collapsing it into nil is how the reason used to be lost.
public enum SyncPreparation: Equatable, Sendable {
    /// The file to write for this line. For a `.copy` it is the app's own file;
    /// for a `.reduce` or `.convert` it is the producer's artefact, with the hash
    /// the written bytes must have.
    case prepared(SyncUpload)

    /// This source has nothing for this line. Nothing was attempted.
    case absent

    /// This line could not become a file, and `reason` is the sentence that says
    /// why. The executor reports it as `.notPrepared(reason:)`; the report is the
    /// single failure list.
    case refused(String)
}

/// What the app must answer for every transferring item.
///
/// The plan names content by hash and a device path; it cannot name a file on the
/// Mac, because §7.3's one library is the Mac's own layout and the device path is
/// placed. So the app supplies the answer per line, and this protocol is the seam.
///
/// It is keyed by the line and not by the content hash. Two lines can name the
/// same bytes — two paths for one song, or a `.copy` beside a `.convert` — and a
/// hash-keyed answer lets one line's file (or one line's failure) silently speak
/// for the other. A line's owner is decided by its action, in `ComposedUploads`.
public protocol SyncUploadSource: Sendable {
    /// The file to write for this line, or why there is none.
    func preparation(for item: PlanItem) -> SyncPreparation
}

/// The app's own files, keyed by the content a copy line names.
///
/// A `.copy` line is one file of known content, so a content-keyed map is enough
/// for that side. It does not decide by action: a caller that hands it a rewriting
/// line is asking the wrong source, and `ComposedUploads` is what keeps the two
/// sides from speaking for each other.
public struct PreparedUploads: SyncUploadSource, Sendable {
    private let bySource: [ContentHash: SyncUpload]

    public init(_ uploads: [ContentHash: SyncUpload]) {
        self.bySource = uploads
    }

    public func preparation(for item: PlanItem) -> SyncPreparation {
        guard let upload = bySource[item.sourceHash] else { return .absent }
        return .prepared(upload)
    }
}

/// The app's two sources, composed by line: copies from the app, rewrites from the
/// producer.
///
/// The action decides which side is asked, and only that side is asked. A `.copy`
/// is the app's file; a `.reduce` or `.convert` is the producer's artefact. Asking
/// both and letting one win is the silent tie-break this type replaces: one content
/// hash can appear on both sides, and neither may answer for the other's line.
public struct ComposedUploads: SyncUploadSource, Sendable {
    private let copies: any SyncUploadSource
    private let rewrites: any SyncUploadSource

    public init(copies: any SyncUploadSource,
                rewrites: any SyncUploadSource) {
        self.copies = copies
        self.rewrites = rewrites
    }

    public func preparation(for item: PlanItem) -> SyncPreparation {
        switch item.action {
        case .copy:
            return copies.preparation(for: item)
        case .reduce, .convert, .convertToAAC320:
            return rewrites.preparation(for: item)
        case .rename, .remove:
            // Nothing is written for these lines, so no source is asked.
            return .absent
        }
    }
}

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

/// Applies a plan to a music volume.
public struct SyncExecutor: Sendable {
    /// The mounted volume's root, resolved once so that a check on a component
    /// compares a real directory with a real directory. (`/var` is a symlink to
    /// `/private/var` on macOS, and a temporary directory is where a test lives.)
    public let volume: URL

    private let uploads: any SyncUploadSource

    /// Optional cancellation predicate. It is consulted before each item, around
    /// preparation, and between copy chunks and before a rename/removal commits;
    /// returning true stops the run cleanly with no temporary or partial file
    /// left behind. Swift task cancellation (`Task.isCancelled`) is honoured as
    /// well, so a cancelled task also stops the executor.
    private let cancellationPredicate: (@Sendable () -> Bool)?

    public init(volume: URL, uploads: any SyncUploadSource,
                isCancelled: (@Sendable () -> Bool)? = nil) {
        self.volume = volume.standardizedFileURL.resolvingSymlinksInPath()
        self.uploads = uploads
        self.cancellationPredicate = isCancelled
    }

    private func isCancelledNow() -> Bool {
        Task.isCancelled || (cancellationPredicate?() ?? false)
    }

    // MARK: - stale temporaries

    /// Is `name` one of this companion's hidden temporary file names?
    ///
    /// The writers that publish by rename all leave a hidden sibling behind
    /// when the cable comes out mid-write: the executor's `.denpod-tmp-*`
    /// copies, the index writer's `.denpod-index-*.tmp`, `DeviceSettings`'s
    /// `.<name>-tmp-*` atomic writes (settings files and the sync-identity
    /// map), and the cover writer's `.<name>.<uuid>.tmp`. Matching on those
    /// exact shapes — never on a user file's name — is what makes the sweep
    /// below safe to run over a whole volume.
    public static func isStaleTemporaryName(_ name: String) -> Bool {
        func canonicalUUID(_ text: Substring) -> Bool {
            guard text.count == 36, let uuid = UUID(uuidString: String(text)) else {
                return false
            }
            return uuid.uuidString == String(text)
        }
        func suffixedUUID(_ prefix: String, _ suffix: String = "") -> Bool {
            guard name.hasPrefix(prefix), name.hasSuffix(suffix),
                  name.count >= prefix.count + suffix.count else { return false }
            return canonicalUUID(name.dropFirst(prefix.count).dropLast(suffix.count))
        }

        if suffixedUUID(".denpod-tmp-") { return true }
        if suffixedUUID(".denpod-index-", ".tmp") { return true }
        // The only DeviceSettingsStore destinations on a music volume.
        for prefix in [".settings.bin-tmp-", ".settings.json-tmp-",
                       ".sync-identities.json-tmp-"] {
            if suffixedUUID(prefix) { return true }
        }
        // DenPodCoverWriter: ".<16 lowercase hex>.rgb68|rgb112.<uuid>.tmp".
        guard name.hasPrefix("."), name.hasSuffix(".tmp") else { return false }
        let parts = name.dropFirst().dropLast(4).split(
            separator: ".", omittingEmptySubsequences: false)
        guard parts.count == 3, parts[0].count == 16,
              parts[0].allSatisfy({ $0.isHexDigit && !$0.isUppercase }),
              parts[1] == "rgb68" || parts[1] == "rgb112" else { return false }
        return canonicalUUID(parts[2])
    }

    /// Remove orphaned temporary files under `root`, recursively, hidden
    /// files included. Returns how many regular files were removed.
    ///
    /// A cable pull between a writer's temp file and its rename leaves the
    /// bytes on the volume forever unless something collects them: the
    /// `.denpod-tmp-*` copy of a song is album-sized. The sweep runs at sync
    /// start, while no sync is in flight (so no live temporary can be swept
    /// from under its writer), and it touches only regular, non-symlink
    /// files whose names match `isStaleTemporaryName` — directories and
    /// symlinks are descended past, never removed.
    @discardableResult
    public static func sweepStaleTemporaries(at root: URL) -> Int {
        let fm = FileManager.default
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: root.path, isDirectory: &isDir),
              isDir.boolValue,
              let enumerator = fm.enumerator(
                  at: root,
                  includingPropertiesForKeys: [.isRegularFileKey,
                                               .isSymbolicLinkKey],
                  options: []) else {
            return 0
        }
        var removed = 0
        for url in enumerator {
            guard let url = url as? URL,
                  isStaleTemporaryName(url.lastPathComponent),
                  let values = try? url.resourceValues(
                      forKeys: [.isRegularFileKey, .isSymbolicLinkKey]),
                  values.isRegularFile == true,
                  values.isSymbolicLink != true else {
                continue
            }
            do {
                try fm.removeItem(at: url)
                removed += 1
            } catch {
                continue
            }
        }
        return removed
    }

    // MARK: - a whole plan

    /// Run every line, in the plan's order, one attempt each.
    ///
    /// A plan that does not fit is refused before anything is written: that is
    /// §7.7's "never discovers it halfway through", enforced where the writing
    /// happens instead of only where the button is drawn.
    ///
    /// The plan's own refusals ride into the report unchanged in both cases. They
    /// are not items — there is nothing to execute, because the planner already
    /// decided the line was not work — so the rest of the plan runs as usual and
    /// the refusal is reported beside the failures rather than as one.
    public func execute(_ plan: SyncPlan) -> SyncReport {
        switch plan.fit {
        case .fits:
            break
        case let .exceeds(bytes):
            return SyncReport(refusal: .doesNotFit(bytes: bytes), entries: [],
                              planRefusals: plan.refusals)
        case let .unknown(_, unknownSizes):
            return SyncReport(refusal: .unknownSizes(unknownSizes), entries: [],
                              planRefusals: plan.refusals)
        }

        var entries: [SyncReport.Entry] = []
        entries.reserveCapacity(plan.items.count)
        var didCancel = false
        var failedRemovalPaths: Set<String> = []
        for item in plan.items {
            if isCancelledNow() {
                didCancel = true
                break
            }
            let foldedPath = SyncPlanner.foldedDevicePath(item.path)
            let blocked = item.transfers && failedRemovalPaths.contains(foldedPath)
            let result: SyncItemResult = blocked
                ? .failed(.destinationOccupied(path: item.path))
                : execute(item, allowingDestinationReplacement: true)
            if case .failed = result, case .remove = item.action {
                failedRemovalPaths.insert(foldedPath)
            }
            if case .failed(.cancelled) = result {
                // The line was rolled back and is not a file failure; nothing
                // after it was attempted.
                didCancel = true
                break
            }
            entries.append(SyncReport.Entry(item: item, result: result))
        }
        return SyncReport(refusal: nil, entries: entries,
                          planRefusals: plan.refusals,
                          cancelled: didCancel)
    }

    // MARK: - one line

    /// Run one line without permission to replace different existing bytes.
    /// A queue that has established resume/replacement dependencies uses the
    /// explicit overload below.
    public func execute(_ item: PlanItem) -> SyncItemResult {
        execute(item, allowingDestinationReplacement: false)
    }

    /// Run one line. This is the entry point a `SyncQueue` loop calls, so that
    /// §7.7's one-retry policy stays in the queue and is not re-implemented here.
    public func execute(_ item: PlanItem,
                        allowingDestinationReplacement: Bool) -> SyncItemResult {
        if isCancelledNow() { return .failed(.cancelled) }
        switch item.action {
        case .copy, .reduce, .convert, .convertToAAC320:
            return write(item,
                         allowingDestinationReplacement: allowingDestinationReplacement)
        case let .rename(from):
            return move(item, from: from)
        case .remove:
            return erase(item)
        }
    }

    // MARK: - writing

    private func write(_ item: PlanItem,
                       allowingDestinationReplacement: Bool) -> SyncItemResult {
        if isCancelledNow() { return .failed(.cancelled) }
        let destination: URL
        do {
            destination = try resolve(item.path)
        } catch {
            return .failed(.planRefused(path: item.path))
        }

        let preparation = uploads.preparation(for: item)
        if isCancelledNow() { return .failed(.cancelled) }
        let upload: SyncUpload
        switch preparation {
        case let .prepared(prepared):
            upload = prepared
        case .absent:
            // A `.reduce` or `.convert` with no artefact is not a copy of the
            // source under the same name; it is work that has not been done.
            return .failed(.notPrepared(reason: nil))
        case let .refused(reason):
            // The producer tried and could not: §7.7's failure list carries its
            // sentence rather than a bare "not prepared". A producer stopped by
            // cancellation is the cancellation, not a broken source.
            if isCancelledNow() || reason == TranscodeError.cancelledReason {
                return .failed(.cancelled)
            }
            return .failed(.notPrepared(reason: reason))
        }
        guard isFile(upload.file) else {
            return .failed(.uploadMissing(path: upload.file.path))
        }

        // A copy is the same bytes under the plan's name, so the item's own hash
        // is what the file must be — an upload claiming anything else is not the
        // content the plan named. A reduction or a conversion is a new artefact,
        // and the only hash it can be held to is the one the app prepared it with,
        // because the plan does not know the output's hash.
        let expected: ContentHash
        if case .copy = item.action {
            expected = item.sourceHash
        } else {
            expected = upload.hash
        }

        if isCancelledNow() { return .failed(.cancelled) }

        // Source and destination are the same file (a staged file that lives
        // on the volume itself, or a symlink to it): copying it onto itself
        // would truncate it before the first chunk was read. Verify it
        // instead and report the no-op copy the plan asked for.
        if isSameCanonicalFile(upload.file, destination) {
            do {
                let actual = try ContentHash.of(fileAt: upload.file)
                if isCancelledNow() { return .failed(.cancelled) }
                guard actual == expected else {
                    return .failed(.hashMismatch(expected: expected, actual: actual))
                }
                return .copied(bytes: size(of: destination))
            } catch {
                if isCancelledNow() { return .failed(.cancelled) }
                return .failed(.io(reason: error.localizedDescription))
            }
        }

        // Atomic publish: the bytes land in a hidden temporary sibling in the
        // destination folder, are `fsync`ed (`synchronize()` inside
        // `copyBytes`) and hash-verified there, and only then replace the
        // destination in one rename. A pulled cable mid-copy or a cancelled
        // sync therefore never leaves a partial file at `Music/<track>` — the
        // destination keeps whatever it held (or nothing), and the next plan
        // names the copy again (§7.7, "interruption resumes").
        var temporaryURL: URL?
        do {
            try makeParent(of: destination)
            if isCancelledNow() { return .failed(.cancelled) }
            let temporary = destination.deletingLastPathComponent()
                .appendingPathComponent(".denpod-tmp-\(UUID().uuidString)")
            temporaryURL = temporary
            try copyBytes(from: upload.file, to: temporary,
                          isCancelled: { [self] in self.isCancelledNow() })
            if isCancelledNow() { throw SyncCancelled() }

            let actual = try ContentHash.of(fileAt: temporary)
            if isCancelledNow() { throw SyncCancelled() }
            guard actual == expected else {
                try? FileManager.default.removeItem(at: temporary)
                temporaryURL = nil
                return .failed(.hashMismatch(expected: expected, actual: actual))
            }

            if isCancelledNow() { throw SyncCancelled() }
            if FileManager.default.fileExists(atPath: destination.path) {
                // Without an established resume/replacement dependency, the
                // destination must already hold the expected bytes. A queue
                // grants replacement only after its own removal dependency ran.
                let existing = try ContentHash.of(fileAt: destination)
                if existing != expected && !allowingDestinationReplacement {
                    try? FileManager.default.removeItem(at: temporary)
                    temporaryURL = nil
                    return .failed(.destinationOccupied(path: item.path))
                }
                _ = try FileManager.default.replaceItemAt(destination,
                                                          withItemAt: temporary)
            } else {
                try FileManager.default.moveItem(at: temporary, to: destination)
            }
            temporaryURL = nil
            return .copied(bytes: size(of: destination))
        } catch is SyncCancelled {
            if let temporaryURL {
                try? FileManager.default.removeItem(at: temporaryURL)
            }
            return .failed(.cancelled)
        } catch {
            if let temporaryURL {
                try? FileManager.default.removeItem(at: temporaryURL)
            }
            if isCancelledNow() { return .failed(.cancelled) }
            return .failed(.io(reason: error.localizedDescription))
        }
    }

    /// Are these two URLs the same file once symlinks are resolved? Path
    /// equality after `resolvingSymlinksInPath()` covers the direct case; the
    /// inode check covers a destination reached through a different spelling
    /// of the same directory.
    private func isSameCanonicalFile(_ lhs: URL, _ rhs: URL) -> Bool {
        let lhsCanonical = lhs.standardizedFileURL.resolvingSymlinksInPath()
        let rhsCanonical = rhs.standardizedFileURL.resolvingSymlinksInPath()
        if lhsCanonical.path == rhsCanonical.path { return true }
        let lhsAttributes = try? FileManager.default.attributesOfItem(atPath: lhsCanonical.path)
        let rhsAttributes = try? FileManager.default.attributesOfItem(atPath: rhsCanonical.path)
        guard let lhsNumber = lhsAttributes?[.systemFileNumber] as? NSNumber,
              let rhsNumber = rhsAttributes?[.systemFileNumber] as? NSNumber,
              let lhsVolume = lhsAttributes?[.systemNumber] as? NSNumber,
              let rhsVolume = rhsAttributes?[.systemNumber] as? NSNumber else {
            return false
        }
        // An inode number is only unique within its volume, so both halves
        // of the identity must agree before two files are one file.
        return lhsVolume.uint64Value == rhsVolume.uint64Value
            && lhsNumber.uint64Value == rhsNumber.uint64Value
    }

    // MARK: - moving

    private func move(_ item: PlanItem, from: String) -> SyncItemResult {
        if isCancelledNow() { return .failed(.cancelled) }
        let source: URL
        do {
            source = try resolve(from)
        } catch {
            return .failed(.planRefused(path: from))
        }

        let destination: URL
        do {
            destination = try resolve(item.path)
        } catch {
            return .failed(.planRefused(path: item.path))
        }

        // The planner emits a rename only when the two paths differ (§7.7), and
        // refuses a pair the volume resolves as one file; an equal pair is a
        // broken plan, reported rather than counted as a move.
        guard source.path != destination.path else {
            return .failed(.planRefused(path: item.path))
        }
        guard isFile(source) else {
            return .failed(.notOnVolume(path: from))
        }
        guard !pathExists(destination) else {
            return .failed(.destinationOccupied(path: item.path))
        }
        if isCancelledNow() { return .failed(.cancelled) }

        // Verified before it moves, because a file the index mislabels must not
        // be carried to a new name where the mislabel becomes permanent.
        let actual: ContentHash
        do {
            actual = try ContentHash.of(fileAt: source)
        } catch {
            if isCancelledNow() { return .failed(.cancelled) }
            return .failed(.io(reason: error.localizedDescription))
        }
        if isCancelledNow() { return .failed(.cancelled) }
        guard actual == item.sourceHash else {
            return .failed(.hashMismatch(expected: item.sourceHash, actual: actual))
        }

        do {
            if isCancelledNow() { return .failed(.cancelled) }
            try makeParent(of: destination)
            if isCancelledNow() { return .failed(.cancelled) }
            try FileManager.default.moveItem(at: source, to: destination)
        } catch {
            if isCancelledNow() { return .failed(.cancelled) }
            return .failed(.io(reason: error.localizedDescription))
        }
        return .renamed(from: from, bytes: size(of: destination))
    }

    // MARK: - deleting

    private func erase(_ item: PlanItem) -> SyncItemResult {
        if isCancelledNow() { return .failed(.cancelled) }
        let target: URL
        do {
            target = try resolve(item.path)
        } catch {
            return .failed(.planRefused(path: item.path))
        }

        // A removal is defined by the end state, so a target that is already gone
        // is done. Re-running an interrupted plan must not report failures for the
        // removals it already finished.
        guard isFile(target) else {
            return .removed(bytes: 0)
        }
        if isCancelledNow() { return .failed(.cancelled) }

        // §7.3 and §9.1: the plan names content. A file at this path that is not
        // this content is something the plan did not name, and it stays.
        let actual: ContentHash
        do {
            actual = try ContentHash.of(fileAt: target)
        } catch {
            if isCancelledNow() { return .failed(.cancelled) }
            return .failed(.io(reason: error.localizedDescription))
        }
        if isCancelledNow() { return .failed(.cancelled) }
        guard actual == item.sourceHash else {
            return .failed(.hashMismatch(expected: item.sourceHash, actual: actual))
        }

        let bytes = size(of: target)
        if isCancelledNow() { return .failed(.cancelled) }
        do {
            try FileManager.default.removeItem(at: target)
        } catch {
            if isCancelledNow() { return .failed(.cancelled) }
            return .failed(.io(reason: error.localizedDescription))
        }
        // The directory it lived in is left in place: the plan named a file, not
        // a tree, and a shared album folder may still hold the rest of the album.
        return .removed(bytes: bytes)
    }

    // MARK: - paths

    /// Turn a plan path into a URL on the volume, or refuse it.
    ///
    /// A plan path is `/`-separated and relative (`PlanItem.path`). `..` and `.`
    /// are refused rather than normalised, because normalising is how a plan
    /// reaches a file it did not name; an absolute path is refused for the same
    /// reason. Empty components are dropped, which is what makes §7.5's
    /// `Unknown//Unsorted` — one folder, spelled with a doubled slash — resolve to
    /// the directory HFS+ actually holds, while the report keeps the plan's own
    /// spelling.
    ///
    /// Every component is checked as it is appended: one that is a symbolic link
    /// refuses the whole path. The companion never creates a link on this volume
    /// (§9.1 has one writer), so a link in a plan path is something the plan did
    /// not name, and following it is the classic way a path check is defeated —
    /// Foundation's own `resolvingSymlinksInPath()` does not even look at an
    /// intermediate link when the final component does not exist yet.
    private func resolve(_ path: String) throws -> URL {
        guard !path.isEmpty, !path.hasPrefix("/"), !path.contains("\0") else {
            throw PathRefused()
        }

        var components: [String] = []
        for component in path.split(separator: "/", omittingEmptySubsequences: true) {
            guard component != ".", component != ".." else { throw PathRefused() }
            components.append(String(component))
        }
        guard !components.isEmpty else { throw PathRefused() }

        var resolved = volume
        for component in components {
            resolved.appendPathComponent(component)
            guard !isSymbolicLink(resolved) else { throw PathRefused() }
        }
        return resolved
    }

    private func makeParent(of url: URL) throws {
        let parent = url.deletingLastPathComponent()
        guard parent.path != volume.path else { return }
        try FileManager.default.createDirectory(at: parent,
                                                withIntermediateDirectories: true)
    }

    // MARK: - disk

    /// Copy by chunks so a large file costs a buffer and not a second copy of
    /// itself, truncating whatever is at the destination. A partial file from an
    /// interrupted sync sits at exactly this path, and §7.7's "interruption
    /// resumes" means writing over it, not after it.
    private func copyBytes(from source: URL, to destination: URL,
                           isCancelled: () -> Bool) throws
    {
        guard FileManager.default.createFile(atPath: destination.path, contents: nil)
        else {
            throw DiskError(reason: "could not create \(destination.path)")
        }

        let input = try FileHandle(forReadingFrom: source)
        defer { try? input.close() }

        let output = try FileHandle(forWritingTo: destination)
        do {
            while true {
                if isCancelled() { throw SyncCancelled() }
                guard let chunk = try input.read(upToCount: 64 * 1024),
                      !chunk.isEmpty else { break }
                if isCancelled() { throw SyncCancelled() }
                try output.write(contentsOf: chunk)
            }
            if isCancelled() { throw SyncCancelled() }
            // `fsync` before close: the caller renames this file into place
            // and holds the destination to its hash, so the bytes must be on
            // the disk, not only in a buffer, before the rename is allowed.
            try output.synchronize()
            if isCancelled() { throw SyncCancelled() }
        } catch {
            try? output.close()
            throw error
        }
        // Closed before the hash reads the file back, so a flush failure is a
        // reported error and not a silent success.
        try output.close()
    }

    private func isFile(_ url: URL) -> Bool {
        // Resolved first: an upload may be a symlink to a regular file (a
        // staged library file commonly is), and the link itself is never a
        // regular file. A dangling link resolves to nothing and fails here
        // as it should. Paths on the volume reach this only after
        // `resolve(_:)` has refused every symlink component, so resolving
        // changes nothing for them.
        let resolved = url.standardizedFileURL.resolvingSymlinksInPath()
        guard let values = try? resolved.resourceValues(forKeys: [.isRegularFileKey])
        else { return false }
        return values.isRegularFile == true
    }

    private func pathExists(_ url: URL) -> Bool {
        FileManager.default.fileExists(atPath: url.path)
    }

    /// A link, including a dangling one. `attributesOfItem` does not follow it,
    /// which is the whole reason it is used here instead of `fileExists`.
    private func isSymbolicLink(_ url: URL) -> Bool {
        let attributes = try? FileManager.default.attributesOfItem(atPath: url.path)
        return (attributes?[.type] as? FileAttributeType) == .typeSymbolicLink
    }

    /// The size the disk reports. Every path that reaches here has just been
    /// written, hashed or moved, so the attributes are available; a failure would
    /// be a real disk error and reports 0 rather than inventing a number.
    private func size(of url: URL) -> UInt64 {
        let attributes = try? FileManager.default.attributesOfItem(atPath: url.path)
        return (attributes?[.size] as? NSNumber)?.uint64Value ?? 0
    }
}

/// A path the volume may not have.
private struct PathRefused: Error {}

/// Cancellation stopped a copy before publish; the temporary is removed.
private struct SyncCancelled: Error {}

/// An error with a sentence a person can read; `localizedDescription` otherwise
/// turns a struct into "the operation could not be completed".
private struct DiskError: LocalizedError {
    let reason: String
    var errorDescription: String? { reason }
}
