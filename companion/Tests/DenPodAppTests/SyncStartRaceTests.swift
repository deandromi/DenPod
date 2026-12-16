// DenPod companion app tests — `startSync()` single-flight and device
// identity, deterministically.
//
// `isSyncing` is only set after the snapshot join and the stale-temporary
// sweep, so a second `startSync()` arriving during those awaits used to
// pass the guard and run a concurrent sync on the same volume. And with
// no device recheck after the sweep, a changed reported device identity
// at the reused mount path inherited the captured device's plan.
//
// Scope: "identity" here is the reported `ConnectedDevice.id` (BSD disk
// name, falling back to mount path — `DeviceMonitor.device(at:)`), and
// both values are reusable. These tests prove the changed-reported-
// identity case only; a same-ID replug is a remaining limitation, and
// full mount identity (volume UUID/serial) is a separate task.
//
// The tests park the first sync inside the sweep via the store's
// injectable `staleTemporarySweeper` seam: the sweep closure signals it
// was entered and then suspends on a latch the test releases. Steps are
// ordered by continuations and observable flags, not directory watching
// (the resume test's snapshot delay is only a window the claim must land
// inside), so the assertions cannot be raced by the scheduler.

import Foundation
import XCTest
@testable import DenPodApp
@testable import DenPodCompanion

/// A latch for the sweep seam: the first (and any later, until released)
/// call signals entry and suspends; `release()` resumes it. Thread-safe:
/// the seam runs off the test's actor.
private final class SweepGate: @unchecked Sendable {
    private let lock = NSLock()
    private var enteredWaiter: CheckedContinuation<Void, Never>?
    private var releaseWaiter: CheckedContinuation<Void, Never>?
    private var entered = false
    private var released = false

    func suspendUntilReleased() async {
        await withCheckedContinuation { (continuation: CheckedContinuation<Void, Never>) in
            var enteredWaiterToResume: CheckedContinuation<Void, Never>?
            lock.withLock {
                entered = true
                enteredWaiterToResume = enteredWaiter
                enteredWaiter = nil
                if released {
                    // Resumed below, outside the lock.
                } else {
                    releaseWaiter = continuation
                    return
                }
            }
            enteredWaiterToResume?.resume()
            if lock.withLock({ released }) {
                continuation.resume()
            }
        }
    }

    func waitUntilEntered() async {
        await withCheckedContinuation { (continuation: CheckedContinuation<Void, Never>) in
            var resumeNow = false
            lock.withLock {
                if entered {
                    resumeNow = true
                } else {
                    enteredWaiter = continuation
                }
            }
            if resumeNow { continuation.resume() }
        }
    }

    func release() {
        var waiterToResume: CheckedContinuation<Void, Never>?
        lock.withLock {
            released = true
            waiterToResume = releaseWaiter
            releaseWaiter = nil
        }
        waiterToResume?.resume()
    }
}

/// Records `diskutil` invocations instead of running them, so an eject
/// test can prove the tool was never reached (and, after the guard lifts,
/// that it is reached exactly once).
private final class FakeDiskUtilRunner: DiskUtilProcessRunning, @unchecked Sendable {
    private let lock = NSLock()
    private var recordedCalls: [String] = []

    var calls: [String] {
        lock.withLock { recordedCalls }
    }

    func run(executablePath: String,
             arguments: [String],
             timeoutSeconds: TimeInterval) async throws -> ProcessRunResult {
        lock.withLock {
            recordedCalls.append(arguments.joined(separator: " "))
        }
        return ProcessRunResult(exitCode: 0, stdout: "disk77 eject ok")
    }
}

@MainActor
final class SyncStartRaceTests: XCTestCase {

    // MARK: - helpers

    private func temporaryDirectory(_ label: String) throws -> URL {
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent(
                "DenPodSyncStart-\(label)-\(UUID().uuidString)",
                isDirectory: true)
        try FileManager.default.createDirectory(at: url,
                                                 withIntermediateDirectories: true)
        return url
    }

    private func connectedDevice(at mountURL: URL, id: String) -> ConnectedDevice {
        ConnectedDevice(
            id: id, name: "DenPod Classic", mountURL: mountURL,
            bsdDisk: "disk77", totalBytes: 100_000_000,
            freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 1, failureCode: nil)
    }

    /// A loaded store with one staged track, whose sweep parks on `gate`.
    private func makeStage(
        gate: SweepGate,
        ejectRunner: FakeDiskUtilRunner? = nil
    ) async throws -> (sandbox: URL, deviceURL: URL,
                       monitor: DeviceMonitor, store: CompanionStore,
                       stagedPath: String) {
        let sandbox = try temporaryDirectory("stage")
        let deviceURL = sandbox.appendingPathComponent("device",
                                                       isDirectory: true)
        let libraryURL = sandbox.appendingPathComponent("library",
                                                        isDirectory: true)
        try FileManager.default.createDirectory(at: deviceURL,
                                                withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: libraryURL,
                                                withIntermediateDirectories: true)
        let monitor = DeviceMonitor()
        let store = CompanionStore(
            monitor: monitor,
            secretStore: InMemorySecretStore(),
            firstInstallStore: InMemoryFirstInstallPreferenceStore(),
            deviceEjector: DeviceEjector(
                runner: ejectRunner ?? SystemDiskUtilProcessRunner()),
            staleTemporarySweeper: { _ in await gate.suspendUntilReleased() })
        store.updateFeedURL = ""
        monitor.setDevicesForTesting(
            connected: connectedDevice(at: deviceURL, id: "mock-A"),
            attached: nil)
        await store.refreshFromDevice()
        XCTAssertTrue(store.isSnapshotLoaded)

        let song = libraryURL.appendingPathComponent("Track0.flac")
        try Data(repeating: 0x5A, count: 64 * 1024).write(to: song)
        await store.addFiles(urls: [song], kind: .music)
        XCTAssertEqual(store.pendingCount, 1)
        let stagedPath = try XCTUnwrap(store.stagedTracks.first?.path)
        return (sandbox, deviceURL, monitor, store, stagedPath)
    }

    // MARK: - overlapping starts

    /// While the first sync is parked inside its sweep — before
    /// `isSyncing` is ever set — a second `startSync()` must return at
    /// the guard. It completes here without the gate being released,
    /// which is only possible if it never reached the sweep.
    func testSecondStartDuringFirstSweepReturnsAtGuard() async throws {
        let gate = SweepGate()
        let stage = try await makeStage(gate: gate)
        defer { try? FileManager.default.removeItem(at: stage.sandbox) }
        let store = stage.store

        let first = Task { @MainActor in await store.startSync() }
        await gate.waitUntilEntered()
        XCTAssertFalse(store.isSyncing,
                       "the first sync is inside setup, before isSyncing")
        XCTAssertTrue(store.isSyncStarting)
        let previous = store.stagedTracks
        store.removeFromLibrary(previous)
        XCTAssertEqual(store.stagedTracks, previous)
        XCTAssertNotNil(store.importPlaylistM3U(from: stage.sandbox))
        XCTAssertEqual(store.statusMessage, "Wait for the current sync to finish.")

        // The second start must come back with the gate still latched: a
        // start that passed the guard would park on the same latch. The
        // race only bounds that failure case (release and clean up before
        // failing); the passing path returns at the guard immediately and
        // never waits on the timer.
        let second = Task { @MainActor in await store.startSync() }
        let secondReturnedAtGuard: Bool = await withTaskGroup(
            of: Bool.self
        ) { group in
            group.addTask {
                await second.value
                return true
            }
            group.addTask {
                try? await Task.sleep(nanoseconds: 2_000_000_000)
                return false
            }
            let firstToFinish = await group.next() ?? false
            group.cancelAll()
            return firstToFinish
        }
        guard secondReturnedAtGuard else {
            gate.release()
            await second.value
            await first.value
            return XCTFail("the second start passed the guard and parked "
                + "in the sweep behind the first sync")
        }

        gate.release()
        await first.value

        let copied = stage.deviceURL.appendingPathComponent(stage.stagedPath)
        XCTAssertTrue(FileManager.default.fileExists(atPath: copied.path),
                      "the one real sync must still land its track")
        XCTAssertFalse(store.isSyncing)
        XCTAssertFalse(store.isSyncStarting)
        let status = try XCTUnwrap(store.statusMessage)
        XCTAssertTrue(status.contains("Sync complete"), status)
    }

    // MARK: - reported identity changed during the sweep

    /// A changed reported identity at the captured path while the sweep is
    /// parked must stop the sync when the sweep releases: the recheck runs
    /// before the plan is taken, so no track and no index are written
    /// under the new identity. (A same-ID replug cannot be detected by
    /// this check — see the scope note at the top of this file.)
    func testReportedIdentityChangeDuringSweepStopsSyncBeforeAnyWrite() async throws {
        let gate = SweepGate()
        let stage = try await makeStage(gate: gate)
        defer { try? FileManager.default.removeItem(at: stage.sandbox) }
        let store = stage.store

        let sync = Task { @MainActor in await store.startSync() }
        await gate.waitUntilEntered()
        XCTAssertFalse(store.isSyncing)

        // Same mount URL, different reported identity — the unplug/replug
        // shape where the BSD disk name changes at the reused path.
        stage.monitor.setDevicesForTesting(
            connected: connectedDevice(at: stage.deviceURL, id: "mock-B"),
            attached: nil)
        gate.release()
        await sync.value

        let copied = stage.deviceURL.appendingPathComponent(stage.stagedPath)
        XCTAssertFalse(FileManager.default.fileExists(atPath: copied.path),
                       "no track may be written after the device changed")
        let index = stage.deviceURL
            .appendingPathComponent(DenPodIndexWriter.fileName)
        XCTAssertFalse(FileManager.default.fileExists(atPath: index.path),
                       "no index may be written after the device changed")
        let status = try XCTUnwrap(store.statusMessage)
        XCTAssertTrue(status.contains("changed"), status)
        XCTAssertFalse(store.isSyncing)
        XCTAssertFalse(store.isSyncStarting)
    }

    // MARK: - eject during setup

    /// Eject uses the same single-flight guard: while a sync is parked in
    /// its sweep (before `isSyncing`, the window a settings-only sync
    /// spends its whole life in), eject must return the wait sentence
    /// without ever reaching diskutil. After the sync finishes, the same
    /// call goes through the fake exactly once — proving the guard, not
    /// a dead ejector, stopped it.
    func testEjectDuringSweepReturnsWaitWithoutRunningDiskutil() async throws {
        let gate = SweepGate()
        let runner = FakeDiskUtilRunner()
        let stage = try await makeStage(gate: gate, ejectRunner: runner)
        defer { try? FileManager.default.removeItem(at: stage.sandbox) }
        let store = stage.store

        let sync = Task { @MainActor in await store.startSync() }
        await gate.waitUntilEntered()
        XCTAssertFalse(store.isSyncing)
        XCTAssertTrue(store.isSyncStarting)

        let refused = await store.ejectConnectedDevice()
        XCTAssertTrue(refused.contains("Wait for the current sync"), refused)
        XCTAssertEqual(runner.calls, [],
                       "diskutil must not run while a sync is starting")

        gate.release()
        await sync.value

        let ejected = await store.ejectConnectedDevice()
        XCTAssertEqual(runner.calls, ["eject disk77"])
        XCTAssertTrue(ejected.contains("disk77 eject ok"), ejected)
    }

    // MARK: - resume while a sync is starting

    /// A resume parked in its refresh read must not write the index when
    /// the read lands with nothing pending if a `startSync()` claimed the
    /// gate meanwhile and is parked in its sweep: `resumeInterruptedSync()`
    /// used to take the ungated index-only branch and write under the
    /// parked sync. Ordering is by the sweep latch and the store's
    /// `isReloading` flag; the snapshot delay only has to outlast the few
    /// steps between them, and the passing path waits out what is left.
    func testResumeAfterRefreshDoesNotWriteIndexWhileSyncIsStarting() async throws {
        let gate = SweepGate()
        let stage = try await makeStage(gate: gate)
        defer { try? FileManager.default.removeItem(at: stage.sandbox) }
        let monitor = stage.monitor
        let store = stage.store
        defer {
            monitor.setSnapshotForTesting(nil)
            monitor.snapshotDelayForTesting = 0
        }
        let staged = try XCTUnwrap(store.stagedTracks.first)
        store.setInterruptedResumeAvailableForTesting(true)

        // The refresh reads a snapshot that already holds the staged track,
        // so when it lands `pendingCount` is 0 and only the index is owed.
        monitor.setSnapshotForTesting(DeviceSnapshot(
            entries: [DeviceEntry(sourceHash: staged.contentHash,
                                  path: staged.path,
                                  bytes: staged.bytes)],
            freeBytes: 50_000_000))
        monitor.snapshotDelayForTesting = 2
        let resume = Task { @MainActor in await store.resumeInterruptedSync() }
        var spins = 0
        while !store.isReloading, spins < 10_000 {
            await Task.yield()
            spins += 1
        }
        XCTAssertTrue(store.isReloading,
                      "the resume never entered its refresh read")
        let sync = Task { @MainActor in await store.startSync() }
        await gate.waitUntilEntered()
        XCTAssertTrue(store.isSyncStarting)

        await resume.value

        let index = stage.deviceURL
            .appendingPathComponent(DenPodIndexWriter.fileName)
        XCTAssertFalse(FileManager.default.fileExists(atPath: index.path),
                       "the resume must not write the index while a sync "
                           + "owns the volume")
        XCTAssertTrue(store.interruptedResumeAvailable,
                      "the parked sync, not this resume, owns the outcome")

        monitor.snapshotDelayForTesting = 0
        gate.release()
        await sync.value

        XCTAssertTrue(FileManager.default.fileExists(atPath: index.path),
                      "the sync that owned the gate writes the index itself")
        let copied = stage.deviceURL.appendingPathComponent(stage.stagedPath)
        XCTAssertFalse(FileManager.default.fileExists(atPath: copied.path),
                       "the track was already on the device; nothing transfers")
        XCTAssertFalse(store.isSyncing)
        XCTAssertFalse(store.isSyncStarting)
    }
}
