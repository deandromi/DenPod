// DenPod companion app — prepared conversion uploads for one sync.
//
// §7.7 asks for conversion to run in parallel ("conversion is parallel and
// fast") while the executor only knows how to ask one synchronous
// `SyncUploadSource` for one line. `PrefetchedUploads` is the seam between the
// two: a bounded `TaskGroup` runs `SyncTranscoder.prepare(_:)` for the plan's
// rewriting lines ahead of the executor, records each result (prepared or
// refused) under the line's identity, and this type answers the executor's
// synchronous question from that table. A line the prefetcher has not seen
// falls back to the transcoder so the source never invents an `.absent`.

import Foundation
import DenPodCompanion
import os

/// Thread-safe table of conversion preparations for the current sync.
final class PrefetchedUploads: SyncUploadSource, @unchecked Sendable {

    struct UploadKey: Hashable, Sendable {
        let sourceHash: ContentHash
        let path: String
        let action: String
        let bytes: UInt64?
        let kind: LibraryKind

        init(_ item: PlanItem) {
            self.sourceHash = item.sourceHash
            self.path = item.path
            self.bytes = item.bytes
            self.kind = item.kind
            switch item.action {
            case .copy:
                self.action = "copy"
            case let .reduce(rate, depth):
                self.action = "reduce:\(rate ?? 0):\(depth ?? 0)"
            case .convert:
                self.action = "convert"
            case .convertToAAC320:
                self.action = "convertToAAC320"
            case let .rename(from):
                self.action = "rename:\(from)"
            case .remove:
                self.action = "remove"
            }
        }
    }

    private struct State {
        var results: [UploadKey: SyncPreparation] = [:]
        var waiters: [UploadKey: [CheckedContinuation<SyncPreparation, Never>]] = [:]
    }

    private let transcoder: SyncTranscoder
    private let lock = OSAllocatedUnfairLock(initialState: State())

    init(transcoder: SyncTranscoder) {
        self.transcoder = transcoder
    }

    /// True for the plan lines whose bytes the transcoder produces.
    static func needsPreparation(_ item: PlanItem) -> Bool {
        switch item.action {
        case .reduce, .convert, .convertToAAC320: return true
        case .copy, .rename, .remove: return false
        }
    }

    // MARK: - SyncUploadSource

    /// Answer the executor synchronously: the prefetched result when present,
    /// otherwise the transcoder's own synchronous preparation as a fallback.
    func preparation(for item: PlanItem) -> SyncPreparation {
        let key = UploadKey(item)
        if let prepared = lock.withLock({ $0.results[key] }) {
            return prepared
        }
        return transcoder.preparation(for: item)
    }

    func cachedPreparation(for item: PlanItem) -> SyncPreparation? {
        lock.withLock { $0.results[UploadKey(item)] }
    }

    func preparedUpload(for item: PlanItem) -> SyncUpload? {
        guard case let .prepared(upload)? = cachedPreparation(for: item) else {
            return nil
        }
        return upload
    }

    // MARK: - recording and waiting

    private func record(_ preparation: SyncPreparation, forKey key: UploadKey) {
        let continuations: [CheckedContinuation<SyncPreparation, Never>] =
            lock.withLock { state in
                state.results[key] = preparation
                return state.waiters.removeValue(forKey: key) ?? []
            }
        for continuation in continuations {
            continuation.resume(returning: preparation)
        }
    }

    /// Wait until the prefetcher records a preparation for `item` (or returns
    /// it immediately when it is already there). The caller is expected to
    /// have started `prefetch(_:)`; a cancellation makes the transcoder answer
    /// `.refused(TranscodeError.cancelledReason)`, which resolves this wait.
    func awaitPreparation(for item: PlanItem) async -> SyncPreparation {
        let key = UploadKey(item)
        return await withCheckedContinuation { continuation in
            let immediate: SyncPreparation? = lock.withLock { state in
                if let existing = state.results[key] {
                    return existing
                }
                state.waiters[key, default: []].append(continuation)
                return nil
            }
            if let immediate {
                continuation.resume(returning: immediate)
            }
        }
    }

    // MARK: - bounded parallel prefetch

    /// Prepare every rewriting line with at most `maxInFlight` conversions
    /// running at once. Every requested key ends up recorded — including
    /// refusals and cancellation — so a waiter cannot hang and the executor
    /// never re-runs a failed or cancelled engine serially.
    func prefetch(_ items: [PlanItem], maxInFlight: Int = 3) async {
        let conversions = items.filter { Self.needsPreparation($0) }
        guard !conversions.isEmpty else { return }
        let limit = max(1, min(maxInFlight, conversions.count))
        let transcoder = self.transcoder

        await withTaskGroup(of: (UploadKey, SyncPreparation).self) { group in
            var next = 0

            for _ in 0..<limit {
                let item = conversions[next]
                next += 1
                let key = UploadKey(item)
                group.addTask {
                    let preparation = await transcoder.prepare(item)
                    return (key, preparation)
                }
            }

            for await (key, preparation) in group {
                record(preparation, forKey: key)
                if next < conversions.count {
                    let item = conversions[next]
                    next += 1
                    let nextKey = UploadKey(item)
                    group.addTask {
                        let preparation = await transcoder.prepare(item)
                        return (nextKey, preparation)
                    }
                }
            }
        }
    }
}
