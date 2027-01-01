// DenPod companion — batch Sonic DNA & loudness analysis engine.
//
// The engine analyses a library of tracks in the background with a bounded
// worker pool, and reuses the analysis math that already exists in this
// module rather than duplicating it:
//
//   * `SonicDNA.analyse(_:hash:cancelled:)` is the one fingerprint
//     analysis. `SonicDNAProfile` is a typealias for `SonicDNA` itself, so a
//     batch outcome carries the very same record the `.dna` sidecar writes.
//   * `MasteringVault.loudnessAdjustmentDB(referenceRMS:candidateRMS:)` turns
//     the scanned RMS into the ReplayGain-style track gain, clamped to the
//     vault's ±18 dB, against a -18 dBFS reference RMS.
//   * `ContentHash.contentHashLow` is the fingerprint hash, the same low
//     eight bytes the index record and the `.dna` file name carry.
//
// Caching happens before any audio file is touched. `BatchLoudnessCache`
// keeps one small JSON file per content hash — the same per-record convention
// as the `Covers/<hash>.dna` sidecars — holding the full outcome plus the
// file size and mtime it was taken from. A lookup that mismatches on size or
// mtime is a miss, so an edited file is re-analysed instead of served stale,
// and a corrupt entry fails closed as a miss without crashing. Writes are
// atomic and per-track, so a batch is resumable across app restarts even if
// the previous run never finished.
//
// `BatchSonicDNAAnalyzer` is an actor. It spawns a fixed pool of workers
// sized for the largest budget and gates work hand-out on
// `budget.maxConcurrency` permits, so `setBudget(_:)` changes the real
// concurrency mid-run. Workers that must wait (paused, or over budget) poll
// the actor every few milliseconds instead of parking on a stored
// continuation: a worker suspended on a continuation nobody resumes would
// hang the task group, while a poll always re-checks cancellation. The
// blocking decode runs in `Task.detached` so the cooperative pool is never
// parked on file I/O, and `cancel()` reaches it through a thread-safe token
// that `SonicDNA.analyse` already polls.

import Accelerate
import AVFoundation
import Foundation
import Synchronization

/// The profile a batch produces and consumes: the existing `SonicDNA`
/// fingerprint, reused directly so no analysis math is duplicated.
public typealias SonicDNAProfile = SonicDNA

extension SonicDNA: Codable {
    /// Codable through the fixed 128-byte record the `.dna` sidecar already
    /// defines — the same bytes `encoded` writes and `decode` verifies
    /// (magic, embedded hash, CRC-32C). A corrupt cache entry therefore
    /// fails closed at decode time instead of yielding a half-valid profile.
    public init(from decoder: Decoder) throws {
        let container = try decoder.singleValueContainer()
        let data = try container.decode(Data.self)
        let bytes = [UInt8](data)
        guard bytes.count == 128 else {
            throw DecodingError.dataCorrupted(.init(
                codingPath: decoder.codingPath,
                debugDescription: "a SonicDNA record is exactly 128 bytes"))
        }
        let hash = RecordBytes.u64(bytes, at: 4)
        guard let profile = SonicDNA.decode(data, hash: hash) else {
            throw DecodingError.dataCorrupted(.init(
                codingPath: decoder.codingPath,
                debugDescription: "invalid SonicDNA record (magic, hash or CRC-32C)"))
        }
        self = profile
    }

    public func encode(to encoder: Encoder) throws {
        var container = encoder.singleValueContainer()
        try container.encode(encoded)
    }
}

extension ContentHash: Codable {
    /// Codable as the 64-character lowercase hex string, validated through
    /// the same failable initialiser every other boundary uses.
    public init(from decoder: Decoder) throws {
        let container = try decoder.singleValueContainer()
        let hex = try container.decode(String.self)
        guard let hash = ContentHash(hex) else {
            throw DecodingError.dataCorrupted(.init(
                codingPath: decoder.codingPath,
                debugDescription: "a content hash is 64 lowercase hex characters"))
        }
        self = hash
    }

    public func encode(to encoder: Encoder) throws {
        var container = encoder.singleValueContainer()
        try container.encode(hex)
    }
}

/// How much concurrency a batch may use.
public enum BatchAnalysisBudget: String, CaseIterable, Codable, Equatable, Sendable {
    /// One concurrent worker — the lowest CPU impact.
    case quiet
    /// Two concurrent workers — the default.
    case balanced
    /// Four concurrent workers — maximum throughput.
    case fast

    /// The most workers the batch may run at once under this budget.
    public var maxConcurrency: Int {
        switch self {
        case .quiet: return 1
        case .balanced: return 2
        case .fast: return 4
        }
    }

    public var displayName: String {
        switch self {
        case .quiet: return "Quiet"
        case .balanced: return "Balanced"
        case .fast: return "Fast"
        }
    }
}

/// One track waiting for analysis. `fileSizeBytes` and `modificationTime`
/// are the cache key beside the content hash: a file that changed since the
/// cache entry was written invalidates it.
public struct BatchAnalysisItem: Equatable, Sendable {
    public let id: String
    public let contentHash: ContentHash
    public let fileURL: URL
    public let title: String
    public let artist: String
    public let fileSizeBytes: Int64
    public let modificationTime: Date

    public init(id: String, contentHash: ContentHash, fileURL: URL,
                title: String, artist: String,
                fileSizeBytes: Int64, modificationTime: Date) {
        self.id = id
        self.contentHash = contentHash
        self.fileURL = fileURL
        self.title = title
        self.artist = artist
        self.fileSizeBytes = fileSizeBytes
        self.modificationTime = modificationTime
    }

    /// Builds an item from a file on disk: the SHA-256 content hash (the same
    /// identity the sync planner uses) plus the size and mtime the cache
    /// keys on. Throws what the filesystem throws. Attributes are read
    /// through `FileManager` rather than `URL.resourceValues`, which caches
    /// per URL and would hide an mtime change from the cache key.
    public static func fromFile(_ url: URL, id: String? = nil,
                                title: String? = nil, artist: String = "") throws -> BatchAnalysisItem {
        let hash = try ContentHash.of(fileAt: url)
        let attributes = try FileManager.default.attributesOfItem(atPath: url.path)
        let size = (attributes[.size] as? NSNumber)?.int64Value ?? 0
        let mtime = (attributes[.modificationDate] as? Date) ?? Date()
        return BatchAnalysisItem(
            id: id ?? hash.hex,
            contentHash: hash,
            fileURL: url,
            title: title ?? url.deletingPathExtension().lastPathComponent,
            artist: artist,
            fileSizeBytes: size,
            modificationTime: mtime)
    }
}

/// The result for one track. `cached` marks an outcome served from
/// `BatchLoudnessCache` without touching the audio file; `errorMessage`
/// records a per-track failure without aborting the batch; `cancelled`
/// marks a track interrupted by the person pressing Cancel — it is never
/// counted as a failure.
public struct BatchTrackOutcome: Codable, Equatable, Sendable {
    public let contentHash: ContentHash
    public let profile: SonicDNAProfile?
    public let replayGainTrackDB: Double?
    public let peakLinear: Double?
    public let cached: Bool
    public let errorMessage: String?
    public let cancelled: Bool

    public init(contentHash: ContentHash, profile: SonicDNAProfile? = nil,
                replayGainTrackDB: Double? = nil, peakLinear: Double? = nil,
                cached: Bool = false, errorMessage: String? = nil,
                cancelled: Bool = false) {
        self.contentHash = contentHash
        self.profile = profile
        self.replayGainTrackDB = replayGainTrackDB
        self.peakLinear = peakLinear
        self.cached = cached
        self.errorMessage = errorMessage
        self.cancelled = cancelled
    }
}

/// A snapshot of a batch run, emitted after every state change.
public struct BatchAnalysisProgress: Equatable, Sendable {
    public let total: Int
    public let completed: Int
    public let cachedHits: Int
    public let analyzed: Int
    public let failed: Int
    public let isRunning: Bool
    public let isPaused: Bool
    public let isCancelled: Bool
    /// The title of the most recently started track.
    public let currentTrackTitle: String?
    public let elapsedSeconds: Double
    /// Rough remaining time: the mean wall-clock per freshly analysed track
    /// times the tracks not yet completed. nil until something was analysed.
    public let estimatedRemainingSeconds: Double?

    public init(total: Int, completed: Int, cachedHits: Int, analyzed: Int,
                failed: Int, isRunning: Bool, isPaused: Bool, isCancelled: Bool,
                currentTrackTitle: String?, elapsedSeconds: Double,
                estimatedRemainingSeconds: Double?) {
        self.total = total
        self.completed = completed
        self.cachedHits = cachedHits
        self.analyzed = analyzed
        self.failed = failed
        self.isRunning = isRunning
        self.isPaused = isPaused
        self.isCancelled = isCancelled
        self.currentTrackTitle = currentTrackTitle
        self.elapsedSeconds = elapsedSeconds
        self.estimatedRemainingSeconds = estimatedRemainingSeconds
    }

    /// 0.0...1.0. An empty batch is trivially complete, matching
    /// `ArtworkBatchProgress.fractionCompleted`.
    public var fractionCompleted: Double {
        guard total > 0 else { return 1 }
        return min(1, max(0, Double(completed) / Double(total)))
    }
}

/// A persistent JSON disk cache of batch outcomes, one file per content
/// hash under `baseURL` — the same per-record convention as the `.dna`
/// sidecars. Each entry carries the file size and mtime the outcome was
/// analysed from; a lookup that mismatches on either is a miss, so an edited
/// file is never served a stale profile. Every read fails closed: a missing,
/// unreadable or corrupt entry is a clean miss, never a crash. Writes are
/// atomic and best-effort — a cache failure never fails the analysis.
///
/// The struct holds no mutable state, so concurrent workers can call it
/// directly; entries are keyed by hash, and `.atomic` writes mean a reader
/// always sees a complete old or new file.
public struct BatchLoudnessCache: Sendable {
    public let baseURL: URL

    public init(baseURL: URL) {
        self.baseURL = baseURL
    }

    /// The cache file for one content hash.
    public func fileURL(for contentHash: ContentHash) -> URL {
        baseURL.appendingPathComponent("\(contentHash.hex).batch-loudness.json")
    }

    private struct Entry: Codable {
        let contentHash: String
        let fileSizeBytes: Int64
        let modificationTimeInterval: TimeInterval
        let outcome: BatchTrackOutcome
    }

    /// The cached outcome for `item`, marked `cached: true`, or nil when the
    /// entry is absent, corrupt, or was taken from a different size or mtime.
    public func outcome(for item: BatchAnalysisItem) -> BatchTrackOutcome? {
        guard let data = try? Data(contentsOf: fileURL(for: item.contentHash)),
              let entry = try? JSONDecoder().decode(Entry.self, from: data) else {
            return nil
        }
        let mtimeDelta = abs(entry.modificationTimeInterval
            - item.modificationTime.timeIntervalSince1970)
        guard entry.contentHash == item.contentHash.hex,
              entry.outcome.contentHash == item.contentHash,
              entry.fileSizeBytes == item.fileSizeBytes,
              mtimeDelta < 0.000_001,
              entry.outcome.errorMessage == nil else {
            return nil
        }
        return BatchTrackOutcome(contentHash: entry.outcome.contentHash,
                                 profile: entry.outcome.profile,
                                 replayGainTrackDB: entry.outcome.replayGainTrackDB,
                                 peakLinear: entry.outcome.peakLinear,
                                 cached: true,
                                 cancelled: entry.outcome.cancelled)
    }

    /// Stores a successful outcome atomically. Failures are never cached: a
    /// transient read error must not poison the cache against a later,
    /// healthy run. Best-effort — a write error leaves the analysis result
    /// with the caller and simply costs a re-analysis next time.
    public func store(_ outcome: BatchTrackOutcome, for item: BatchAnalysisItem) {
        guard outcome.errorMessage == nil,
              !outcome.cancelled,
              outcome.contentHash == item.contentHash else { return }
        let entry = Entry(
            contentHash: item.contentHash.hex,
            fileSizeBytes: item.fileSizeBytes,
            modificationTimeInterval: item.modificationTime.timeIntervalSince1970,
            outcome: BatchTrackOutcome(contentHash: outcome.contentHash,
                                       profile: outcome.profile,
                                       replayGainTrackDB: outcome.replayGainTrackDB,
                                       peakLinear: outcome.peakLinear,
                                       cached: false,
                                       cancelled: false))
        do {
            try FileManager.default.createDirectory(
                at: baseURL, withIntermediateDirectories: true)
            let data = try JSONEncoder().encode(entry)
            try data.write(to: fileURL(for: item.contentHash), options: .atomic)
        } catch {
            // Best-effort cache; see the type comment.
        }
    }

    public func removeOutcome(for contentHash: ContentHash) {
        try? FileManager.default.removeItem(at: fileURL(for: contentHash))
    }

    public func removeAll() {
        try? FileManager.default.removeItem(at: baseURL)
    }
}

/// A thread-safe cancellation flag handed to in-flight analysis so
/// `cancel()` interrupts a track mid-decode, not just between tracks.
/// `SonicDNA.analyse` already polls a `cancelled` closure per read buffer.
private final class BatchCancellationToken: Sendable {
    private let state = Mutex(false)

    var isCancelled: Bool {
        state.withLock { value in value }
    }

    func cancel() {
        state.withLock { value in value = true }
    }
}

/// The batch runner. One batch runs at a time per analyzer; call `run` again
/// after it returns to start the next batch. Progress arrives through
/// `progressStream()` (call it before each run; the stream finishes when the
/// run ends) and/or the `setProgressHandler` callback, which is invoked
/// synchronously on the analyzer's actor and must not block.
public actor BatchSonicDNAAnalyzer {
    /// The injectable per-track analysis. The `Bool` closure reports
    /// cancellation and must be polled by long-running work; it is escaping
    /// so the analysis can hand it to a detached decode. The default
    /// (`makeDefaultAnalyzer`) runs the real `SonicDNA.analyse` plus an
    /// AVAudioFile loudness scan.
    public typealias AnalyzerClosure = @Sendable (BatchAnalysisItem, @escaping @Sendable () -> Bool)
        async throws -> BatchTrackOutcome

    /// The host's existing Sonic DNA store (for example the app's local
    /// `.dna` cache or the device's `Covers` sidecars). Consulted before any
    /// analysis; a hit skips the fingerprint pass but the loudness scan still
    /// reads the file, so only a `BatchLoudnessCache` hit is an instant
    /// `cachedHits` count.
    public typealias ProfileStore = @Sendable (BatchAnalysisItem) async -> SonicDNAProfile?

    /// The ReplayGain-style reference: -18 dBFS RMS.
    public static let replayGainReferenceRMS = pow(10.0, -18.0 / 20.0)

    /// Workers are spawned for the largest budget and gated by permits, so
    /// `setBudget(_:)` takes effect mid-run without respawning anything.
    private static let workerCeiling = BatchAnalysisBudget.fast.maxConcurrency

    public let cache: BatchLoudnessCache
    public private(set) var budget: BatchAnalysisBudget
    private let analyzer: AnalyzerClosure

    // Per-run state, all actor-isolated.
    private var pending: [BatchAnalysisItem] = []
    private var nextIndex = 0
    private var activeWorkers = 0
    private var completed = 0
    private var cachedHits = 0
    private var analyzed = 0
    private var failed = 0
    private var outcomesByHash: [ContentHash: BatchTrackOutcome] = [:]
    private var running = false
    private var paused = false
    private var cancelled = false
    private var currentTrackTitle: String?
    private var startDate: Date?
    private var cancellationToken = BatchCancellationToken()
    private var progressContinuation: AsyncStream<BatchAnalysisProgress>.Continuation?
    private var progressHandler: (@Sendable (BatchAnalysisProgress) -> Void)?

    /// - Parameters:
    ///   - cache: The persistent outcome cache, consulted before any audio
    ///     file is touched. Inject a temp directory in tests.
    ///   - budget: The concurrency budget; `.balanced` by default.
    ///   - profileStore: The host's existing Sonic DNA store, checked before
    ///     analysing. Ignored when `analyzer` is injected.
    ///   - analyzer: A custom per-track analysis, replacing the default real
    ///     one. Tests inject spies and probes through this.
    public init(cache: BatchLoudnessCache,
                budget: BatchAnalysisBudget = .balanced,
                profileStore: ProfileStore? = nil,
                analyzer: AnalyzerClosure? = nil) {
        self.cache = cache
        self.budget = budget
        self.analyzer = analyzer ?? Self.makeDefaultAnalyzer(profileStore: profileStore)
    }

    // MARK: - budget, pause, resume, cancel

    /// Changes the concurrency budget. Takes effect mid-run: workers waiting
    /// for a permit re-check on their next poll.
    public func setBudget(_ newBudget: BatchAnalysisBudget) {
        budget = newBudget
    }

    /// Pauses the in-flight run. Tracks already being analysed finish; no new
    /// track is started until `resume()`.
    public func pause() {
        guard running, !paused, !cancelled else { return }
        paused = true
        emitProgress()
    }

    public func resume() {
        guard running, paused else { return }
        paused = false
        emitProgress()
    }

    /// Cancels the in-flight run. In-flight analysis is interrupted through
    /// the cancellation token; waiting workers stop within one poll. Takes
    /// effect only while a run is in flight — call it after the run has
    /// started (watch `snapshot().isRunning`).
    public func cancel() {
        guard running, !cancelled else { return }
        cancelled = true
        paused = false
        cancellationToken.cancel()
        emitProgress()
    }

    // MARK: - progress

    /// A stream of progress snapshots for the next run. Any previous stream
    /// is finished; the returned stream finishes when the run ends.
    public func progressStream() -> AsyncStream<BatchAnalysisProgress> {
        progressContinuation?.finish()
        let (stream, continuation) = AsyncStream.makeStream(of: BatchAnalysisProgress.self)
        progressContinuation = continuation
        return stream
    }

    /// A callback invoked with every progress snapshot, on the analyzer's
    /// actor. Keep it fast and non-blocking.
    public func setProgressHandler(_ handler: (@Sendable (BatchAnalysisProgress) -> Void)?) {
        progressHandler = handler
    }

    /// The current progress snapshot, at any time.
    public func snapshot() -> BatchAnalysisProgress {
        makeProgress()
    }

    // MARK: - the batch

    /// Runs one batch over `items` and returns the outcomes in item order.
    /// Items never dispensed (because the run was cancelled) have no outcome.
    /// Items should carry unique content hashes. Calling `run` while a batch
    /// is in flight returns an empty array.
    @discardableResult
    public func run(items: [BatchAnalysisItem]) async -> [BatchTrackOutcome] {
        guard !running else { return [] }

        pending = items
        nextIndex = 0
        activeWorkers = 0
        completed = 0
        cachedHits = 0
        analyzed = 0
        failed = 0
        outcomesByHash = [:]
        paused = false
        cancelled = false
        currentTrackTitle = nil
        startDate = Date()
        cancellationToken = BatchCancellationToken()
        running = true
        emitProgress()

        await withTaskGroup(of: Void.self) { group in
            for _ in 0..<Self.workerCeiling {
                group.addTask { await self.workerLoop() }
            }
        }

        running = false
        currentTrackTitle = nil
        emitProgress()
        progressContinuation?.finish()
        progressContinuation = nil
        return pending.compactMap { outcomesByHash[$0.contentHash] }
    }

    // MARK: - workers

    private struct WorkLease: Sendable {
        let item: BatchAnalysisItem
        let token: BatchCancellationToken
    }

    /// Hands out the next item when the budget allows, or nil when the batch
    /// is finished or cancelled. Waits by polling: a parked continuation that
    /// nobody resumes would hang the task group, while a poll always
    /// re-checks pause, budget and cancellation.
    private func acquireWork() async -> WorkLease? {
        while true {
            if Task.isCancelled {
                if !cancelled {
                    cancelled = true
                    cancellationToken.cancel()
                    emitProgress()
                }
                return nil
            }
            if cancelled { return nil }
            if nextIndex >= pending.count { return nil }
            if !paused && activeWorkers < budget.maxConcurrency {
                activeWorkers += 1
                let item = pending[nextIndex]
                nextIndex += 1
                currentTrackTitle = item.title
                emitProgress()
                return WorkLease(item: item, token: cancellationToken)
            }
            try? await Task.sleep(for: .milliseconds(5))
        }
    }

    nonisolated private func workerLoop() async {
        while let lease = await acquireWork() {
            let outcome = await analyzeLeased(lease)
            await completeWork(lease: lease, outcome: outcome)
        }
    }

    /// Analyses one leased item off-actor. The persistent cache is consulted
    /// first, before the audio file is touched, so an already-analysed track
    /// is an instant hit.
    nonisolated private func analyzeLeased(_ lease: WorkLease) async -> BatchTrackOutcome {
        let item = lease.item
        if let cached = cache.outcome(for: item) {
            return cached
        }
        do {
            let outcome = try await analyzer(item, { lease.token.isCancelled })
            cache.store(outcome, for: item)
            return outcome
        } catch is CancellationError {
            return BatchTrackOutcome(contentHash: item.contentHash,
                                     cancelled: true)
        } catch {
            return BatchTrackOutcome(contentHash: item.contentHash,
                                     errorMessage: String(describing: error))
        }
    }

    private func completeWork(lease: WorkLease, outcome: BatchTrackOutcome) {
        activeWorkers -= 1
        completed += 1
        if outcome.cached {
            cachedHits += 1
        } else if outcome.cancelled {
            // Cancelled by the person — not a failure, not an analysis.
            // The track simply did not finish; `failed` stays accurate.
        } else if outcome.errorMessage != nil {
            failed += 1
        } else {
            analyzed += 1
        }
        outcomesByHash[lease.item.contentHash] = outcome
        emitProgress()
    }

    // MARK: - progress assembly

    private func makeProgress() -> BatchAnalysisProgress {
        let elapsed = startDate.map { Date().timeIntervalSince($0) } ?? 0
        var estimate: Double?
        if analyzed > 0, let start = startDate {
            let perAnalyzed = Date().timeIntervalSince(start) / Double(analyzed)
            estimate = perAnalyzed * Double(max(0, pending.count - completed))
        }
        return BatchAnalysisProgress(
            total: pending.count,
            completed: completed,
            cachedHits: cachedHits,
            analyzed: analyzed,
            failed: failed,
            isRunning: running,
            isPaused: paused,
            isCancelled: cancelled,
            currentTrackTitle: currentTrackTitle,
            elapsedSeconds: elapsed,
            estimatedRemainingSeconds: estimate)
    }

    private func emitProgress() {
        let progress = makeProgress()
        progressContinuation?.yield(progress)
        progressHandler?(progress)
    }

    // MARK: - the default real analysis

    /// The default analyzer: the host's stored profile when the store has one
    /// for this exact fingerprint, otherwise the real `SonicDNA.analyse`;
    /// plus an AVAudioFile loudness scan whose RMS feeds the existing
    /// `MasteringVault.loudnessAdjustmentDB` for the ReplayGain-style track
    /// gain. The blocking decode runs detached so the cooperative pool is
    /// never parked on file I/O.
    public static func makeDefaultAnalyzer(profileStore: ProfileStore? = nil) -> AnalyzerClosure {
        { item, cancelled in
            let fingerprint = item.contentHash.contentHashLow
            let stored = await profileStore?(item)
            return try await Task.detached(priority: .utility) { () -> BatchTrackOutcome in
                let profile: SonicDNAProfile
                if let stored, stored.hash == fingerprint {
                    profile = stored
                } else {
                    profile = try SonicDNA.analyse(item.fileURL, hash: fingerprint,
                                                   cancelled: cancelled)
                }
                let loudness = try scanLoudness(fileURL: item.fileURL, cancelled: cancelled)
                let gainDB = MasteringVault.loudnessAdjustmentDB(
                    referenceRMS: replayGainReferenceRMS,
                    candidateRMS: loudness.rms)
                return BatchTrackOutcome(contentHash: item.contentHash,
                                         profile: profile,
                                         replayGainTrackDB: gainDB,
                                         peakLinear: loudness.peakLinear,
                                         cached: false)
            }.value
        }
    }

    /// One sequential decode pass computing the RMS across every channel and
    /// frame and the peak absolute sample value. Same reading pattern as
    /// `SonicDNA.analyse`; throws on unreadable or empty audio and when
    /// cancelled.
    public static func scanLoudness(fileURL: URL,
                                    cancelled: @Sendable () -> Bool = { false })
        throws -> (rms: Double, peakLinear: Double) {
        let file = try AVAudioFile(forReading: fileURL,
                                   commonFormat: .pcmFormatFloat32, interleaved: false)
        let format = file.processingFormat
        let channels = Int(format.channelCount)
        let length = file.length
        guard length > 0, channels > 0,
              let buffer = AVAudioPCMBuffer(pcmFormat: format, frameCapacity: 8192),
              let samples = buffer.floatChannelData else {
            throw CocoaError(.fileReadCorruptFile)
        }
        var sumSquares = 0.0
        var peak: Float = 0
        var valueCount = 0
        var position: Int64 = 0
        while position < length {
            try Task.checkCancellation()
            if cancelled() { throw CancellationError() }
            try file.read(into: buffer,
                          frameCount: AVAudioFrameCount(min(8192, length - position)))
            let frames = Int(buffer.frameLength)
            if frames == 0 { break }
            for channel in 0..<channels {
                let pointer = samples[channel]
                var squares: Float = 0
                var magnitude: Float = 0
                vDSP_svesq(pointer, 1, &squares, vDSP_Length(frames))
                vDSP_maxmgv(pointer, 1, &magnitude, vDSP_Length(frames))
                sumSquares += Double(squares)
                peak = max(peak, magnitude)
            }
            valueCount += frames * channels
            position += Int64(frames)
        }
        guard valueCount > 0, sumSquares.isFinite, sumSquares >= 0 else {
            throw CocoaError(.fileReadCorruptFile)
        }
        return (sqrt(sumSquares / Double(valueCount)), Double(peak))
    }
}
