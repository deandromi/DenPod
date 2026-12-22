// DenPod companion tests — the automatic Journal Repair wizard.
//
// Every case drives recording doubles: the helper runner returns scripted
// outcomes per subcommand, the resolver names one fixed target, and Service
// Mode state is a lock-box the test flips. Completion is awaited through
// `awaitPipelineForTesting()`, so no case sleeps at a pipeline's length;
// the only polling waits for a *phase* (a gate held open by the test), never
// for a verdict.

import Foundation
import XCTest
@testable import DenPodApp
@testable import DenPodCompanion

/// Records helper calls and events in order, and answers from per-subcommand
/// outcome queues, then a fallback.
private final class HelperScript: @unchecked Sendable {
    private let lock = NSLock()
    private var queues: [String: [DenPodHelperRunner.Outcome]]
    private var recordedCalls: [[String]] = []
    private var recordedTimeouts: [TimeInterval?] = []
    private var recordedEvents: [String] = []
    private let fallback: DenPodHelperRunner.Outcome

    init(queues: [String: [DenPodHelperRunner.Outcome]],
         fallback: DenPodHelperRunner.Outcome =
            DenPodHelperRunner.Outcome(ok: true, stdout: "done", stderr: "", error: nil, exitCode: 0)) {
        self.queues = queues
        self.fallback = fallback
    }

    func next(_ args: [String], timeout: TimeInterval? = nil) -> DenPodHelperRunner.Outcome {
        lock.lock()
        defer { lock.unlock() }
        recordedCalls.append(args)
        recordedTimeouts.append(timeout)
        if let subcommand = args.first {
            recordedEvents.append(subcommand)
            if var queue = queues[subcommand], !queue.isEmpty {
                let outcome = queue.removeFirst()
                queues[subcommand] = queue
                return outcome
            }
        }
        return fallback
    }

    func note(_ event: String) {
        lock.lock()
        defer { lock.unlock() }
        recordedEvents.append(event)
    }

    var calls: [[String]] {
        lock.lock()
        defer { lock.unlock() }
        return recordedCalls
    }

    func timeout(forSubcommand subcommand: String) -> TimeInterval? {
        lock.lock()
        defer { lock.unlock() }
        for (call, timeout) in zip(recordedCalls, recordedTimeouts)
        where call.first == subcommand {
            return timeout
        }
        return nil
    }

    var subcommands: [String] {
        calls.compactMap { $0.first }
    }

    var events: [String] {
        lock.lock()
        defer { lock.unlock() }
        return recordedEvents
    }

    func count(_ subcommand: String) -> Int {
        subcommands.filter { $0 == subcommand }.count
    }
}

/// A one-way gate a scripted helper outcome can wait behind, so a test can
/// observe the wizard mid-pipeline (and its dismissability) deterministically.
private final class Gate: @unchecked Sendable {
    private let lock = NSLock()
    private var continuation: CheckedContinuation<Void, Never>?
    private var isOpen = false

    func wait() async {
        await withCheckedContinuation { (cont: CheckedContinuation<Void, Never>) in
            lock.lock()
            if isOpen {
                lock.unlock()
                cont.resume()
            } else {
                continuation = cont
                lock.unlock()
            }
        }
    }

    func open() {
        lock.lock()
        isOpen = true
        let pending = continuation
        continuation = nil
        lock.unlock()
        pending?.resume()
    }
}

/// Lock-boxed Service Mode state the provider reads and unlocks mutate.
private final class ServiceStateBox: @unchecked Sendable {
    private let lock = NSLock()
    private var serviceMode: Bool
    private var readOnly: Bool

    init(serviceMode: Bool, readOnly: Bool) {
        self.serviceMode = serviceMode
        self.readOnly = readOnly
    }

    func snapshot() -> (isServiceMode: Bool, isReadOnly: Bool) {
        lock.lock()
        defer { lock.unlock() }
        return (isServiceMode: serviceMode, isReadOnly: readOnly)
    }

    func setReadOnly(_ value: Bool) {
        lock.lock()
        defer { lock.unlock() }
        readOnly = value
    }
}

/// Scripted unlock outcomes, counted.
private final class UnlockScript: @unchecked Sendable {
    private let lock = NSLock()
    private var outcomes: [ServiceUnlockOutcome]
    private var attemptCount = 0

    init(outcomes: [ServiceUnlockOutcome]) {
        self.outcomes = outcomes
    }

    func next() -> ServiceUnlockOutcome {
        lock.lock()
        defer { lock.unlock() }
        attemptCount += 1
        if outcomes.isEmpty { return .awaitingHardwareConfirm }
        return outcomes.removeFirst()
    }

    var attempts: Int {
        lock.lock()
        defer { lock.unlock() }
        return attemptCount
    }
}

@MainActor
final class RepairWizardTests: XCTestCase {

    private let diskBytes: UInt64 = 1_000_000
    private let sha = String(repeating: "a", count: 64)

    // MARK: - fixtures

    private func resolvedTarget() -> ResolvedRepairTarget {
        ResolvedRepairTarget(id: "disk4", name: "DenPod Classic", bsdDisk: "disk4",
                             bsdSlice: "disk4s2", isMounted: false,
                             failureCode: "E-08", usbSerial: "SERIAL1")
    }

    private func ok(_ text: String = "done") -> DenPodHelperRunner.Outcome {
        DenPodHelperRunner.Outcome(ok: true, stdout: text, stderr: "", error: nil, exitCode: 0)
    }

    private func fail(_ text: String, exitCode: Int32 = 1) -> DenPodHelperRunner.Outcome {
        DenPodHelperRunner.Outcome(ok: false, stdout: "", stderr: text, error: nil, exitCode: exitCode)
    }

    private func dirtyJournal() -> DenPodHelperRunner.Outcome {
        fail("journal is dirty and needs replay")
    }

    private func makeController(
        script: HelperScript,
        diskBytes: UInt64? = nil,
        freeBytes: UInt64 = 10_000_000,
        serviceState: ServiceStateBox? = nil,
        unlockOutcomes: [ServiceUnlockOutcome] = [],
        unlockScript: UnlockScript? = nil,
        maxUnlockAttempts: Int = 6,
        unlockConfirmationWindowNanoseconds: UInt64 = 10_000_000_000,
        onRelock: (@Sendable () -> Void)? = nil
    ) -> RepairWizardController {
        let targetBytes = diskBytes ?? self.diskBytes
        let unlockScript = unlockScript ?? UnlockScript(outcomes: unlockOutcomes)
        let state = serviceState ?? ServiceStateBox(serviceMode: false, readOnly: false)
        return RepairWizardController(
            targetResolver: { [target = resolvedTarget()] in target },
            helperRunner: { args, timeout in script.next(args, timeout: timeout) },
            diskSizeProvider: { _ in targetBytes },
            freeSpaceProvider: { _ in freeBytes },
            fileSizeProvider: { _ in 0 },
            serviceModeStateProvider: { state.snapshot() },
            unlockRequester: {
                let outcome = unlockScript.next()
                if outcome == .unlocked {
                    state.setReadOnly(false)
                }
                return outcome
            },
            relockRequester: {
                state.setReadOnly(true)
                onRelock?()
            },
            unlockRetryDelayNanoseconds: 1_000_000,
            maxUnlockAttempts: maxUnlockAttempts,
            unlockConfirmationWindowNanoseconds: unlockConfirmationWindowNanoseconds,
            backupPollIntervalNanoseconds: 5_000_000
        )
    }

    private func successValue(_ controller: RepairWizardController) -> RepairWizardSuccess? {
        guard case let .succeeded(success) = controller.phase else { return nil }
        return success
    }

    private func failureValue(_ controller: RepairWizardController) -> RepairWizardFailure? {
        guard case let .failed(failure) = controller.phase else { return nil }
        return failure
    }

    private func backupDestination() -> URL {
        FileManager.default.temporaryDirectory
            .appendingPathComponent("RepairWizardTests-\(UUID().uuidString)", isDirectory: true)
            .appendingPathComponent("raw-backup.img")
    }

    private func waitUntil(timeout: TimeInterval = 5,
                           condition: @MainActor () -> Bool) async -> Bool {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if condition() { return true }
            try? await Task.sleep(nanoseconds: 5_000_000)
        }
        return condition()
    }

    // MARK: - the pipeline without a backup

    func testFileReportOnlyDeclaresMissingFilesAfterACleanScan() {
        let a = ContentHash.of(data: Data([1]))
        let b = ContentHash.of(data: Data([2]))
        let prior = ["same": a, "changed": b, "missing": b]
        let entries = ["same", "changed"].map { DeviceEntry(sourceHash: a, path: $0, bytes: 1) }
        for clean in [true, false] {
            let scan = DeviceSnapshot(entries: entries, freeBytes: 0, readWasClean: clean)
            let report = RepairFileReport(before: prior, after: scan)
            XCTAssertEqual(report.unchanged, 1)
            XCTAssertEqual(report.changed, ["changed"])
            XCTAssertEqual(report.missing, clean ? ["missing"] : [])
            XCTAssertNil(RepairFileReport(before: nil, after: scan).unchanged)
        }
    }

    func testManualRepairRequiresTheSameHFSSliceBeforeWriting() async {
        let script = HelperScript(queues: ["journal-check": [dirtyJournal()]])
        let controller = RepairWizardController(
            helperRunner: { args, timeout in script.next(args, timeout: timeout) },
            diskSizeProvider: { _ in 1_000_000 },
            manualSlice: { disk in
                guard disk == "disk4" else { return nil }
                return script.calls.isEmpty ? "disk4s2" : "disk4s3"
            })
        await controller.selectManualDisk("disk5")
        XCTAssertFalse(controller.canStart)
        await controller.selectManualDisk("disk4")
        XCTAssertEqual(controller.target?.bsdSlice, "disk4s2")
        controller.startRepair(forceRepair: true)
        await controller.awaitPipelineForTesting()
        XCTAssertNotNil(failureValue(controller))
        XCTAssertEqual(script.count("unmount"), 1)
        XCTAssertEqual(script.count("repair"), 0)
    }

    func testAutomaticRepairSkipBackupDirtyJournalRunsClaimProbeRepairAndEject() async {
        let script = HelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk4")],
            "journal-check": [dirtyJournal()],
            "repair": [ok("replayed journal\nlost+found (005) adopted")],
            "eject": [ok("ejected")],
        ])
        let controller = makeController(script: script)
        await controller.refreshTarget()
        XCTAssertTrue(controller.canStart)

        controller.startRepair()
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(script.subcommands, ["unmount", "journal-check", "repair", "eject"])
        let success = successValue(controller)
        XCTAssertNotNil(success)
        XCTAssertEqual(success?.targetName, "DenPod Classic")
        XCTAssertEqual(success?.bsdDisk, "disk4")
        XCTAssertEqual(success?.bsdSlice, "disk4s2")
        XCTAssertEqual(success?.journalWasClean, false)
        XCTAssertEqual(success?.ranRepair, true)
        XCTAssertNil(success?.backup)
        XCTAssertEqual(success?.lostAndFound, ["lost+found (005) adopted"])
        XCTAssertEqual(success?.relockedServiceMode, false)
        XCTAssertEqual(success?.ejected, true)
    }

    func testBlockedRawCheckRequiresSuccessfulVerificationBeforeEject() async {
        let script = HelperScript(queues: [
            "unmount": [ok("claimed"), ok("unmounted")],
            "journal-check": [dirtyJournal()],
            "repair": [ok("Step C: direct raw-device check skipped")],
            "verify": [fail("Volume could not be verified")]])
        let controller = makeController(script: script)
        await controller.refreshTarget()
        controller.startRepair()
        controller.startRepair()
        await controller.awaitPipelineForTesting()
        XCTAssertEqual(script.subcommands, ["unmount", "journal-check", "repair", "verify", "unmount"])
        guard case .failed = controller.phase else { return XCTFail("Unverified repair") }
    }

    func testAutomaticRepairCleanJournalSkipsRepairAndEjectsCleanly() async {
        let script = HelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk4")],
            "journal-check": [ok("journal is clean")],
            "repair": [ok("must not run")],
            "eject": [ok("ejected")],
        ])
        let controller = makeController(script: script)
        await controller.refreshTarget()

        controller.startRepair()
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(script.subcommands, ["unmount", "journal-check", "eject"])
        XCTAssertEqual(script.count("repair"), 0)
        let success = successValue(controller)
        XCTAssertNotNil(success)
        XCTAssertEqual(success?.journalWasClean, true)
        XCTAssertEqual(success?.ranRepair, false)
        XCTAssertEqual(success?.lostAndFound, [])
        XCTAssertEqual(success?.ejected, true)
    }

    func testRunFullRepairAnywayRepairsEvenWhenJournalCheckReportsClean() async {
        let script = HelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk4")],
            "journal-check": [ok("journal is clean")],
            "repair": [ok("replayed journal anyway")],
            "eject": [ok("ejected")],
        ])
        let controller = makeController(script: script)
        await controller.refreshTarget()

        controller.runFullRepairAnyway()
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(script.subcommands, ["unmount", "journal-check", "repair", "eject"])
        let success = successValue(controller)
        XCTAssertNotNil(success)
        XCTAssertEqual(success?.journalWasClean, false)
        XCTAssertEqual(success?.ranRepair, true)
    }

    // MARK: - the verified backup

    func testAutomaticRepairWithBackupChoiceRunsBackupVerifiesAndRepairs() async {
        let destination = backupDestination()
        let backupBytes: UInt64 = 123_456
        let script = HelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk4")],
            "journal-check": [dirtyJournal()],
            "raw-image": [ok("writing raw image\nbytes=\(backupBytes) sha256=\(sha)")],
            "repair": [ok("replayed journal")],
            "eject": [ok("ejected")],
        ])
        let controller = makeController(script: script, diskBytes: backupBytes)
        await controller.refreshTarget()
        controller.selectBackupDestination(destination)
        XCTAssertEqual(controller.backupChoice, .create)
        XCTAssertTrue(controller.canStart)

        controller.startRepair()
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(script.subcommands,
                       ["unmount", "journal-check", "raw-image", "repair", "eject"])
        XCTAssertEqual(script.calls.first { $0.first == "raw-image" },
                       ["raw-image", "disk4", destination.path])
        let expected = RepairVerifiedBackup(path: destination.path, sha256: sha,
                                            bytes: backupBytes, verifiedAt: controller.verifiedBackup?.verifiedAt ?? Date())
        XCTAssertEqual(controller.verifiedBackup?.path, expected.path)
        XCTAssertEqual(controller.verifiedBackup?.sha256, expected.sha256)
        XCTAssertEqual(controller.verifiedBackup?.bytes, expected.bytes)
        let success = successValue(controller)
        XCTAssertNotNil(success)
        XCTAssertEqual(success?.backup, controller.verifiedBackup)
        XCTAssertEqual(success?.ranRepair, true)
    }

    func testInsufficientDestinationFreeSpaceDisablesStartWhenBackupSelected() async {
        let script = HelperScript(queues: [:])
        let controller = makeController(script: script, diskBytes: 10_000, freeBytes: 5_000)
        await controller.refreshTarget()
        controller.selectBackupDestination(backupDestination())

        XCTAssertEqual(controller.destinationFreeBytes, 5_000)
        XCTAssertTrue(controller.insufficientFreeSpace)
        XCTAssertFalse(controller.canStart)
        XCTAssertEqual(controller.startBlockedReason,
                       "Not enough free space at the backup destination (needs 10 KB, 5 KB free).")

        controller.startRepair()
        await controller.awaitPipelineForTesting()
        XCTAssertEqual(script.calls.count, 0)
        if case .preStart = controller.phase {} else {
            XCTFail("a blocked start must leave the wizard in preStart, got \(controller.phase)")
        }
    }

    // MARK: - Service Mode unlock

    func testServiceModeUnlockPausesForCentreThenContinuesAndRelocksBeforeEject() async {
        let state = ServiceStateBox(serviceMode: true, readOnly: true)
        let script = HelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk4")],
            "journal-check": [dirtyJournal()],
            "repair": [ok("replayed journal")],
            "eject": [ok("ejected")],
        ])
        let controller = makeController(
            script: script, serviceState: state,
            unlockOutcomes: [.awaitingHardwareConfirm, .awaitingHardwareConfirm, .unlocked],
            onRelock: { script.note("relock") })
        await controller.refreshTarget()

        controller.startRepair()
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(script.subcommands, ["unmount", "journal-check", "repair", "eject"])
        let events = script.events
        guard let relockIndex = events.firstIndex(of: "relock"),
              let ejectIndex = events.firstIndex(of: "eject") else {
            XCTFail("expected a relock before eject, events were \(events)")
            return
        }
        XCTAssertLessThan(relockIndex, ejectIndex)
        XCTAssertTrue(controller.transcriptLines.contains(
            "Waiting for Centre hold on DenPod (attempt 1/6)…"))
        XCTAssertTrue(controller.transcriptLines.contains(
            "Service Mode unlocked on attempt 3."))
        let success = successValue(controller)
        XCTAssertNotNil(success)
        XCTAssertEqual(success?.relockedServiceMode, true)
        XCTAssertEqual(success?.ranRepair, true)
        XCTAssertTrue(state.snapshot().isReadOnly)
    }

    func testServiceModeUnlockTimeoutFailsWithoutRunningRepairAndPreservesBackup() async {
        let destination = backupDestination()
        let state = ServiceStateBox(serviceMode: true, readOnly: true)
        let script = HelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk4")],
            "journal-check": [dirtyJournal()],
            "raw-image": [ok("bytes=\(diskBytes) sha256=\(sha)")],
            "repair": [ok("must not run")],
            "eject": [ok("must not run")],
        ])
        let controller = makeController(
            script: script, serviceState: state,
            unlockOutcomes: [], maxUnlockAttempts: 3)
        await controller.refreshTarget()
        controller.selectBackupDestination(destination)

        controller.startRepair()
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(script.subcommands, ["unmount", "journal-check", "raw-image"])
        XCTAssertEqual(script.count("repair"), 0)
        XCTAssertEqual(script.count("eject"), 0)
        let failure = failureValue(controller)
        XCTAssertNotNil(failure)
        XCTAssertEqual(failure?.stage, "Service Mode Unlock")
        XCTAssertTrue(failure?.message.contains("Centre") ?? false)
        XCTAssertNotNil(controller.verifiedBackup)
        XCTAssertEqual(failure?.backup, controller.verifiedBackup)
    }

    /// The nonblocking confirm refuses immediately, so the retry loop must
    /// spend the existing 10-second confirmation window and then stop — a
    /// zero window still asks exactly once and never retries forever.
    func testServiceModeUnlockRefusalStopsAtTheConfirmationWindow() async {
        let state = ServiceStateBox(serviceMode: true, readOnly: true)
        let script = HelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk4")],
            "journal-check": [dirtyJournal()],
            "repair": [ok("must not run")],
            "eject": [ok("must not run")],
        ])
        let unlocks = UnlockScript(outcomes: []) // always refuses
        let controller = makeController(
            script: script, serviceState: state,
            unlockScript: unlocks,
            maxUnlockAttempts: 100,
            unlockConfirmationWindowNanoseconds: 0)
        await controller.refreshTarget()

        controller.startRepair()
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(unlocks.attempts, 1,
                       "a spent confirmation window must stop the retry loop")
        XCTAssertEqual(script.count("repair"), 0)
        XCTAssertEqual(script.count("eject"), 0)
        XCTAssertEqual(failureValue(controller)?.stage, "Service Mode Unlock")
    }

    /// An ambiguous transport failure is not a plain refusal: it fails the
    /// pipeline on the first attempt instead of being retried, because the
    /// command may have reached the device and the helper has already run
    /// its relock cleanup.
    func testServiceModeUnlockAmbiguousFailureIsNotRetriedAsAPlainRefusal() async {
        let state = ServiceStateBox(serviceMode: true, readOnly: true)
        let script = HelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk4")],
            "journal-check": [dirtyJournal()],
            "repair": [ok("must not run")],
            "eject": [ok("must not run")],
        ])
        let unlocks = UnlockScript(outcomes: [.failed("transport lost")])
        let controller = makeController(
            script: script, serviceState: state,
            unlockScript: unlocks,
            maxUnlockAttempts: 40)
        await controller.refreshTarget()

        controller.startRepair()
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(unlocks.attempts, 1,
                       "an ambiguous failure must not be retried as a refusal")
        XCTAssertEqual(script.count("repair"), 0)
        XCTAssertEqual(script.count("eject"), 0)
        XCTAssertEqual(failureValue(controller)?.stage, "Service Mode Unlock")
    }

    /// "Then verifies status": an unlock claim the device still answers
    /// read-only is not an unlock, and no repair may run against it. The
    /// claimed unlock is cleaned up with a relock.
    func testServiceModeUnlockClaimThatStillReadsReadOnlyFailsBeforeRepair() async {
        let state = ServiceStateBox(serviceMode: true, readOnly: true)
        let script = HelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk4")],
            "journal-check": [dirtyJournal()],
            "repair": [ok("must not run")],
            "eject": [ok("must not run")],
        ])
        let diskBytes = self.diskBytes
        let controller = RepairWizardController(
            targetResolver: { [target = resolvedTarget()] in target },
            helperRunner: { args, timeout in script.next(args, timeout: timeout) },
            diskSizeProvider: { _ in diskBytes },
            freeSpaceProvider: { _ in 10_000_000 },
            fileSizeProvider: { _ in 0 },
            serviceModeStateProvider: { state.snapshot() },
            // Claims success but never flips the reported state: the
            // post-unlock status verification must catch the lie.
            unlockRequester: { .unlocked },
            relockRequester: { script.note("relock") },
            unlockRetryDelayNanoseconds: 1_000_000,
            maxUnlockAttempts: 3)
        await controller.refreshTarget()

        controller.startRepair()
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(script.count("repair"), 0)
        XCTAssertEqual(script.count("eject"), 0)
        XCTAssertEqual(failureValue(controller)?.stage, "Service Mode Unlock")
        XCTAssertEqual(script.events.filter { $0 == "relock" }.count, 1,
                       "the claimed unlock is cleaned up with a relock")
    }

    // MARK: - helper-level refusals and dismissal

    func testCancelledAuthorizationOnJournalCheckFailsInsteadOfTreatingAsDirty() async {
        let script = HelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk4")],
            "journal-check": [DenPodHelperRunner.Outcome(
                ok: false, stdout: "", stderr: "",
                error: "Authorization was cancelled by the user.", exitCode: 1)],
            "repair": [ok("must not run")],
            "eject": [ok("must not run")],
        ])
        let controller = makeController(script: script)
        await controller.refreshTarget()

        controller.startRepair()
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(script.subcommands, ["unmount", "journal-check"])
        let failure = failureValue(controller)
        XCTAssertNotNil(failure)
        XCTAssertEqual(failure?.stage, "Journal Check")
        XCTAssertEqual(failure?.message, "Authorization was cancelled by the user.")
        XCTAssertNil(failure?.backup)
    }

    func testCanDismissIsFalseDuringActiveBackupOrRepair() async {
        let destination = backupDestination()
        let backupGate = Gate()
        let repairGate = Gate()
        let script = HelperScript(queues: [:])
        let parsedOut = "bytes=\(diskBytes) sha256=\(sha)"
        let targetBytes = diskBytes
        let controller = RepairWizardController(
            targetResolver: { [target = resolvedTarget()] in target },
            helperRunner: { args, _ in
                _ = script.next(args)
                switch args.first {
                case "journal-check":
                    return DenPodHelperRunner.Outcome(ok: false, stdout: "",
                                                      stderr: "journal is dirty",
                                                      error: nil, exitCode: 1)
                case "raw-image":
                    await backupGate.wait()
                    return DenPodHelperRunner.Outcome(ok: true, stdout: parsedOut,
                                                      stderr: "", error: nil, exitCode: 0)
                case "repair":
                    await repairGate.wait()
                    return DenPodHelperRunner.Outcome(ok: true, stdout: "replayed journal",
                                                      stderr: "", error: nil, exitCode: 0)
                default:
                    return DenPodHelperRunner.Outcome(ok: true, stdout: "done",
                                                      stderr: "", error: nil, exitCode: 0)
                }
            },
            diskSizeProvider: { _ in targetBytes },
            freeSpaceProvider: { _ in 10_000_000 },
            fileSizeProvider: { _ in 0 },
            serviceModeStateProvider: { (isServiceMode: false, isReadOnly: false) },
            unlockRequester: { .failed("not needed") },
            relockRequester: {},
            unlockRetryDelayNanoseconds: 1_000_000,
            backupPollIntervalNanoseconds: 5_000_000
        )
        await controller.refreshTarget()
        controller.selectBackupDestination(destination)
        XCTAssertTrue(controller.canDismiss)

        controller.startRepair()
        let reachedBackup = await waitUntil {
            if case .backingUp = controller.phase { return true }
            return false
        }
        XCTAssertTrue(reachedBackup)
        XCTAssertTrue(controller.isActivePipeline)
        XCTAssertFalse(controller.canDismiss)

        backupGate.open()
        let reachedRepair = await waitUntil {
            if case .repairing = controller.phase { return true }
            return false
        }
        XCTAssertTrue(reachedRepair)
        XCTAssertFalse(controller.canDismiss)

        repairGate.open()
        await controller.awaitPipelineForTesting()
        XCTAssertNotNil(successValue(controller))
        XCTAssertTrue(controller.canDismiss)
    }

    // MARK: - retry

    func testRetryAfterFailureReusesVerifiedBackupForSameTarget() async {
        let destination = backupDestination()
        let script = HelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk4"), ok("unmounted /dev/disk4")],
            "journal-check": [dirtyJournal(), dirtyJournal()],
            "raw-image": [ok("bytes=\(diskBytes) sha256=\(sha)")],
            "repair": [fail("repair refused the slice"), ok("replayed journal")],
            "eject": [ok("ejected")],
        ])
        let controller = makeController(script: script)
        await controller.refreshTarget()
        controller.selectBackupDestination(destination)

        controller.startRepair()
        await controller.awaitPipelineForTesting()

        let firstFailure = failureValue(controller)
        XCTAssertNotNil(firstFailure)
        XCTAssertEqual(firstFailure?.stage, "Journal Repair")
        XCTAssertNotNil(controller.verifiedBackup)
        XCTAssertEqual(firstFailure?.backup, controller.verifiedBackup)
        XCTAssertEqual(script.count("raw-image"), 1)

        controller.retry()
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(script.count("raw-image"), 1)
        XCTAssertEqual(script.count("repair"), 2)
        let success = successValue(controller)
        XCTAssertNotNil(success)
        XCTAssertEqual(success?.backup, controller.verifiedBackup)
        XCTAssertEqual(success?.ranRepair, true)
    }

    func testTCCBlockedJournalCheckProceedsToRepairWithExtendedTimeout() async {
        let script = HelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk4")],
            "journal-check": [DenPodHelperRunner.Outcome(
                ok: false, stdout: "",
                stderr: "Can't open /dev/rdisk4: Operation not permitted\n",
                error: "command exited with status 8", exitCode: 8)],
            "repair": [ok("replayed journal")],
            "eject": [ok("ejected")],
        ])
        let controller = makeController(script: script)
        await controller.refreshTarget()

        controller.startRepair()
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(script.subcommands, ["unmount", "journal-check", "repair", "eject"])
        let repairTimeout = script.timeout(forSubcommand: "repair")
        XCTAssertNotNil(repairTimeout)
        XCTAssertGreaterThanOrEqual(repairTimeout ?? 0, 1200)
        let success = successValue(controller)
        XCTAssertNotNil(success)
        XCTAssertEqual(success?.ranRepair, true)
        XCTAssertTrue(success?.transcript.contains(
            "Quick raw-device journal check unavailable under macOS TCC without Full Disk Access; continuing directly to macOS Disk Utility repair.") ?? false)
    }
}
