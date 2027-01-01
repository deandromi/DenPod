// DenPod companion tests — batch Sonic DNA & loudness analysis: real
// synthesized WAV fixtures through the real `SonicDNA.analyse`, cache hits
// and invalidation, concurrency budget enforcement, pause/resume, cancel and
// per-track error resilience.

import AVFoundation
import XCTest
@testable import DenPodCompanion

/// Records which tracks the injected analyzer was asked to analyse. Its
/// outcome carries an error message on purpose: failures are never cached,
/// so a spy invocation cannot poison the cache legs of a test.
private actor InvocationSpy {
    private var hashes: [ContentHash] = []

    func record(_ hash: ContentHash) {
        hashes.append(hash)
    }

    var count: Int { hashes.count }

    var closure: BatchSonicDNAAnalyzer.AnalyzerClosure {
        { item, _ in
            await self.record(item.contentHash)
            return BatchTrackOutcome(contentHash: item.contentHash,
                                     errorMessage: "spy invoked")
        }
    }
}

/// Measures the peak number of analyzer closures inside their critical
/// section at the same time — the concurrency the engine actually allowed.
private actor ConcurrencyProbe {
    private var active = 0
    private var maximum = 0

    func enter() {
        active += 1
        maximum = max(maximum, active)
    }

    func leave() {
        active -= 1
    }

    var maxObserved: Int { maximum }

    func makeClosure(milliseconds: Int) -> BatchSonicDNAAnalyzer.AnalyzerClosure {
        { [self] item, _ in
            await enter()
            try? await Task.sleep(for: .milliseconds(milliseconds))
            await leave()
            return BatchTrackOutcome(contentHash: item.contentHash, profile: nil,
                                     replayGainTrackDB: 0, peakLinear: 1, cached: false)
        }
    }
}

/// Records the titles of tracks whose analysis started.
private actor StartLog {
    private var titles: [String] = []

    func record(_ title: String) {
        titles.append(title)
    }

    var count: Int { titles.count }
}

/// A lock-protected box for the synchronous progress handler callback,
/// mirroring the ArtworkBatchServiceTests convention.
private final class ProgressBox: @unchecked Sendable {
    private let lock = NSLock()
    private var _values: [BatchAnalysisProgress] = []

    func append(_ value: BatchAnalysisProgress) {
        lock.lock()
        _values.append(value)
        lock.unlock()
    }

    var values: [BatchAnalysisProgress] {
        lock.lock()
        defer { lock.unlock() }
        return _values
    }
}

final class BatchSonicDNAAnalyzerTests: XCTestCase {

    // MARK: - fixtures

    private func temporaryDirectory(_ label: String) throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodBatchSonicDNA-\(label)-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    /// Synthesizes a stereo sine WAV through AVAudioFile, the same fixture
    /// style `SonicDNATests` uses.
    private func writeWAV(to url: URL, frequency: Double, seconds: Double = 0.5,
                          sampleRate: Double = 16000, gain: Double = 0.5) throws {
        let format = try XCTUnwrap(
            AVAudioFormat(standardFormatWithSampleRate: sampleRate, channels: 2))
        let frameCount = AVAudioFrameCount(seconds * sampleRate)
        let buffer = try XCTUnwrap(AVAudioPCMBuffer(pcmFormat: format,
                                                    frameCapacity: frameCount))
        buffer.frameLength = frameCount
        for frame in 0..<Int(frameCount) {
            let value = Float(gain * sin(Double(frame) * 2.0 * .pi * frequency / sampleRate))
            buffer.floatChannelData![0][frame] = value
            buffer.floatChannelData![1][frame] = value
        }
        let output = try AVAudioFile(forWriting: url, settings: format.settings)
        try output.write(from: buffer)
    }

    private func makeItem(url: URL, title: String) throws -> BatchAnalysisItem {
        try BatchAnalysisItem.fromFile(url, title: title, artist: "Batch Artist")
    }

    /// Hand-built items with synthetic hashes and missing files: for tests
    /// whose injected analyzer never reads audio.
    private func makeSyntheticItems(count: Int, root: URL) -> [BatchAnalysisItem] {
        (0..<count).map { index in
            BatchAnalysisItem(
                id: "item-\(index)",
                contentHash: ContentHash.of(data: Data("synthetic-\(index)".utf8)),
                fileURL: root.appendingPathComponent("missing-\(index).wav"),
                title: "Synthetic \(index)",
                artist: "Probe",
                fileSizeBytes: 1000 + Int64(index),
                modificationTime: Date(timeIntervalSince1970: 1_700_000_000 + Double(index)))
        }
    }

    private func makeCache(root: URL) -> BatchLoudnessCache {
        BatchLoudnessCache(baseURL: root.appendingPathComponent("cache", isDirectory: true))
    }

    /// Polls the analyzer snapshot until `condition` holds or the timeout
    /// elapses; returns the last snapshot either way.
    @discardableResult
    private func waitUntil(_ analyzer: BatchSonicDNAAnalyzer,
                           timeoutMilliseconds: Int = 10_000,
                           _ condition: (BatchAnalysisProgress) -> Bool) async -> BatchAnalysisProgress {
        var snapshot = await analyzer.snapshot()
        for _ in 0..<max(1, timeoutMilliseconds / 10) {
            if condition(snapshot) { return snapshot }
            try? await Task.sleep(for: .milliseconds(10))
            snapshot = await analyzer.snapshot()
        }
        return snapshot
    }

    /// Races an async operation against a timeout; nil when the timeout wins.
    private func awaitWithTimeout<T: Sendable>(
        _ operation: @Sendable @escaping () async -> T,
        seconds: Double
    ) async -> T? {
        await withTaskGroup(of: T?.self) { group in
            group.addTask { await operation() }
            group.addTask {
                try? await Task.sleep(for: .milliseconds(Int(seconds * 1000)))
                return nil as T?
            }
            guard let first = await group.next() else { return nil }
            group.cancelAll()
            return first
        }
    }

    // MARK: - budget and progress value types

    func testBudgetValuesAndCodableRoundTrip() throws {
        XCTAssertEqual(BatchAnalysisBudget.quiet.maxConcurrency, 1)
        XCTAssertEqual(BatchAnalysisBudget.balanced.maxConcurrency, 2)
        XCTAssertEqual(BatchAnalysisBudget.fast.maxConcurrency, 4)
        XCTAssertEqual(BatchAnalysisBudget.allCases.count, 3)
        XCTAssertEqual(BatchAnalysisBudget.quiet.displayName, "Quiet")
        XCTAssertEqual(BatchAnalysisBudget.balanced.displayName, "Balanced")
        XCTAssertEqual(BatchAnalysisBudget.fast.displayName, "Fast")
        XCTAssertEqual(BatchAnalysisBudget.balanced.rawValue, "balanced")

        let data = try JSONEncoder().encode(BatchAnalysisBudget.fast)
        XCTAssertEqual(try JSONDecoder().decode(BatchAnalysisBudget.self, from: data), .fast)
    }

    func testProgressFractionCompleted() {
        func progress(total: Int, completed: Int) -> BatchAnalysisProgress {
            BatchAnalysisProgress(total: total, completed: completed, cachedHits: 0,
                                  analyzed: 0, failed: 0, isRunning: true, isPaused: false,
                                  isCancelled: false, currentTrackTitle: nil,
                                  elapsedSeconds: 0, estimatedRemainingSeconds: nil)
        }
        XCTAssertEqual(progress(total: 0, completed: 0).fractionCompleted, 1.0)
        XCTAssertEqual(progress(total: 4, completed: 0).fractionCompleted, 0.0)
        XCTAssertEqual(progress(total: 4, completed: 2).fractionCompleted, 0.5)
        XCTAssertEqual(progress(total: 4, completed: 4).fractionCompleted, 1.0)
    }

    // MARK: - full batch with the real analyzer

    func testFullBatchAnalysisWithRealWAVs() async throws {
        let root = try temporaryDirectory("full")
        defer { try? FileManager.default.removeItem(at: root) }

        let frequencies = [220.0, 440.0, 880.0]
        let items = try frequencies.enumerated().map { index, frequency in
            let url = root.appendingPathComponent("tone-\(index).wav")
            try writeWAV(to: url, frequency: frequency)
            return try makeItem(url: url, title: "Tone \(index)")
        }

        let analyzer = BatchSonicDNAAnalyzer(cache: makeCache(root: root), budget: .fast)
        let stream = await analyzer.progressStream()
        let collector = Task { () -> [BatchAnalysisProgress] in
            var values: [BatchAnalysisProgress] = []
            for await value in stream { values.append(value) }
            return values
        }

        let outcomes = await analyzer.run(items: items)
        let progressValues = await collector.value

        XCTAssertEqual(outcomes.count, items.count)
        for (outcome, item) in zip(outcomes, items) {
            XCTAssertEqual(outcome.contentHash, item.contentHash)
            XCTAssertNil(outcome.errorMessage)
            XCTAssertFalse(outcome.cached)

            // The real SonicDNA.analyse produced the profile.
            let profile = try XCTUnwrap(outcome.profile)
            XCTAssertEqual(profile.hash, item.contentHash.contentHashLow)
            XCTAssertEqual(profile.waveform.count, 74)
            XCTAssertEqual(profile.bands.count, 8)

            // The loudness scan ran: peak near the 0.5 sine gain, and the
            // ReplayGain-style gain attenuates this loud track toward the
            // -18 dBFS reference (about -9 dB), inside the ±18 dB clamp.
            let peak = try XCTUnwrap(outcome.peakLinear)
            XCTAssertEqual(peak, 0.5, accuracy: 0.02)
            let gain = try XCTUnwrap(outcome.replayGainTrackDB)
            XCTAssertEqual(gain, -8.97, accuracy: 1.5)
        }

        let final = await analyzer.snapshot()
        XCTAssertEqual(final.total, items.count)
        XCTAssertEqual(final.completed, items.count)
        XCTAssertEqual(final.analyzed, items.count)
        XCTAssertEqual(final.cachedHits, 0)
        XCTAssertEqual(final.failed, 0)
        XCTAssertFalse(final.isRunning)
        XCTAssertFalse(final.isPaused)
        XCTAssertFalse(final.isCancelled)
        XCTAssertEqual(final.fractionCompleted, 1.0)

        // The progress stream carried the run from start to finish.
        XCTAssertFalse(progressValues.isEmpty)
        XCTAssertEqual(progressValues.last?.completed, items.count)
        XCTAssertEqual(progressValues.last?.fractionCompleted, 1.0)
        XCTAssertTrue(zip(progressValues, progressValues.dropFirst())
            .allSatisfy { $0.completed <= $1.completed })
    }

    // MARK: - cache hits and invalidation

    func testSecondRunIsFullyCachedAndInvalidatedByMtimeAndSize() async throws {
        let root = try temporaryDirectory("cache")
        defer { try? FileManager.default.removeItem(at: root) }

        let url = root.appendingPathComponent("track.wav")
        try writeWAV(to: url, frequency: 330)
        let item = try makeItem(url: url, title: "Cached Track")
        let cache = makeCache(root: root)

        // First run: the real analyzer populates the cache.
        let first = BatchSonicDNAAnalyzer(cache: cache, budget: .balanced)
        let firstOutcomes = await first.run(items: [item])
        XCTAssertEqual(firstOutcomes.count, 1)
        XCTAssertFalse(try XCTUnwrap(firstOutcomes.first).cached)
        XCTAssertNil(firstOutcomes.first?.errorMessage)

        // Second run: a spy analyzer that must never be invoked.
        let spy = InvocationSpy()
        let second = BatchSonicDNAAnalyzer(cache: cache, budget: .balanced,
                                           analyzer: await spy.closure)
        let secondOutcomes = await second.run(items: [item])
        let spyCountAfterSecond = await spy.count
        XCTAssertEqual(spyCountAfterSecond, 0, "cache hit must not touch the analyzer")
        let secondOutcome = try XCTUnwrap(secondOutcomes.first)
        XCTAssertTrue(secondOutcome.cached)
        XCTAssertEqual(secondOutcome.profile, firstOutcomes.first?.profile)
        XCTAssertEqual(try XCTUnwrap(secondOutcome.replayGainTrackDB),
                       try XCTUnwrap(firstOutcomes.first?.replayGainTrackDB), accuracy: 0.0001)
        XCTAssertEqual(try XCTUnwrap(secondOutcome.peakLinear),
                       try XCTUnwrap(firstOutcomes.first?.peakLinear), accuracy: 0.0001)
        let secondFinal = await second.snapshot()
        XCTAssertEqual(secondFinal.cachedHits, 1)
        XCTAssertEqual(secondFinal.analyzed, 0)
        XCTAssertEqual(secondFinal.completed, 1)

        // Same bytes, new mtime: the hash is unchanged but the cache key
        // moved, so the track is re-analysed.
        let later = Date().addingTimeInterval(60)
        try FileManager.default.setAttributes([.modificationDate: later],
                                              ofItemAtPath: url.path)
        let touchedItem = try makeItem(url: url, title: "Cached Track")
        XCTAssertEqual(touchedItem.contentHash, item.contentHash)
        XCTAssertNotEqual(touchedItem.modificationTime, item.modificationTime)
        let third = BatchSonicDNAAnalyzer(cache: cache, budget: .balanced,
                                          analyzer: await spy.closure)
        let thirdOutcomes = await third.run(items: [touchedItem])
        let spyCountAfterThird = await spy.count
        XCTAssertEqual(spyCountAfterThird, 1, "mtime change must invalidate the entry")
        XCTAssertFalse(try XCTUnwrap(thirdOutcomes.first).cached)

        // Same hash and mtime, different size (hand-built item): also a miss.
        let resized = BatchAnalysisItem(id: item.id, contentHash: item.contentHash,
                                        fileURL: item.fileURL, title: item.title,
                                        artist: item.artist,
                                        fileSizeBytes: item.fileSizeBytes + 1,
                                        modificationTime: item.modificationTime)
        let fourth = BatchSonicDNAAnalyzer(cache: cache, budget: .balanced,
                                           analyzer: await spy.closure)
        let fourthOutcomes = await fourth.run(items: [resized])
        let spyCountAfterFourth = await spy.count
        XCTAssertEqual(spyCountAfterFourth, 2, "size change must invalidate the entry")
        XCTAssertFalse(try XCTUnwrap(fourthOutcomes.first).cached)
    }

    func testCorruptCacheEntryFailsClosed() throws {
        let root = try temporaryDirectory("corruptcache")
        defer { try? FileManager.default.removeItem(at: root) }
        let cache = makeCache(root: root)
        let item = makeSyntheticItems(count: 1, root: root)[0]

        // Garbage where the entry would live: a clean miss, no crash.
        try FileManager.default.createDirectory(at: cache.baseURL,
                                                withIntermediateDirectories: true)
        try Data("not json at all".utf8).write(to: cache.fileURL(for: item.contentHash))
        XCTAssertNil(cache.outcome(for: item))

        // A valid entry hits and comes back marked cached.
        let outcome = BatchTrackOutcome(contentHash: item.contentHash, profile: nil,
                                        replayGainTrackDB: -3, peakLinear: 0.5)
        cache.store(outcome, for: item)
        let hit = try XCTUnwrap(cache.outcome(for: item))
        XCTAssertTrue(hit.cached)
        XCTAssertEqual(hit.replayGainTrackDB, -3)

        // The same hash with a different mtime is a miss again.
        let moved = BatchAnalysisItem(id: item.id, contentHash: item.contentHash,
                                      fileURL: item.fileURL, title: item.title,
                                      artist: item.artist,
                                      fileSizeBytes: item.fileSizeBytes,
                                      modificationTime: item.modificationTime.addingTimeInterval(30))
        XCTAssertNil(cache.outcome(for: moved))

        // Failures are never stored.
        let failed = BatchTrackOutcome(contentHash: item.contentHash,
                                       errorMessage: "boom")
        cache.store(failed, for: moved)
        XCTAssertNil(cache.outcome(for: moved))
    }

    // MARK: - concurrency budget enforcement

    func testQuietBudgetNeverExceedsOneWorker() async throws {
        let root = try temporaryDirectory("quiet")
        defer { try? FileManager.default.removeItem(at: root) }
        let probe = ConcurrencyProbe()
        let analyzer = BatchSonicDNAAnalyzer(cache: makeCache(root: root), budget: .quiet,
                                             analyzer: await probe.makeClosure(milliseconds: 60))
        let items = makeSyntheticItems(count: 6, root: root)

        let outcomes = await analyzer.run(items: items)
        XCTAssertEqual(outcomes.count, items.count)
        let maximum = await probe.maxObserved
        XCTAssertEqual(maximum, 1,
                       ".quiet must never run more than one analyzer at once")
        let final = await analyzer.snapshot()
        XCTAssertEqual(final.completed, items.count)
        XCTAssertEqual(final.analyzed, items.count)
        XCTAssertEqual(final.failed, 0)
    }

    func testBalancedBudgetNeverExceedsTwoWorkers() async throws {
        let root = try temporaryDirectory("balanced")
        defer { try? FileManager.default.removeItem(at: root) }
        let probe = ConcurrencyProbe()
        let analyzer = BatchSonicDNAAnalyzer(cache: makeCache(root: root), budget: .balanced,
                                             analyzer: await probe.makeClosure(milliseconds: 60))
        let items = makeSyntheticItems(count: 6, root: root)

        let outcomes = await analyzer.run(items: items)
        XCTAssertEqual(outcomes.count, items.count)
        let maximum = await probe.maxObserved
        XCTAssertEqual(maximum, 2,
                       ".balanced must use both workers but never a third")
        let final = await analyzer.snapshot()
        XCTAssertEqual(final.completed, items.count)
        XCTAssertEqual(final.failed, 0)
    }

    func testSetBudgetMidRunRaisesConcurrency() async throws {
        let root = try temporaryDirectory("setbudget")
        defer { try? FileManager.default.removeItem(at: root) }
        let probe = ConcurrencyProbe()
        let analyzer = BatchSonicDNAAnalyzer(cache: makeCache(root: root), budget: .quiet,
                                             analyzer: await probe.makeClosure(milliseconds: 80))
        let items = makeSyntheticItems(count: 8, root: root)

        let runTask = Task { await analyzer.run(items: items) }
        let started = await waitUntil(analyzer) { $0.completed >= 2 }
        XCTAssertTrue(started.isRunning, "batch did not start")
        let quietMaximum = await probe.maxObserved
        XCTAssertEqual(quietMaximum, 1, "quiet phase must stay serial")

        await analyzer.setBudget(.fast)
        let outcomes = await runTask.value
        XCTAssertEqual(outcomes.count, items.count)
        let maximum = await probe.maxObserved
        XCTAssertGreaterThanOrEqual(maximum, 2,
                                    "setBudget(.fast) must raise concurrency mid-run")
        XCTAssertLessThanOrEqual(maximum, BatchAnalysisBudget.fast.maxConcurrency)
    }

    // MARK: - pause, resume, cancel

    func testPauseResumeMidBatch() async throws {
        let root = try temporaryDirectory("pause")
        defer { try? FileManager.default.removeItem(at: root) }
        let log = StartLog()
        let closure: BatchSonicDNAAnalyzer.AnalyzerClosure = { item, _ in
            await log.record(item.title)
            try? await Task.sleep(for: .milliseconds(120))
            return BatchTrackOutcome(contentHash: item.contentHash, profile: nil,
                                     replayGainTrackDB: 0, peakLinear: 1, cached: false)
        }
        let analyzer = BatchSonicDNAAnalyzer(cache: makeCache(root: root), budget: .quiet,
                                             analyzer: closure)
        let items = makeSyntheticItems(count: 6, root: root)

        let runTask = Task { await analyzer.run(items: items) }
        let started = await waitUntil(analyzer) { $0.completed >= 1 }
        XCTAssertTrue(started.isRunning, "batch did not start")

        await analyzer.pause()
        let pausedSnapshot = await analyzer.snapshot()
        XCTAssertTrue(pausedSnapshot.isPaused)
        let completedAtPause = pausedSnapshot.completed
        let startsAtPause = await log.count

        // While paused no new track may start; at most the one already in
        // flight finishes. A broken pause would show several more starts
        // across this 400 ms window (items take 120 ms each).
        try? await Task.sleep(for: .milliseconds(400))
        let duringPause = await analyzer.snapshot()
        let startsDuringPause = await log.count
        XCTAssertTrue(duringPause.isPaused)
        XCTAssertLessThanOrEqual(duringPause.completed, completedAtPause + 1)
        XCTAssertLessThanOrEqual(startsDuringPause, startsAtPause + 1)

        await analyzer.resume()
        let outcomes = await runTask.value
        XCTAssertEqual(outcomes.count, items.count)
        let final = await analyzer.snapshot()
        let totalStarts = await log.count
        XCTAssertEqual(final.completed, items.count)
        XCTAssertFalse(final.isPaused)
        XCTAssertFalse(final.isCancelled)
        XCTAssertEqual(totalStarts, items.count)
    }

    func testCancelMidBatchStopsPromptly() async throws {
        let root = try temporaryDirectory("cancel")
        defer { try? FileManager.default.removeItem(at: root) }
        let log = StartLog()
        // ~300 ms of token-aware work per item, so cancel() interrupts the
        // in-flight analysis instead of waiting it out.
        let closure: BatchSonicDNAAnalyzer.AnalyzerClosure = { item, cancelled in
            await log.record(item.title)
            for _ in 0..<30 {
                if cancelled() { throw CancellationError() }
                try? await Task.sleep(for: .milliseconds(10))
            }
            return BatchTrackOutcome(contentHash: item.contentHash, profile: nil,
                                     replayGainTrackDB: 0, peakLinear: 1, cached: false)
        }
        let analyzer = BatchSonicDNAAnalyzer(cache: makeCache(root: root), budget: .balanced,
                                             analyzer: closure)
        let items = makeSyntheticItems(count: 10, root: root)

        let runTask = Task { await analyzer.run(items: items) }
        let started = await waitUntil(analyzer) { $0.completed >= 1 }
        XCTAssertTrue(started.isRunning, "batch did not start")

        await analyzer.cancel()

        let outcomes = await awaitWithTimeout({ await runTask.value }, seconds: 15)
        let finished = try XCTUnwrap(outcomes,
                                     "cancelled batch did not finish within 15 seconds")
        XCTAssertLessThan(finished.count, items.count,
                          "cancel must stop the batch before every item is dispensed")
        let final = await analyzer.snapshot()
        let totalStarts = await log.count
        XCTAssertTrue(final.isCancelled)
        XCTAssertFalse(final.isRunning)
        XCTAssertFalse(final.isPaused)
        XCTAssertLessThan(final.completed, items.count)
        XCTAssertLessThan(totalStarts, items.count)
    }

    // MARK: - regression: cancelled tracks are not failures (M4)

    /// When the person cancels a batch, tracks interrupted mid-analysis must
    /// NOT be counted as failures. The `failed` count reports genuine errors
    /// only; cancelled tracks are simply unfinished.
    func testCancelledBatchReportsZeroFailed() async throws {
        let root = try temporaryDirectory("cancel-not-failed")
        defer { try? FileManager.default.removeItem(at: root) }

        // Each item polls the cancellation token and throws CancellationError
        // when cancelled — mirroring how SonicDNA.analyse behaves.
        let closure: BatchSonicDNAAnalyzer.AnalyzerClosure = { item, cancelled in
            for _ in 0..<50 {
                if cancelled() { throw CancellationError() }
                try? await Task.sleep(for: .milliseconds(10))
            }
            return BatchTrackOutcome(contentHash: item.contentHash, profile: nil,
                                     replayGainTrackDB: 0, peakLinear: 1, cached: false)
        }
        let analyzer = BatchSonicDNAAnalyzer(cache: makeCache(root: root),
                                             budget: .balanced,
                                             analyzer: closure)
        let items = makeSyntheticItems(count: 10, root: root)

        let runTask = Task { await analyzer.run(items: items) }
        let started = await waitUntil(analyzer) { $0.completed >= 1 }
        XCTAssertTrue(started.isRunning, "batch did not start")

        await analyzer.cancel()

        let outcomes = await awaitWithTimeout({ await runTask.value }, seconds: 15)
        let finished = try XCTUnwrap(outcomes, "cancelled batch did not finish")

        // Every returned outcome that was interrupted must be marked
        // cancelled, not failed.
        for outcome in finished {
            if outcome.cancelled {
                XCTAssertNil(outcome.errorMessage,
                             "cancelled outcome must not carry an error message")
            }
        }

        let final = await analyzer.snapshot()
        XCTAssertTrue(final.isCancelled)
        XCTAssertEqual(final.failed, 0,
                       "cancelled tracks must NOT be counted as failed")
        XCTAssertLessThan(final.completed, items.count,
                          "cancel must stop before every item completes")
    }

    /// A cancelled outcome carries `cancelled: true` and no error message,
    /// and the cache refuses to store it.
    func testCancelledOutcomeIsNotCached() async throws {
        let root = try temporaryDirectory("cancel-not-cached")
        defer { try? FileManager.default.removeItem(at: root) }
        let cache = makeCache(root: root)
        let item = makeSyntheticItems(count: 1, root: root)[0]

        let cancelled = BatchTrackOutcome(contentHash: item.contentHash,
                                          cancelled: true)
        XCTAssertTrue(cancelled.cancelled)
        XCTAssertNil(cancelled.errorMessage)

        cache.store(cancelled, for: item)
        XCTAssertNil(cache.outcome(for: item),
                     "cancelled outcomes must never be cached")
    }

    // MARK: - error resilience

    func testErrorResilienceKeepsBatchGoing() async throws {
        let root = try temporaryDirectory("errors")
        defer { try? FileManager.default.removeItem(at: root) }

        let goodURL = root.appendingPathComponent("good.wav")
        try writeWAV(to: goodURL, frequency: 440)
        let corruptURL = root.appendingPathComponent("corrupt.wav")
        try Data("this is not audio at all".utf8).write(to: corruptURL)
        let missingURL = root.appendingPathComponent("missing.wav")

        let goodItem = try makeItem(url: goodURL, title: "Good")
        let corruptItem = try makeItem(url: corruptURL, title: "Corrupt")
        let missingItem = BatchAnalysisItem(
            id: "missing",
            contentHash: ContentHash.of(data: Data("missing".utf8)),
            fileURL: missingURL, title: "Missing", artist: "Batch Artist",
            fileSizeBytes: 123, modificationTime: Date())

        let analyzer = BatchSonicDNAAnalyzer(cache: makeCache(root: root), budget: .fast)
        let outcomes = await analyzer.run(items: [goodItem, corruptItem, missingItem])

        XCTAssertEqual(outcomes.count, 3, "one bad track must not abort the batch")
        let good = try XCTUnwrap(outcomes.first { $0.contentHash == goodItem.contentHash })
        XCTAssertNil(good.errorMessage)
        XCTAssertNotNil(good.profile)
        let corrupt = try XCTUnwrap(outcomes.first { $0.contentHash == corruptItem.contentHash })
        XCTAssertNotNil(corrupt.errorMessage)
        XCTAssertNil(corrupt.profile)
        let missing = try XCTUnwrap(outcomes.first { $0.contentHash == missingItem.contentHash })
        XCTAssertNotNil(missing.errorMessage)
        XCTAssertNil(missing.profile)

        let final = await analyzer.snapshot()
        XCTAssertEqual(final.completed, 3)
        XCTAssertEqual(final.analyzed, 1)
        XCTAssertEqual(final.failed, 2)
        XCTAssertEqual(final.cachedHits, 0)
        XCTAssertFalse(final.isCancelled)
    }

    // MARK: - existing profile store

    func testProfileStoreHitReusesStoredProfile() async throws {
        let root = try temporaryDirectory("store")
        defer { try? FileManager.default.removeItem(at: root) }
        let url = root.appendingPathComponent("track.wav")
        try writeWAV(to: url, frequency: 275)
        let item = try makeItem(url: url, title: "Stored")
        let fingerprint = item.contentHash.contentHashLow

        // A distinctive profile no real analysis of this sine would produce.
        let stored = SonicDNA(hash: fingerprint,
                              waveform: [UInt8](repeating: 7, count: 74),
                              bands: [UInt8](repeating: 42, count: 8),
                              energy: 100, dynamics: 100, bpm: 120, pulse: 100)
        let profileStore: BatchSonicDNAAnalyzer.ProfileStore = { _ in stored }

        let analyzer = BatchSonicDNAAnalyzer(cache: makeCache(root: root), budget: .balanced,
                                             profileStore: profileStore)
        let outcomes = await analyzer.run(items: [item])
        let outcome = try XCTUnwrap(outcomes.first)
        XCTAssertNil(outcome.errorMessage)
        XCTAssertEqual(outcome.profile, stored,
                       "the store's profile must be reused, not re-analysed")
        // The loudness scan still reads the file for gain and peak.
        XCTAssertNotNil(outcome.replayGainTrackDB)
        XCTAssertNotNil(outcome.peakLinear)
    }

    func testProfileStoreHashMismatchFallsBackToAnalysis() async throws {
        let root = try temporaryDirectory("storemismatch")
        defer { try? FileManager.default.removeItem(at: root) }
        let url = root.appendingPathComponent("track.wav")
        try writeWAV(to: url, frequency: 275)
        let item = try makeItem(url: url, title: "Track")
        let fingerprint = item.contentHash.contentHashLow

        let wrong = SonicDNA(hash: fingerprint &+ 1,
                             waveform: [UInt8](repeating: 7, count: 74),
                             bands: [UInt8](repeating: 42, count: 8),
                             energy: 100, dynamics: 100, bpm: 120, pulse: 100)
        let profileStore: BatchSonicDNAAnalyzer.ProfileStore = { _ in wrong }

        let analyzer = BatchSonicDNAAnalyzer(cache: makeCache(root: root), budget: .balanced,
                                             profileStore: profileStore)
        let outcomes = await analyzer.run(items: [item])
        let outcome = try XCTUnwrap(outcomes.first)
        XCTAssertNil(outcome.errorMessage)
        XCTAssertNotEqual(outcome.profile, wrong,
                          "a store entry for a different fingerprint must be ignored")
        XCTAssertEqual(outcome.profile?.hash, fingerprint)
    }

    // MARK: - progress handler callback

    func testProgressHandlerReceivesSnapshots() async throws {
        let root = try temporaryDirectory("handler")
        defer { try? FileManager.default.removeItem(at: root) }
        let box = ProgressBox()
        let probe = ConcurrencyProbe()
        let analyzer = BatchSonicDNAAnalyzer(cache: makeCache(root: root), budget: .fast,
                                             analyzer: await probe.makeClosure(milliseconds: 10))
        await analyzer.setProgressHandler({ progress in box.append(progress) })

        let items = makeSyntheticItems(count: 3, root: root)
        let outcomes = await analyzer.run(items: items)
        XCTAssertEqual(outcomes.count, items.count)

        let values = box.values
        XCTAssertFalse(values.isEmpty)
        XCTAssertEqual(values.last?.completed, items.count)
        XCTAssertEqual(values.last?.fractionCompleted, 1.0)
        XCTAssertFalse(try XCTUnwrap(values.last).isRunning)
    }
}
