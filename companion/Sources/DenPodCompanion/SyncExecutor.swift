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
        // C2/CC7: the canonical containment check, on top of the component
        // walk above (which already refuses `.`/`..`, absolute paths and
        // symlink components by lstat, dangling links included).
        // `SafeMountPath` adds the lexical and resolved containment proofs
        // and refuses a symlinked final target; the URL it returns is the
        // standardized form that was verified, and it is what every read,
        // write, move and removal below then uses — lyric sidecars included.
        do {
            return try SafeMountPath.verifiedFileURL(resolved,
                                                     relativeTo: volume)
        } catch {
            throw PathRefused()
        }
    }

    private func makeParent(of url: URL) throws {
        let parent = url.deletingLastPathComponent()
        guard parent.path != volume.path else { return }
        // C2/CC7: create through the canonical helper, which verifies
        // containment and the absence of symlink components before creating
        // and verifies again afterwards, so a directory swapped for a symlink
        // between the plan's resolution and this creation is caught before
        // any file is written through it.
        _ = try SafeMountPath.createVerifiedDirectory(parent,
                                                      relativeTo: volume)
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
