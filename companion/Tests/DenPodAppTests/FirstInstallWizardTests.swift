// DenPod companion tests — the animated First Install splash, optional backup,
// safe eject (with no slow journal check), and DFU bootloader wizard.

import CryptoKit
import Darwin
import Foundation
import XCTest
@testable import DenPodApp
@testable import DenPodCompanion
@testable import DenPodHelper

/// Recording `AppleDeviceManagerProcessControlling` double for First Install DFU tests.
private final class MockFirstInstallProcessController: AppleDeviceManagerProcessControlling, @unchecked Sendable {
    private let lock = NSLock()
    private var pidsByName: [String: [pid_t]]
    private var stoppedPIDs: Set<pid_t>
    private var recordedSignals: [(signal: Int32, pid: pid_t)] = []

    init(pidsByName: [String: [pid_t]] = [:], stoppedPIDs: Set<pid_t> = []) {
        self.pidsByName = pidsByName
        self.stoppedPIDs = stoppedPIDs
    }

    func lookupUserPIDs(named processName: String) -> [pid_t] {
        lock.lock()
        defer { lock.unlock() }
        return pidsByName[processName] ?? []
    }

    func isStopped(pid: pid_t) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        return stoppedPIDs.contains(pid)
    }

    func sendSignal(_ signal: Int32, to pid: pid_t) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        recordedSignals.append((signal: signal, pid: pid))
        if signal == SIGSTOP {
            stoppedPIDs.insert(pid)
        } else if signal == SIGCONT {
            stoppedPIDs.remove(pid)
        }
        return true
    }

    func signalCount(_ signal: Int32, to pid: pid_t) -> Int {
        lock.lock()
        defer { lock.unlock() }
        return recordedSignals.filter { $0.signal == signal && $0.pid == pid }.count
    }
}

/// Scripted First Install helper call recorder.
private final class FirstInstallHelperScript: @unchecked Sendable {
    private let lock = NSLock()
    private var queues: [String: [DenPodHelperRunner.Outcome]]
    private var recordedCalls: [(args: [String], elevate: Bool, timeout: TimeInterval?)] = []
    private var recordedEvents: [String] = []
    private let fallback: DenPodHelperRunner.Outcome

    init(queues: [String: [DenPodHelperRunner.Outcome]],
         fallback: DenPodHelperRunner.Outcome =
            DenPodHelperRunner.Outcome(ok: true, stdout: "done", stderr: "", error: nil, exitCode: 0)) {
        self.queues = queues
        self.fallback = fallback
    }

    func next(_ args: [String], elevate: Bool, timeout: TimeInterval?) -> DenPodHelperRunner.Outcome {
        lock.lock()
        defer { lock.unlock() }
        recordedCalls.append((args: args, elevate: elevate, timeout: timeout))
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
        return recordedCalls.map(\.args)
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

/// One-way async gate for pinning controller states deterministically.
private final class FirstInstallGate: @unchecked Sendable {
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

private final class FirstInstallBox<Value: Sendable>: @unchecked Sendable {
    private let lock = NSLock()
    private var value: Value

    init(_ value: Value) {
        self.value = value
    }

    func get() -> Value {
        lock.lock()
        defer { lock.unlock() }
        return value
    }

    func set(_ newValue: Value) {
        lock.lock()
        defer { lock.unlock() }
        value = newValue
    }
}

@MainActor
final class FirstInstallWizardTests: XCTestCase {

    nonisolated(unsafe) private var temporaryDirectories: [URL] = []

    override func tearDownWithError() throws {
        for directory in temporaryDirectories {
            try? FileManager.default.removeItem(at: directory)
        }
        temporaryDirectories.removeAll()
        try super.tearDownWithError()
    }

    // MARK: - fixtures

    private func makeArtifactFixture() throws -> (artifacts: BundledReleaseArtifacts, manifest: UpdateManifest, partURL: URL, bootloaderURL: URL) {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("FirstInstallArtifacts-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        temporaryDirectories.append(dir)

        let partData = Data("denpod-firmware-part-fixture".utf8)
        let partURL = dir.appendingPathComponent(BundledReleaseArtifacts.partFileName)
        try partData.write(to: partURL)

        let bootloaderData = Data("denpod-bootloader-fixture".utf8)
        let bootloaderURL = dir.appendingPathComponent(BundledReleaseArtifacts.bootloaderFileName)
        try bootloaderData.write(to: bootloaderURL)

        let bootDigest = SHA256.hash(data: bootloaderData).map { String(format: "%02x", $0) }.joined()
        let zeroHash = try XCTUnwrap(ContentHash(String(repeating: "0", count: 64)))
        let bootHash = try XCTUnwrap(ContentHash(bootDigest))
        let signature = try XCTUnwrap(Ed25519Signature([UInt8](repeating: 1, count: 64)))
        let version = DenPodVersion(major: 0, minor: 9, patch: 0)

        let manifest = UpdateManifest(
            boardID: 0x6,
            bootloader: UpdateManifest.BootloaderRelease(
                version: version,
                imageLength: UInt32(bootloaderData.count),
                appleChecksum: 0,
                imageSHA256: bootHash),
            firmware: UpdateManifest.FirmwareRelease(
                version: version,
                slot: .zero,
                loadAddress: 0x0800_0000,
                imageLength: UInt32(partData.count),
                keyID: 0,
                imageSHA256: zeroHash,
                signature: signature))

        let artifacts = BundledReleaseArtifacts.scan(directory: dir)
        return (artifacts, manifest, partURL, bootloaderURL)
    }

    private func makeBackupURL() throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("FirstInstallBackup-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        temporaryDirectories.append(dir)
        return dir.appendingPathComponent("ipod-raw-backup.img")
    }

    private func stockAppleTarget(bsdDisk: String = "disk7",
                                  wholeDiskLayoutKnown: Bool = true,
                                  totalBytes: UInt64 = 120_000_000_000) -> FirstInstallTarget {
        FirstInstallTarget(
            bsdDisk: bsdDisk,
            deviceName: "iPod",
            totalBytes: totalBytes,
            usbVendorID: 0x05AC,
            usbProductID: 0x1261,
            usbProductName: "iPod",
            usbSerial: "STOCKSERIAL1",
            isServiceMode: false,
            isDFU: false,
            isShroudedSyncLUN: false,
            wholeDiskLayoutKnown: wholeDiskLayoutKnown,
            isManualSelection: false)
    }

    private func serviceTarget(bsdDisk: String = "disk8") -> FirstInstallTarget {
        FirstInstallTarget(
            bsdDisk: bsdDisk,
            deviceName: "DenPod Service",
            totalBytes: 80_000_000_000,
            usbVendorID: 0x1209,
            usbProductID: 0x0001,
            usbProductName: "DenPod Service",
            usbSerial: "SVCSERIAL1",
            isServiceMode: true,
            isDFU: false,
            isShroudedSyncLUN: false,
            wholeDiskLayoutKnown: true,
            isManualSelection: false)
    }

    private func detectedDFUDevice() -> DFUDetectedDevice {
        DFUDetectedDevice(
            vendorID: 0x05AC,
            productID: 0x1223,
            modelName: "iPod Classic",
            mode: "DFU",
            dfuState: 2,
            rawOutput: "[INFO] IOKit: found [05AC:1223]")
    }

    private func ok(_ text: String = "done") -> DenPodHelperRunner.Outcome {
        DenPodHelperRunner.Outcome(ok: true, stdout: text, stderr: "", error: nil, exitCode: 0)
    }

    private func fail(_ text: String, exitCode: Int32 = 1) -> DenPodHelperRunner.Outcome {
        DenPodHelperRunner.Outcome(ok: false, stdout: "", stderr: text, error: nil, exitCode: exitCode)
    }

    private func makeController(
        target: FirstInstallTarget?,
        artifacts: BundledReleaseArtifacts,
        script: FirstInstallHelperScript,
        processController: MockFirstInstallProcessController = MockFirstInstallProcessController(pidsByName: ["AMPDevicesAgent": [501]]),
        freeBytes: UInt64 = 250_000_000_000,
        fileBytes: UInt64 = 120_000_000_000,
        serviceState: FirstInstallBox<(isServiceMode: Bool, isReadOnly: Bool)> = FirstInstallBox((false, false)),
        unlockOutcomes: [ServiceUnlockOutcome] = [],
        alwaysAwaitingHardwareConfirm: Bool = false,
        unlockAttemptCounter: FirstInstallBox<Int>? = nil,
        unlockConfirmationWindowNanoseconds: UInt64 = 10_000_000_000,
        onRelock: (@Sendable () -> Void)? = nil,
        dfuScanResult: DFUScanProbeResult? = nil,
        dfuFlashRunner: DFUUpdateWizardController.FlashRunner? = nil,
        bootstrapResult: Result<Void, Error> = .success(()),
        firmwareVerificationRefusal: String? = nil,
        fallbackEjects: Bool = true,
        defaults: UserDefaults? = nil,
        volumeMatches: Bool = true,
        resolver: FirstInstallWizardController.TargetResolver? = nil,
        recordedBootstrapVolumes: FirstInstallBox<[String]> = FirstInstallBox([]),
        recordedVerifiedParts: FirstInstallBox<[URL]> = FirstInstallBox([])
    ) -> (controller: FirstInstallWizardController, appleGuard: AppleDeviceManagerGuard) {
        let appleGuard = AppleDeviceManagerGuard(
            controller: processController,
            registerLifecycleHooks: false)
        let dfuScan = dfuScanResult ?? .detected(detectedDFUDevice())
        let dfuController = DFUUpdateWizardController(
            appleGuard: appleGuard,
            scanIntervalNanoseconds: 5_000_000,
            detectedHoldNanoseconds: 5_000_000,
            scanProbe: { _, _ in dfuScan },
            flashRunner: dfuFlashRunner ?? { url, _ in
                script.note("dfu-flash:\(url.lastPathComponent)")
                return DenPodHelperRunner.Outcome(
                    ok: true, stdout: "Bootloader flashed cleanly",
                    stderr: "", error: nil, exitCode: 0)
            },
            monitorScanner: { nil })

        let unlockQueue = FirstInstallBox(unlockOutcomes)
        let controller = FirstInstallWizardController(
            recoveryDefaults: defaults,
            validateResumeVolume: { _, _, _ in volumeMatches },
            dfuController: dfuController,
            targetResolver: resolver ?? { target },
            diskSizeProvider: { _ in target?.totalBytes ?? 0 },
            freeSpaceProvider: { _ in freeBytes },
            fileSizeProvider: { _ in fileBytes },
            wholeDiskChecker: { _ in target?.wholeDiskLayoutKnown ?? false },
            helperRunner: { args, elevate, timeout in
                script.next(args, elevate: elevate, timeout: timeout)
            },
            serviceModeStateProvider: { serviceState.get() },
            unlockRequester: {
                if let counter = unlockAttemptCounter {
                    counter.set(counter.get() + 1)
                }
                if alwaysAwaitingHardwareConfirm {
                    return .awaitingHardwareConfirm
                }
                var queue = unlockQueue.get()
                let outcome = queue.isEmpty ? .unlocked : queue.removeFirst()
                unlockQueue.set(queue)
                if outcome == .unlocked {
                    let current = serviceState.get()
                    serviceState.set((isServiceMode: current.isServiceMode, isReadOnly: false))
                }
                return outcome
            },
            relockRequester: {
                let current = serviceState.get()
                serviceState.set((isServiceMode: current.isServiceMode, isReadOnly: true))
                onRelock?()
            },
            bootstrapWriter: { _, volumeName, _, _, _ in
                var volumes = recordedBootstrapVolumes.get()
                volumes.append(volumeName)
                recordedBootstrapVolumes.set(volumes)
                return bootstrapResult
            },
            artifactsProvider: { artifacts },
            firmwareVerifier: { partURL, _ in
                var urls = recordedVerifiedParts.get()
                urls.append(partURL)
                recordedVerifiedParts.set(urls)
                return firmwareVerificationRefusal
            },
            workspaceEjectFallback: { _, _ in fallbackEjects },
            unlockRetryDelayNanoseconds: 1_000_000,
            unlockConfirmationWindowNanoseconds: unlockConfirmationWindowNanoseconds,
            backupPollIntervalNanoseconds: 5_000_000,
            postEjectHoldNanoseconds: 5_000_000,
            dfuSuccessHoldNanoseconds: 5_000_000)
        return (controller, appleGuard)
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

    // MARK: - preference store & CompanionStore lifecycle

    func testPreferenceStoresAndCompanionStoreFirstLaunchLifecycle() {
        let memoryStore = InMemoryFirstInstallPreferenceStore(completed: false)
        XCTAssertFalse(memoryStore.hasCompletedFirstInstall)
        memoryStore.markFirstInstallCompleted()
        XCTAssertTrue(memoryStore.hasCompletedFirstInstall)

        let suiteName = "denpod.firstInstallTests.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }

        let defaultsStoreA = UserDefaultsFirstInstallPreferenceStore(defaults: defaults)
        XCTAssertFalse(defaultsStoreA.hasCompletedFirstInstall)
        defaultsStoreA.markFirstInstallCompleted()
        let defaultsStoreB = UserDefaultsFirstInstallPreferenceStore(defaults: defaults)
        XCTAssertTrue(defaultsStoreB.hasCompletedFirstInstall)

        let freshPref = InMemoryFirstInstallPreferenceStore(completed: false)
        let store = CompanionStore(
            monitor: DeviceMonitor(),
            secretStore: InMemorySecretStore(),
            firstInstallStore: freshPref)
        XCTAssertFalse(store.hasCompletedFirstInstall)
        XCTAssertFalse(store.isShowingFirstInstall)

        store.presentFirstInstallIfNeeded()
        XCTAssertTrue(store.isShowingFirstInstall)

        store.completeFirstInstallOnboarding()
        XCTAssertTrue(store.hasCompletedFirstInstall)
        XCTAssertFalse(store.isShowingFirstInstall)
        XCTAssertTrue(freshPref.hasCompletedFirstInstall)

        store.presentFirstInstallIfNeeded()
        XCTAssertFalse(store.isShowingFirstInstall,
                       "Subsequent launches must not auto-open First Install once completed")

        store.presentFirstInstall()
        XCTAssertTrue(store.isShowingFirstInstall,
                      "Explicit re-open from Updates & Repair must always open the wizard")
    }

    // MARK: - end-to-end First Install without backup

    func testHappyPathWithoutBackupRunsFormatFirmwareEjectAndDFUBootloaderWithoutJournalCheck() async throws {
        let fixture = try makeArtifactFixture()
        let processMock = MockFirstInstallProcessController(
            pidsByName: ["AMPDevicesAgent": [501], "AMPDeviceDiscoveryAgent": [502]])
        let script = FirstInstallHelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk7")],
            "prepare-new-device": [ok("MBR partition complete")],
            "install-firmware": [ok("wrote firmware.part at sector 16384")],
            "eject": [ok("ejected /dev/disk7")],
        ])
        let bootstrapVolumes = FirstInstallBox<[String]>([])
        let verifiedParts = FirstInstallBox<[URL]>([])

        let (controller, appleGuard) = makeController(
            target: stockAppleTarget(),
            artifacts: fixture.artifacts,
            script: script,
            processController: processMock,
            recordedBootstrapVolumes: bootstrapVolumes,
            recordedVerifiedParts: verifiedParts)

        await controller.beginSetup(bundledManifest: fixture.manifest)
        XCTAssertEqual(controller.stage, .setup)
        controller.selectBackupChoice(.withoutBackup)
        controller.volumeName = "My DenPod"
        controller.understandsLoss = true
        XCTAssertTrue(controller.canStartPrepare)

        controller.startPrepare(bundledManifest: fixture.manifest)
        await controller.awaitPipelineForTesting()
        await controller.awaitDFUWatcherForTesting()

        XCTAssertEqual(script.subcommands,
                       ["unmount", "prepare-new-device", "install-firmware", "eject"])
        XCTAssertEqual(script.count("journal-check"), 0,
                       "First Install must never run a slow journal-check on a fresh partition")
        XCTAssertEqual(script.count("verify"), 0)

        let prepareCall = script.calls.first { $0.first == "prepare-new-device" }
        XCTAssertEqual(prepareCall, ["prepare-new-device", "disk7", "My DenPod", "--no-backup"])

        let installCall = script.calls.first { $0.first == "install-firmware" }
        XCTAssertEqual(installCall, ["install-firmware", "disk7", fixture.partURL.path, "16384"])

        XCTAssertEqual(bootstrapVolumes.get(), ["My DenPod"])
        XCTAssertEqual(verifiedParts.get(), [fixture.partURL, fixture.partURL])

        XCTAssertEqual(controller.stage, .complete)
        XCTAssertNil(controller.failure)
        XCTAssertNil(controller.verifiedBackup)
        XCTAssertEqual(controller.prepareSummary?.volumeName, "My DenPod")
        XCTAssertNil(controller.prepareSummary?.backup)
        XCTAssertEqual(controller.prepareSummary?.bootstrapWritten, true)
        XCTAssertEqual(controller.prepareSummary?.firmwareFlashed, true)
        XCTAssertEqual(controller.prepareSummary?.ejected, true)

        // Verify the bootloader invocation contract uses `--bl-inst` and never `--single`.
        let bootArgs = try PrivilegedCommand.dfuFlashBootloader(imagePath: fixture.bootloaderURL.path).arguments()
        XCTAssertEqual(bootArgs[1], "--bl-inst")
        XCTAssertFalse(bootArgs.contains("--single"))

        XCTAssertEqual(appleGuard.snapshot, .inactive,
                       "Apple Device Manager helpers must resume once DFU finishes")
        XCTAssertEqual(processMock.signalCount(SIGSTOP, to: 501), 1)
        XCTAssertEqual(processMock.signalCount(SIGCONT, to: 501), 1)
        XCTAssertEqual(processMock.signalCount(SIGSTOP, to: 502), 1)
        XCTAssertEqual(processMock.signalCount(SIGCONT, to: 502), 1)
    }

    // MARK: - end-to-end First Install with verified backup + retry

    func testWithVerifiedBackupAndRetryReusesVerifiedBackupWithoutReimaging() async throws {
        let fixture = try makeArtifactFixture()
        let backupURL = try makeBackupURL()
        let sha = String(repeating: "c", count: 64)
        let bytes: UInt64 = 120_000_000_000

        let script = FirstInstallHelperScript(queues: [
            "unmount": [ok("unmounted"), ok("unmounted")],
            "raw-image": [ok("bytes=\(bytes)\nsha256=\(sha)")],
            "prepare-new-device": [
                fail("diskutil partitionDisk failed transiently"),
                ok("partitioned clean"),
            ],
            "install-firmware": [ok("firmware written")],
            "eject": [ok("ejected")],
        ])

        let (controller, _) = makeController(
            target: stockAppleTarget(),
            artifacts: fixture.artifacts,
            script: script,
            freeBytes: 300_000_000_000,
            fileBytes: bytes)

        await controller.beginSetup(bundledManifest: fixture.manifest)
        controller.selectBackupChoice(.verifiedBackup(destinationURL: backupURL))
        controller.understandsLoss = true
        XCTAssertTrue(controller.canStartPrepare)

        controller.startPrepare(bundledManifest: fixture.manifest)
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(controller.stage, .preparing)
        XCTAssertEqual(controller.failure?.stage, .preparing)
        XCTAssertEqual(controller.verifiedBackup?.sha256, sha)
        XCTAssertEqual(controller.verifiedBackup?.path, backupURL.path)
        XCTAssertEqual(script.count("raw-image"), 1)

        controller.retry()
        await controller.awaitPipelineForTesting()
        await controller.awaitDFUWatcherForTesting()

        XCTAssertEqual(script.count("raw-image"), 1,
                       "Retry for the same target must reuse verifiedBackup without re-imaging")
        let fourArgCalls = script.calls.filter { $0.first == "prepare-new-device" }
        XCTAssertEqual(fourArgCalls.count, 2)
        XCTAssertEqual(fourArgCalls.last,
                       ["prepare-new-device", "disk7", "DenPod", sha, backupURL.path])
        XCTAssertEqual(controller.stage, .complete)
        XCTAssertEqual(controller.prepareSummary?.backup?.sha256, sha)
        XCTAssertEqual(controller.prepareSummary?.ejected, true)
    }

    // MARK: - Service Mode unlock & relock

    func testServiceModeTargetUnlocksBeforeFormatAndRelocksBeforeEject() async throws {
        let fixture = try makeArtifactFixture()
        let serviceState = FirstInstallBox((isServiceMode: true, isReadOnly: true))
        let script = FirstInstallHelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk8")],
            "prepare-new-device": [ok("partitioned")],
            "install-firmware": [ok("flashed")],
            "eject": [ok("ejected")],
        ])

        let (controller, _) = makeController(
            target: serviceTarget(),
            artifacts: fixture.artifacts,
            script: script,
            serviceState: serviceState,
            unlockOutcomes: [.awaitingHardwareConfirm, .unlocked],
            onRelock: { script.note("relock") })

        await controller.beginSetup(bundledManifest: fixture.manifest)
        controller.selectBackupChoice(.withoutBackup)
        controller.understandsLoss = true

        controller.startPrepare(bundledManifest: fixture.manifest)
        await controller.awaitPipelineForTesting()
        await controller.awaitDFUWatcherForTesting()

        XCTAssertEqual(controller.stage, .complete)
        XCTAssertTrue(serviceState.get().isReadOnly)
        let events = script.events
        guard let relockIndex = events.firstIndex(of: "relock"),
              let ejectIndex = events.firstIndex(of: "eject") else {
            XCTFail("Expected relock before eject, events were \(events)")
            return
        }
        XCTAssertLessThan(relockIndex, ejectIndex)
    }

    /// The nonblocking confirm refuses immediately, so the retry loop must
    /// spend the existing 10-second confirmation window and then stop — a
    /// zero window still asks exactly once and never retries forever.
    func testServiceModeUnlockRefusalStopsAtTheConfirmationWindow() async throws {
        let fixture = try makeArtifactFixture()
        let serviceState = FirstInstallBox((isServiceMode: true, isReadOnly: true))
        let script = FirstInstallHelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk8")],
            "prepare-new-device": [ok("must not run")],
        ])
        let attempts = FirstInstallBox(0)
        let (controller, _) = makeController(
            target: serviceTarget(),
            artifacts: fixture.artifacts,
            script: script,
            serviceState: serviceState,
            alwaysAwaitingHardwareConfirm: true,
            unlockAttemptCounter: attempts,
            unlockConfirmationWindowNanoseconds: 0)

        await controller.beginSetup(bundledManifest: fixture.manifest)
        controller.selectBackupChoice(.withoutBackup)
        controller.understandsLoss = true

        controller.startPrepare(bundledManifest: fixture.manifest)
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(attempts.get(), 1,
                       "a spent confirmation window must stop the retry loop")
        XCTAssertEqual(script.count("prepare-new-device"), 0)
        XCTAssertEqual(controller.failure?.stepTitle, "Service Mode Unlock")
    }

    /// An ambiguous transport failure is not a plain refusal: it fails the
    /// pipeline on the first attempt instead of being retried, because the
    /// command may have reached the device and the helper has already run
    /// its relock cleanup.
    func testServiceModeUnlockAmbiguousFailureIsNotRetriedAsAPlainRefusal() async throws {
        let fixture = try makeArtifactFixture()
        let serviceState = FirstInstallBox((isServiceMode: true, isReadOnly: true))
        let script = FirstInstallHelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk8")],
            "prepare-new-device": [ok("must not run")],
        ])
        let attempts = FirstInstallBox(0)
        let (controller, _) = makeController(
            target: serviceTarget(),
            artifacts: fixture.artifacts,
            script: script,
            serviceState: serviceState,
            unlockOutcomes: [.failed("transport lost")],
            unlockAttemptCounter: attempts)

        await controller.beginSetup(bundledManifest: fixture.manifest)
        controller.selectBackupChoice(.withoutBackup)
        controller.understandsLoss = true

        controller.startPrepare(bundledManifest: fixture.manifest)
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(attempts.get(), 1,
                       "an ambiguous failure must not be retried as a refusal")
        XCTAssertEqual(script.count("prepare-new-device"), 0)
        XCTAssertEqual(controller.failure?.stepTitle, "Service Mode Unlock")
    }

    // MARK: - safety refusals & dismissability

    func testSafetyRefusalsForFreeSpaceDisk0SyncLUNAndUnverifiedStockIPod() async throws {
        let fixture = try makeArtifactFixture()
        let backupURL = try makeBackupURL()

        // 1. Insufficient free space when backup is chosen
        let script1 = FirstInstallHelperScript(queues: [:])
        let (lowSpace, _) = makeController(
            target: stockAppleTarget(totalBytes: 10_000_000),
            artifacts: fixture.artifacts,
            script: script1,
            freeBytes: 5_000_000)
        await lowSpace.beginSetup(bundledManifest: fixture.manifest)
        lowSpace.selectBackupChoice(.verifiedBackup(destinationURL: backupURL))
        lowSpace.understandsLoss = true
        XCTAssertTrue(lowSpace.insufficientFreeSpace)
        XCTAssertFalse(lowSpace.canStartPrepare)
        lowSpace.startPrepare(bundledManifest: fixture.manifest)
        await lowSpace.awaitPipelineForTesting()
        XCTAssertTrue(script1.calls.isEmpty)

        // 2. Startup disk (disk0)
        let script2 = FirstInstallHelperScript(queues: [:])
        let (systemDisk, _) = makeController(
            target: stockAppleTarget(bsdDisk: "disk0"),
            artifacts: fixture.artifacts,
            script: script2)
        await systemDisk.beginSetup(bundledManifest: fixture.manifest)
        systemDisk.selectBackupChoice(.withoutBackup)
        systemDisk.understandsLoss = true
        XCTAssertFalse(systemDisk.canStartPrepare)
        systemDisk.startPrepare(bundledManifest: fixture.manifest)
        await systemDisk.awaitPipelineForTesting()
        XCTAssertTrue(script2.calls.isEmpty)

        // 3. DenPod USB Sync Mode shrouded LUN (0x1209:0x0001)
        let shrouded = FirstInstallTarget(
            bsdDisk: "disk6",
            deviceName: "DenPod Classic",
            totalBytes: 120_000_000_000,
            usbVendorID: 0x1209,
            usbProductID: 0x0001,
            usbProductName: "DenPod Classic",
            isServiceMode: false,
            isDFU: false,
            isShroudedSyncLUN: true,
            wholeDiskLayoutKnown: true,
            isManualSelection: false)
        let script3 = FirstInstallHelperScript(queues: [:])
        let (syncBlocked, _) = makeController(
            target: shrouded,
            artifacts: fixture.artifacts,
            script: script3)
        await syncBlocked.beginSetup(bundledManifest: fixture.manifest)
        syncBlocked.selectBackupChoice(.withoutBackup)
        syncBlocked.understandsLoss = true
        XCTAssertFalse(syncBlocked.canStartPrepare)

        // 4. Stock Apple iPod 0x05AC:0x1261 without verified whole-disk layout
        let unverifiedStock = stockAppleTarget(wholeDiskLayoutKnown: false)
        let script4 = FirstInstallHelperScript(queues: [:])
        let (stockBlocked, _) = makeController(
            target: unverifiedStock,
            artifacts: fixture.artifacts,
            script: script4)
        await stockBlocked.beginSetup(bundledManifest: fixture.manifest)
        stockBlocked.selectBackupChoice(.withoutBackup)
        stockBlocked.understandsLoss = true
        XCTAssertFalse(stockBlocked.canStartPrepare)
    }

    func testCanDismissIsFalseWhilePartitioningOrFlashingAndEndSessionResumesAppleGuard() async throws {
        let fixture = try makeArtifactFixture()
        let dfuDevice = detectedDFUDevice()
        let stockTarget = stockAppleTarget()
        let prepareGate = FirstInstallGate()
        let flashGate = FirstInstallGate()
        let processMock = MockFirstInstallProcessController(pidsByName: ["AMPDevicesAgent": [601]])
        let appleGuard = AppleDeviceManagerGuard(controller: processMock, registerLifecycleHooks: false)

        let dfuController = DFUUpdateWizardController(
            appleGuard: appleGuard,
            scanIntervalNanoseconds: 5_000_000,
            detectedHoldNanoseconds: 5_000_000,
            scanProbe: { _, _ in .detected(dfuDevice) },
            flashRunner: { _, _ in
                await flashGate.wait()
                return DenPodHelperRunner.Outcome(
                    ok: true, stdout: "DFU flashed", stderr: "", error: nil, exitCode: 0)
            },
            monitorScanner: { nil })

        let controller = FirstInstallWizardController(
            dfuController: dfuController,
            targetResolver: { stockTarget },
            diskSizeProvider: { _ in 120_000_000_000 },
            freeSpaceProvider: { _ in 250_000_000_000 },
            fileSizeProvider: { _ in 0 },
            wholeDiskChecker: { _ in true },
            helperRunner: { args, _, _ in
                if args.first == "prepare-new-device" {
                    await prepareGate.wait()
                }
                return DenPodHelperRunner.Outcome(
                    ok: true, stdout: "ok", stderr: "", error: nil, exitCode: 0)
            },
            serviceModeStateProvider: { (false, false) },
            unlockRequester: { .unlocked },
            relockRequester: {},
            bootstrapWriter: { _, _, _, _, _ in .success(()) },
            artifactsProvider: { fixture.artifacts },
            firmwareVerifier: { _, _ in nil },
            workspaceEjectFallback: { _, _ in true },
            unlockRetryDelayNanoseconds: 1_000_000,
            backupPollIntervalNanoseconds: 5_000_000,
            postEjectHoldNanoseconds: 5_000_000,
            dfuSuccessHoldNanoseconds: 5_000_000)

        await controller.beginSetup(bundledManifest: fixture.manifest)
        controller.selectBackupChoice(.withoutBackup)
        controller.understandsLoss = true
        XCTAssertTrue(controller.canDismiss)

        controller.startPrepare(bundledManifest: fixture.manifest)
        let enteredPrepare = await waitUntil {
            controller.prepareSubstep == .partitioning
        }
        XCTAssertTrue(enteredPrepare)
        XCTAssertTrue(controller.isWorking)
        XCTAssertFalse(controller.canDismiss)

        prepareGate.open()
        let enteredFlashing = await waitUntil {
            controller.dfuController.isFlashing
        }
        XCTAssertTrue(enteredFlashing)
        XCTAssertFalse(controller.canDismiss)
        XCTAssertTrue(appleGuard.snapshot.isActive)

        flashGate.open()
        await controller.awaitPipelineForTesting()
        await controller.awaitDFUWatcherForTesting()

        XCTAssertEqual(controller.stage, .complete)
        XCTAssertTrue(controller.canDismiss)
        XCTAssertEqual(appleGuard.snapshot, .inactive)
        XCTAssertEqual(processMock.signalCount(SIGCONT, to: 601), 1)
    }

    func testEndSessionDuringDFUScanningResumesAppleDeviceManagerGuard() async throws {
        let fixture = try makeArtifactFixture()
        let processMock = MockFirstInstallProcessController(pidsByName: ["AMPDevicesAgent": [701]])
        let script = FirstInstallHelperScript(queues: [:])
        let (controller, appleGuard) = makeController(
            target: stockAppleTarget(),
            artifacts: fixture.artifacts,
            script: script,
            processController: processMock,
            dfuScanResult: .notFound("no DFU devices"))

        await controller.beginSetup(bundledManifest: fixture.manifest)
        controller.selectBackupChoice(.withoutBackup)
        controller.understandsLoss = true
        controller.startPrepare()
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(controller.stage, .dfu)
        XCTAssertEqual(script.count("install-firmware"), 1)
        let sessionStarted = await waitUntil {
            controller.dfuController.isSessionActive && appleGuard.snapshot.isActive
        }
        XCTAssertTrue(sessionStarted)
        XCTAssertEqual(processMock.signalCount(SIGSTOP, to: 701), 1)

        controller.endSession()
        await controller.awaitDFUWatcherForTesting()
        XCTAssertEqual(appleGuard.snapshot, .inactive)
        XCTAssertEqual(processMock.signalCount(SIGCONT, to: 701), 1)
    }

    func testDirectDFUSessionWithoutVerifiedPrepareIsRefused() async throws {
        let fixture = try makeArtifactFixture()
        let script = FirstInstallHelperScript(queues: [:])
        let (controller, _) = makeController(
            target: nil,
            artifacts: fixture.artifacts,
            script: script,
            dfuScanResult: .detected(detectedDFUDevice()))

        await controller.beginSetup(bundledManifest: fixture.manifest)
        await controller.dfuController.startSession(
            bundledManifest: fixture.manifest,
            activeManifest: nil,
            prediscoveredArtifacts: fixture.artifacts)

        XCTAssertEqual(controller.stage, .setup)
        XCTAssertTrue(controller.dfuController.manifestRefused)
        XCTAssertEqual(controller.dfuController.manifestStatus,
                       DFUCompatibilityRefusal.missingDevice.message)
        XCTAssertFalse(script.events.contains { $0.hasPrefix("dfu-flash:") })
        controller.endSession()
    }

    func testFirmwarePartVerificationRefusalStopsBeforeWritingFirmwareOrEjecting() async throws {
        let fixture = try makeArtifactFixture()
        let script = FirstInstallHelperScript(queues: [
            "unmount": [ok("unmounted /dev/disk7")],
            "prepare-new-device": [ok("partitioned")],
            "install-firmware": [ok("must not run")],
            "eject": [ok("must not run")],
        ])
        let (controller, _) = makeController(
            target: stockAppleTarget(),
            artifacts: fixture.artifacts,
            script: script,
            firmwareVerificationRefusal: "Refused firmware part digest mismatch")

        await controller.beginSetup(bundledManifest: fixture.manifest)
        controller.selectBackupChoice(.withoutBackup)
        controller.understandsLoss = true

        controller.startPrepare(bundledManifest: fixture.manifest)
        await controller.awaitPipelineForTesting()

        XCTAssertEqual(script.subcommands, [])
        XCTAssertEqual(script.count("install-firmware"), 0)
        XCTAssertEqual(script.count("eject"), 0)
        XCTAssertEqual(controller.stage, .preparing)
        XCTAssertEqual(controller.failure?.stage, .preparing)
        XCTAssertEqual(controller.failure?.stepTitle, "Verify Firmware Part")
        XCTAssertEqual(controller.failure?.message, "Refused firmware part digest mismatch")
    }

    func testFirmwareRetryNeverRepartitionsOrBootstrapsAgain() async throws {
        let fixture = try makeArtifactFixture()
        let script = FirstInstallHelperScript(queues: [
            "unmount": [ok()], "prepare-new-device": [ok()],
            "install-firmware": [fail("read-back failed"), ok("verified")],
            "eject": [ok()]])
        let volumes = FirstInstallBox<[String]>([])
        let (controller, _) = makeController(target: stockAppleTarget(), artifacts: fixture.artifacts,
            script: script, recordedBootstrapVolumes: volumes)
        await controller.beginSetup(bundledManifest: fixture.manifest)
        controller.selectBackupChoice(.withoutBackup)
        controller.understandsLoss = true
        controller.startPrepare()
        await controller.awaitPipelineForTesting()
        XCTAssertEqual(controller.failure?.stepTitle, "Install Firmware")
        controller.retry()
        await controller.awaitPipelineForTesting()
        await controller.awaitDFUWatcherForTesting()
        XCTAssertEqual(controller.stage, .complete)
        XCTAssertEqual(script.subcommands, ["unmount", "prepare-new-device", "install-firmware",
                                            "install-firmware", "eject"])
        XCTAssertEqual(volumes.get(), ["DenPod"])
    }

    func testLiveVerifierRejectsPlaceholderDigest() throws {
        let fixture = try makeArtifactFixture()
        XCTAssertNotNil(FirstInstallWizardController.liveFirmwareVerifier()(fixture.partURL, fixture.manifest))
    }

    func testRelaunchResumesOnSameSerialOnlyWithoutReformatting() async throws {
        let suite = "denpod.recovery.\(UUID().uuidString)"
        let defaults = try XCTUnwrap(UserDefaults(suiteName: suite))
        defer { defaults.removePersistentDomain(forName: suite) }
        let fixture = try makeArtifactFixture()
        let script = FirstInstallHelperScript(queues: [
            "unmount": [ok()], "prepare-new-device": [ok()],
            "install-firmware": [fail("unplugged"), ok("verified")], "eject": [ok()]])
        let (first, _) = makeController(target: stockAppleTarget(), artifacts: fixture.artifacts,
                                        script: script, defaults: defaults)
        await first.beginSetup(bundledManifest: fixture.manifest)
        first.understandsLoss = true
        first.startPrepare()
        await first.awaitPipelineForTesting()
        first.endSession()
        var other = stockAppleTarget()
        other.usbSerial = "OTHER"
        let (wrong, _) = makeController(target: other, artifacts: fixture.artifacts,
                                        script: script, defaults: defaults)
        await wrong.beginSetup(bundledManifest: fixture.manifest)
        XCTAssertFalse(wrong.canResume)
        wrong.resumePreparation()
        XCTAssertEqual(script.calls.count, 3)
        let (stale, _) = makeController(target: stockAppleTarget(), artifacts: fixture.artifacts,
            script: script, defaults: defaults, volumeMatches: false)
        await stale.beginSetup(bundledManifest: fixture.manifest)
        stale.resumePreparation()
        await stale.awaitPipelineForTesting()
        XCTAssertEqual(stale.failure?.stepTitle, "Check Prepared Volume")
        XCTAssertEqual(script.calls.count, 3)
        let (next, _) = makeController(target: stockAppleTarget(bsdDisk: "disk9"),
            artifacts: fixture.artifacts, script: script, defaults: defaults)
        await next.beginSetup(bundledManifest: fixture.manifest)
        XCTAssertTrue(next.canResume)
        XCTAssertFalse(next.understandsLoss)
        next.resumePreparation()
        await next.awaitPipelineForTesting()
        await next.awaitDFUWatcherForTesting()
        XCTAssertEqual(next.stage, .complete)
        XCTAssertEqual(script.count("prepare-new-device"), 1)
        XCTAssertEqual(script.calls.last, ["eject", "disk9"])
        let (last, _) = makeController(target: stockAppleTarget(), artifacts: fixture.artifacts,
                                       script: script, defaults: defaults)
        await last.beginSetup(bundledManifest: fixture.manifest)
        XCTAssertNil(last.resumeDescription)
    }

    func testTransientAbsenceRetriesDiscoveryOnly() async throws {
        let fixture = try makeArtifactFixture()
        let target = stockAppleTarget()
        let count = FirstInstallBox(0)
        let script = FirstInstallHelperScript(queues: ["install-firmware": [ok("verified")]])
        let (controller, _) = makeController(target: target, artifacts: fixture.artifacts,
            script: script, resolver: {
                let call = count.get() + 1
                count.set(call)
                return call == 2 ? nil : target
            })
        await controller.beginSetup(bundledManifest: fixture.manifest)
        controller.understandsLoss = true
        controller.startPrepare()
        await controller.awaitPipelineForTesting()
        await controller.awaitDFUWatcherForTesting()
        XCTAssertEqual(controller.stage, .complete)
        XCTAssertEqual(script.count("prepare-new-device"), 1)
    }

    func testEjectRetryOnlyRepeatsEject() async throws {
        let fixture = try makeArtifactFixture()
        let script = FirstInstallHelperScript(queues: [
            "unmount": [ok()], "prepare-new-device": [ok()],
            "install-firmware": [ok("verified")], "eject": [fail("busy"), ok()]])
        let (controller, _) = makeController(target: stockAppleTarget(), artifacts: fixture.artifacts,
                                             script: script, fallbackEjects: false)
        await controller.beginSetup(bundledManifest: fixture.manifest)
        controller.selectBackupChoice(.withoutBackup)
        controller.understandsLoss = true
        controller.startPrepare()
        await controller.awaitPipelineForTesting()
        XCTAssertEqual(controller.failure?.stepTitle, "Eject Device")
        controller.retry()
        await controller.awaitPipelineForTesting()
        await controller.awaitDFUWatcherForTesting()
        XCTAssertEqual(controller.stage, .complete)
        XCTAssertEqual(script.subcommands, ["unmount", "prepare-new-device", "install-firmware",
                                            "eject", "eject"])
    }

    func testDifferentBootloaderStopsBeforeClaim() async throws {
        let fixture = try makeArtifactFixture()
        try Data("other".utf8).write(to: fixture.bootloaderURL)
        let script = FirstInstallHelperScript(queues: [:])
        let (controller, _) = makeController(target: stockAppleTarget(), artifacts: fixture.artifacts,
                                            script: script)
        await controller.beginSetup(bundledManifest: fixture.manifest)
        controller.selectBackupChoice(.withoutBackup)
        controller.understandsLoss = true
        controller.startPrepare()
        await controller.awaitPipelineForTesting()
        XCTAssertEqual(controller.failure?.stepTitle, "Verify Bootloader")
        XCTAssertTrue(script.subcommands.isEmpty)
    }

    func testBootstrapFailureStopsBeforeFirmwareAndDFU() async throws {
        let fixture = try makeArtifactFixture()
        let script = FirstInstallHelperScript(queues: [
            "unmount": [ok("unmounted")], "prepare-new-device": [ok("prepared")]])
        let (controller, _) = makeController(target: stockAppleTarget(), artifacts: fixture.artifacts,
            script: script, bootstrapResult: .failure(CocoaError(.fileWriteUnknown)))
        await controller.beginSetup(bundledManifest: fixture.manifest)
        controller.selectBackupChoice(.withoutBackup)
        controller.understandsLoss = true
        controller.startPrepare()
        await controller.awaitPipelineForTesting()
        XCTAssertEqual(controller.failure?.stepTitle, "Write Bootstrap Files")
        XCTAssertEqual(script.subcommands, ["unmount", "prepare-new-device"])
    }

    // MARK: - view instantiation & morph visual state mapping

    func testViewInstantiationAndPrepareMorphStateMapping() {
        let store = CompanionStore(
            monitor: DeviceMonitor(),
            secretStore: InMemorySecretStore(),
            firstInstallStore: InMemoryFirstInstallPreferenceStore())
        _ = FirstInstallWizardView(monitor: DeviceMonitor(), store: store)

        XCTAssertEqual(FirstInstallWizardView.prepareMorphState(for: nil, failed: false), .readyToFormat)
        XCTAssertEqual(FirstInstallWizardView.prepareMorphState(for: .claiming, failed: false), .readyToFormat)
        XCTAssertEqual(
            FirstInstallWizardView.prepareMorphState(
                for: .backingUp(fraction: nil, bytesWritten: 0, totalBytes: nil),
                failed: false),
            .backingUp(nil))
        XCTAssertEqual(
            FirstInstallWizardView.prepareMorphState(
                for: .backingUp(fraction: 0.42, bytesWritten: 42, totalBytes: 100),
                failed: false),
            .backingUp(0.42))
        XCTAssertEqual(
            FirstInstallWizardView.prepareMorphState(for: .awaitingServiceUnlock(attempt: 1), failed: false),
            .awaitingUnlock)
        XCTAssertEqual(
            FirstInstallWizardView.prepareMorphState(for: .partitioning, failed: false),
            .partitioning)
        XCTAssertEqual(
            FirstInstallWizardView.prepareMorphState(for: .writingBootstrapAndFirmware, failed: false),
            .writingFirmware)
        XCTAssertEqual(
            FirstInstallWizardView.prepareMorphState(for: .ejecting, failed: false),
            .ejecting)
        XCTAssertEqual(
            FirstInstallWizardView.prepareMorphState(for: .ejected, failed: false),
            .ejected)
        XCTAssertEqual(
            FirstInstallWizardView.prepareMorphState(for: .partitioning, failed: true),
            .failed)
    }
}
