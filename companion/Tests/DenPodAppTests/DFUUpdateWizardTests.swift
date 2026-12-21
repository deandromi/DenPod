// DenPod companion tests — the DFU wizard and the Apple Device Manager guard.
//
// Every case drives recording doubles: the process controller never signals
// a real daemon (`registerLifecycleHooks: false`, always), the scan probe
// returns scripted results, and the flash runner returns scripted helper
// outcomes. The only real files are the temporary `.ipod` images the
// manifest check reads.

import Darwin
import Foundation
import XCTest
@testable import DenPodApp
@testable import DenPodCompanion

/// A recording `AppleDeviceManagerProcessControlling`. SIGSTOP marks a PID
/// stopped and SIGCONT clears it, exactly as `kill` would, so the guard's
/// already-stopped skip is exercised rather than bypassed.
private final class MockAppleDeviceManagerProcessController: AppleDeviceManagerProcessControlling, @unchecked Sendable {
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

    func addPID(_ pid: pid_t, named processName: String) {
        lock.lock()
        defer { lock.unlock() }
        if pidsByName[processName]?.contains(pid) != true {
            pidsByName[processName, default: []].append(pid)
        }
    }

    func signalCount(_ signal: Int32, to pid: pid_t) -> Int {
        lock.lock()
        defer { lock.unlock() }
        return recordedSignals.filter { $0.signal == signal && $0.pid == pid }.count
    }
}

/// Counts probe calls and always answers with the one scripted result.
private final class ScanRecorder: @unchecked Sendable {
    private let lock = NSLock()
    private let result: DFUScanProbeResult
    private var calls = 0

    init(result: DFUScanProbeResult) {
        self.result = result
    }

    func next() -> DFUScanProbeResult {
        lock.lock()
        defer { lock.unlock() }
        calls += 1
        return result
    }

    var callCount: Int {
        lock.lock()
        defer { lock.unlock() }
        return calls
    }
}

/// Records every flash attempt (path + elevation) and returns the scripted
/// outcomes in order, then a plain success.
private final class FlashRecorder: @unchecked Sendable {
    private let lock = NSLock()
    private var outcomes: [DenPodHelperRunner.Outcome]
    private var recordedCalls: [(path: String, elevate: Bool)] = []

    init(outcomes: [DenPodHelperRunner.Outcome]) {
        self.outcomes = outcomes
    }

    func next(imageURL: URL, elevate: Bool) -> DenPodHelperRunner.Outcome {
        lock.lock()
        defer { lock.unlock() }
        recordedCalls.append((path: imageURL.path, elevate: elevate))
        if outcomes.isEmpty {
            return DenPodHelperRunner.Outcome(ok: true, stdout: "DFU flash complete",
                                               stderr: "", error: nil, exitCode: 0)
        }
        return outcomes.removeFirst()
    }

    var calls: [(path: String, elevate: Bool)] {
        lock.lock()
        defer { lock.unlock() }
        return recordedCalls
    }

    var elevateFlags: [Bool] {
        calls.map(\.elevate)
    }
}

private func compatibleVersionDevice(
    firmware: DenPodVersion = DenPodVersion(major: 0, minor: 9, patch: 0),
    bootloader: DenPodVersion = DenPodVersion(major: 0, minor: 8, patch: 0),
    boardID: UInt32 = 6,
    isServiceMode: Bool = false
) -> ConnectedDevice {
    ConnectedDevice(
        id: "dfu-version-evidence",
        name: "DenPod Classic",
        mountURL: URL(fileURLWithPath: "/tmp", isDirectory: true),
        bsdDisk: "disk99",
        totalBytes: 1_000_000,
        freeBytes: 500_000,
        version: firmware,
        bootloaderVersion: bootloader,
        boardID: boardID,
        failureCode: nil,
        isServiceMode: isServiceMode)
}

@MainActor
final class DFUUpdateWizardTests: XCTestCase {

    nonisolated(unsafe) private var temporaryDirectories: [URL] = []

    override func tearDownWithError() throws {
        for directory in temporaryDirectories {
            try? FileManager.default.removeItem(at: directory)
        }
        temporaryDirectories.removeAll()
        try super.tearDownWithError()
    }

    // MARK: - fixtures

    private func makeBootloaderImage(contents: String = "denpod-bootloader-test-bytes") throws -> URL {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DFUUpdateWizardTests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        temporaryDirectories.append(directory)
        let url = directory.appendingPathComponent("bootloader-test.ipod")
        try Data(contents.utf8).write(to: url)
        return url
    }

    private func artifacts(bootloaderURL: URL?) -> BundledReleaseArtifacts {
        BundledReleaseArtifacts(bootloaderURL: bootloaderURL, mks5lbootURL: nil)
    }

    private func detectedDevice() -> DFUDetectedDevice {
        DFUDetectedDevice(vendorID: 0x05AC, productID: 0x1223,
                          modelName: "iPod Nano 3G / Classic", mode: "DFU",
                          dfuState: 2, rawOutput: "[INFO] IOKit: found [05AC:1223]")
    }

    private func attachedDFUDevice() -> AttachedDevice {
        AttachedDevice(name: "iPod", vendorID: 0x05AC, productID: 0x1223,
                       bsdDisks: [], isMounted: false, isDFU: true)
    }

    private func successOutcome(_ text: String = "DFU flash complete") -> DenPodHelperRunner.Outcome {
        DenPodHelperRunner.Outcome(ok: true, stdout: text, stderr: "", error: nil, exitCode: 0)
    }

    private func failureOutcome(_ text: String) -> DenPodHelperRunner.Outcome {
        DenPodHelperRunner.Outcome(ok: false, stdout: "", stderr: text, error: nil, exitCode: 1)
    }

    private func makeController(
        appleGuard: AppleDeviceManagerGuard,
        scanProbe: @escaping DFUUpdateWizardController.ScanProbe,
        flashRunner: @escaping DFUUpdateWizardController.FlashRunner,
        monitorScanner: @escaping DFUUpdateWizardController.DeviceMonitorScanner = { nil },
        deviceProvider: (@MainActor () -> ConnectedDevice?)? = nil
    ) -> DFUUpdateWizardController {
        DFUUpdateWizardController(
            appleGuard: appleGuard,
            scanIntervalNanoseconds: 10_000_000,
            detectedHoldNanoseconds: 10_000_000,
            scanProbe: scanProbe,
            flashRunner: flashRunner,
            monitorScanner: monitorScanner,
            connectedDeviceProvider: deviceProvider ?? { compatibleVersionDevice() })
    }

    private func waitUntil(timeout: TimeInterval = 5,
                           condition: @MainActor () -> Bool) async -> Bool {
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            if condition() { return true }
            try? await Task.sleep(nanoseconds: 10_000_000)
        }
        return condition()
    }

    private func sleep(_ seconds: TimeInterval) async {
        try? await Task.sleep(nanoseconds: UInt64(seconds * 1_000_000_000))
    }

    private func successValue(_ controller: DFUUpdateWizardController) -> DFUFlashSuccess? {
        guard case let .succeeded(success) = controller.phase else { return nil }
        return success
    }

    private func failureValue(_ controller: DFUUpdateWizardController) -> DFUFlashFailure? {
        guard case let .failed(failure) = controller.phase else { return nil }
        return failure
    }

    private func scanningAttempt(_ controller: DFUUpdateWizardController) -> Int? {
        guard case let .scanning(attempt) = controller.phase else { return nil }
        return attempt
    }

    /// A manifest whose bootloader digest is `…0001` at the image's own
    /// length, so the check reaches the digest comparison and refuses there.
    private func mismatchedBootloaderManifest(imageLength: UInt32) throws -> UpdateManifest {
        let wrongHash = try XCTUnwrap(ContentHash(String(format: "%064x", 1)))
        let zeroHash = try XCTUnwrap(ContentHash(String(repeating: "0", count: 64)))
        let signature = try XCTUnwrap(Ed25519Signature([UInt8](repeating: 1, count: 64)))
        let version = DenPodVersion(major: 0, minor: 9, patch: 0)
        return UpdateManifest(
            boardID: 0x6,
            bootloader: UpdateManifest.BootloaderRelease(
                version: version, imageLength: imageLength, appleChecksum: 0,
                imageSHA256: wrongHash),
            firmware: UpdateManifest.FirmwareRelease(
                version: version, slot: .zero, loadAddress: 0x0800_0000,
                imageLength: 1, keyID: 0, imageSHA256: zeroHash,
                signature: signature))
    }

    private func matchingManifest(_ image: URL, withheld: Bool = false) throws -> UpdateManifest {
        let data = try Data(contentsOf: image)
        let base = try mismatchedBootloaderManifest(imageLength: UInt32(data.count))
        return UpdateManifest(boardID: base.boardID, bootloader: .init(
            version: withheld ? DenPodVersion(major: 0, minor: 0, patch: 0) : base.bootloader.version,
            imageLength: UInt32(data.count), appleChecksum: 0, imageSHA256: .of(data: data)),
            firmware: base.firmware)
    }

    func testWithheldBootloaderRefusedEvenWithMatchingDigest() throws {
        let image = try makeBootloaderImage()
        let controller = DFUUpdateWizardController()
        controller.selectImage(image, bundledManifest: nil, activeManifest: nil)
        XCTAssertTrue(controller.manifestRefused)
        controller.selectImage(image, bundledManifest: nil,
                               activeManifest: try matchingManifest(image, withheld: true))
        XCTAssertTrue(controller.manifestRefused)
    }

    // MARK: - the guard

    func testAcquirePauseStopsRunningHelpersAndSkipsAlreadyStopped() {
        let mock = MockAppleDeviceManagerProcessController(
            pidsByName: ["AMPDevicesAgent": [101, 102]], stoppedPIDs: [102])
        let pauseGuard = AppleDeviceManagerGuard(controller: mock, registerLifecycleHooks: false)

        let snapshot = pauseGuard.acquirePause()

        XCTAssertTrue(snapshot.isActive)
        XCTAssertEqual(snapshot.pausedCount, 1)
        XCTAssertEqual(snapshot.pausedProcessNames, ["AMPDevicesAgent"])
        XCTAssertEqual(mock.signalCount(SIGSTOP, to: 101), 1)
        XCTAssertEqual(mock.signalCount(SIGSTOP, to: 102), 0)
        XCTAssertTrue(mock.isStopped(pid: 101))

        pauseGuard.releasePause()
    }

    func testNestedLeasesOnlyResumeWhenLastLeaseReleases() {
        let mock = MockAppleDeviceManagerProcessController(
            pidsByName: ["AMPDeviceDiscoveryAgent": [201]])
        let pauseGuard = AppleDeviceManagerGuard(controller: mock, registerLifecycleHooks: false)

        _ = pauseGuard.acquirePause()
        let second = pauseGuard.acquirePause()
        XCTAssertEqual(second.pausedCount, 1)
        XCTAssertEqual(mock.signalCount(SIGSTOP, to: 201), 1)

        let firstRelease = pauseGuard.releasePause()
        XCTAssertTrue(firstRelease.isActive)
        XCTAssertEqual(firstRelease.pausedCount, 1)
        XCTAssertEqual(mock.signalCount(SIGCONT, to: 201), 0)

        let lastRelease = pauseGuard.releasePause()
        XCTAssertEqual(lastRelease, .inactive)
        XCTAssertEqual(mock.signalCount(SIGCONT, to: 201), 1)
        XCTAssertFalse(mock.isStopped(pid: 201))

        _ = pauseGuard.releasePause()
        XCTAssertEqual(mock.signalCount(SIGCONT, to: 201), 1)
    }

    func testSweepCatchesNewlySpawnedHelperWhilePaused() {
        let mock = MockAppleDeviceManagerProcessController(
            pidsByName: ["iTunesHelper": [301]])
        let pauseGuard = AppleDeviceManagerGuard(controller: mock, registerLifecycleHooks: false)

        let acquired = pauseGuard.acquirePause()
        XCTAssertEqual(acquired.pausedCount, 1)
        XCTAssertEqual(acquired.pausedProcessNames, ["iTunesHelper"])

        mock.addPID(302, named: "AMPDevicesAgent")
        let swept = pauseGuard.sweepAndPauseAdditional()
        XCTAssertEqual(swept.pausedCount, 2)
        XCTAssertEqual(swept.pausedProcessNames, ["AMPDevicesAgent", "iTunesHelper"])
        XCTAssertEqual(mock.signalCount(SIGSTOP, to: 302), 1)

        let sweptAgain = pauseGuard.sweepAndPauseAdditional()
        XCTAssertEqual(sweptAgain.pausedCount, 2)
        XCTAssertEqual(mock.signalCount(SIGSTOP, to: 302), 1)

        pauseGuard.forceResumeAll()
        XCTAssertEqual(mock.signalCount(SIGCONT, to: 301), 1)
        XCTAssertEqual(mock.signalCount(SIGCONT, to: 302), 1)
    }

    func testForceResumeAllResumesEvenWithActiveLeases() {
        let mock = MockAppleDeviceManagerProcessController(
            pidsByName: ["MobileDeviceUpdater": [401]])
        let pauseGuard = AppleDeviceManagerGuard(controller: mock, registerLifecycleHooks: false)

        _ = pauseGuard.acquirePause()
        _ = pauseGuard.acquirePause()
        XCTAssertTrue(pauseGuard.snapshot.isActive)

        pauseGuard.forceResumeAll()

        XCTAssertEqual(pauseGuard.snapshot, .inactive)
        XCTAssertEqual(mock.signalCount(SIGCONT, to: 401), 1)
        XCTAssertFalse(mock.isStopped(pid: 401))

        _ = pauseGuard.releasePause()
        XCTAssertEqual(pauseGuard.snapshot, .inactive)
        XCTAssertEqual(mock.signalCount(SIGCONT, to: 401), 1)
    }

    // MARK: - the wizard

    func testHappyPathScansDetectsHoldsFlashesAndSucceeds() async throws {
        let image = try makeBootloaderImage()
        let mock = MockAppleDeviceManagerProcessController(
            pidsByName: ["AMPDevicesAgent": [501]])
        let pauseGuard = AppleDeviceManagerGuard(controller: mock, registerLifecycleHooks: false)
        let device = detectedDevice()
        let scans = ScanRecorder(result: .detected(device))
        let flashes = FlashRecorder(outcomes: [successOutcome()])
        let controller = makeController(
            appleGuard: pauseGuard,
            scanProbe: { _, _ in scans.next() },
            flashRunner: { url, elevate in flashes.next(imageURL: url, elevate: elevate) })

        await controller.startSession(bundledManifest: try matchingManifest(image), activeManifest: nil,
                                      prediscoveredArtifacts: artifacts(bootloaderURL: image))
        XCTAssertTrue(controller.isSessionActive)

        let reachedSuccess = await waitUntil { self.successValue(controller) != nil }
        XCTAssertTrue(reachedSuccess)
        guard let success = successValue(controller) else {
            XCTFail("expected .succeeded, got \(controller.phase)")
            controller.endSession()
            return
        }
        XCTAssertEqual(success.device, device)
        XCTAssertEqual(success.imageName, image.lastPathComponent)
        XCTAssertFalse(success.usedElevation)
        XCTAssertEqual(flashes.calls.count, 1)
        XCTAssertEqual(flashes.calls.first?.path, image.path)
        XCTAssertEqual(flashes.calls.first?.elevate, false)

        XCTAssertTrue(pauseGuard.snapshot.isActive)
        XCTAssertEqual(mock.signalCount(SIGCONT, to: 501), 0)

        controller.endSession()
        XCTAssertFalse(controller.isSessionActive)
        XCTAssertEqual(pauseGuard.snapshot, .inactive)
        XCTAssertEqual(mock.signalCount(SIGCONT, to: 501), 1)
    }

    func testUnprivilegedPrivilegeErrorAutomaticallyRetriesElevated() async throws {
        let image = try makeBootloaderImage()
        let mock = MockAppleDeviceManagerProcessController(
            pidsByName: ["AMPDevicesAgent": [501]])
        let pauseGuard = AppleDeviceManagerGuard(controller: mock, registerLifecycleHooks: false)
        let scans = ScanRecorder(result: .detected(detectedDevice()))
        let flashes = FlashRecorder(outcomes: [
            failureOutcome("[ERR] Could not open USB device: permission denied (0xe00002c5)"),
            successOutcome(),
        ])
        let controller = makeController(
            appleGuard: pauseGuard,
            scanProbe: { _, _ in scans.next() },
            flashRunner: { url, elevate in flashes.next(imageURL: url, elevate: elevate) })

        await controller.startSession(bundledManifest: try matchingManifest(image), activeManifest: nil,
                                      prediscoveredArtifacts: artifacts(bootloaderURL: image))

        let reachedSuccess = await waitUntil { self.successValue(controller) != nil }
        XCTAssertTrue(reachedSuccess)
        guard let success = successValue(controller) else {
            XCTFail("expected .succeeded after the elevated retry, got \(controller.phase)")
            controller.endSession()
            return
        }
        XCTAssertTrue(success.usedElevation)
        XCTAssertEqual(flashes.elevateFlags, [false, true])

        controller.endSession()
    }

    func testUnprivilegedDisconnectErrorDoesNotRetryElevated() async throws {
        let image = try makeBootloaderImage()
        let mock = MockAppleDeviceManagerProcessController(
            pidsByName: ["AMPDevicesAgent": [501]])
        let pauseGuard = AppleDeviceManagerGuard(controller: mock, registerLifecycleHooks: false)
        let scans = ScanRecorder(result: .detected(detectedDevice()))
        let flashes = FlashRecorder(outcomes: [
            failureOutcome("DFU device disconnected during flash"),
        ])
        let controller = makeController(
            appleGuard: pauseGuard,
            scanProbe: { _, _ in scans.next() },
            flashRunner: { url, elevate in flashes.next(imageURL: url, elevate: elevate) })

        await controller.startSession(bundledManifest: try matchingManifest(image), activeManifest: nil,
                                      prediscoveredArtifacts: artifacts(bootloaderURL: image))

        let reachedFailure = await waitUntil { self.failureValue(controller) != nil }
        XCTAssertTrue(reachedFailure)
        guard let failure = failureValue(controller) else {
            XCTFail("expected .failed, got \(controller.phase)")
            controller.endSession()
            return
        }
        XCTAssertTrue(failure.message.contains("disconnected"))
        XCTAssertEqual(flashes.elevateFlags, [false])

        controller.endSession()
    }

    func testBusyDFUWithIOKitConfirmationFallsBackToElevatedFlash() async throws {
        let image = try makeBootloaderImage()
        let mock = MockAppleDeviceManagerProcessController(
            pidsByName: ["AMPDevicesAgent": [501]])
        let pauseGuard = AppleDeviceManagerGuard(controller: mock, registerLifecycleHooks: false)
        let attached = attachedDFUDevice()
        let scans = ScanRecorder(result: .busyOrAccessDenied(
            "Could not open USB device: exclusive access (0xe00002c5)"))
        let flashes = FlashRecorder(outcomes: [successOutcome()])
        let controller = makeController(
            appleGuard: pauseGuard,
            scanProbe: { _, _ in scans.next() },
            flashRunner: { url, elevate in flashes.next(imageURL: url, elevate: elevate) },
            monitorScanner: { attached })

        await controller.startSession(bundledManifest: try matchingManifest(image), activeManifest: nil,
                                      prediscoveredArtifacts: artifacts(bootloaderURL: image))

        let reachedSuccess = await waitUntil { self.successValue(controller) != nil }
        XCTAssertTrue(reachedSuccess)
        guard let success = successValue(controller) else {
            XCTFail("expected the busy fallback to flash, got \(controller.phase)")
            controller.endSession()
            return
        }
        XCTAssertTrue(scans.callCount >= 3)
        XCTAssertTrue(success.usedElevation)
        XCTAssertEqual(flashes.elevateFlags, [true])
        XCTAssertEqual(success.device.vendorID, attached.vendorID)
        XCTAssertEqual(success.device.productID, attached.productID)
        XCTAssertEqual(success.device.modelName, attached.name)
        XCTAssertEqual(success.device.mode, "DFU")
        XCTAssertNil(success.device.dfuState)
        XCTAssertTrue(success.device.rawOutput.contains("exclusive"))

        controller.endSession()
    }

    func testFailureAndRetryKeepsAppleDeviceManagerPausedAndRescans() async throws {
        let image = try makeBootloaderImage()
        let mock = MockAppleDeviceManagerProcessController(
            pidsByName: ["AMPDevicesAgent": [501]])
        let pauseGuard = AppleDeviceManagerGuard(controller: mock, registerLifecycleHooks: false)
        let scans = ScanRecorder(result: .detected(detectedDevice()))
        let flashes = FlashRecorder(outcomes: [
            failureOutcome("DFU device disconnected during flash"),
            successOutcome(),
        ])
        let controller = makeController(
            appleGuard: pauseGuard,
            scanProbe: { _, _ in scans.next() },
            flashRunner: { url, elevate in flashes.next(imageURL: url, elevate: elevate) })

        await controller.startSession(bundledManifest: try matchingManifest(image), activeManifest: nil,
                                      prediscoveredArtifacts: artifacts(bootloaderURL: image))

        let reachedFailure = await waitUntil { self.failureValue(controller) != nil }
        XCTAssertTrue(reachedFailure)
        XCTAssertTrue(pauseGuard.snapshot.isActive)
        XCTAssertEqual(pauseGuard.snapshot.pausedCount, 1)
        XCTAssertEqual(mock.signalCount(SIGCONT, to: 501), 0)

        controller.retry()

        let reachedSuccess = await waitUntil { self.successValue(controller) != nil }
        XCTAssertTrue(reachedSuccess)
        XCTAssertEqual(flashes.elevateFlags, [false, false])
        XCTAssertTrue(pauseGuard.snapshot.isActive)
        XCTAssertEqual(mock.signalCount(SIGCONT, to: 501), 0)

        controller.endSession()
        XCTAssertEqual(pauseGuard.snapshot, .inactive)
        XCTAssertEqual(mock.signalCount(SIGCONT, to: 501), 1)
    }

    func testCancelDuringScanningStopsLoopAndResumesAppleDeviceManager() async throws {
        let image = try makeBootloaderImage()
        let mock = MockAppleDeviceManagerProcessController(
            pidsByName: ["AMPDevicesAgent": [501]])
        let pauseGuard = AppleDeviceManagerGuard(controller: mock, registerLifecycleHooks: false)
        let scans = ScanRecorder(result: .notFound("no DFU devices found"))
        let flashes = FlashRecorder(outcomes: [successOutcome()])
        let controller = makeController(
            appleGuard: pauseGuard,
            scanProbe: { _, _ in scans.next() },
            flashRunner: { url, elevate in flashes.next(imageURL: url, elevate: elevate) })

        await controller.startSession(bundledManifest: try matchingManifest(image), activeManifest: nil,
                                      prediscoveredArtifacts: artifacts(bootloaderURL: image))

        let reachedScanning = await waitUntil { (self.scanningAttempt(controller) ?? 0) >= 2 }
        XCTAssertTrue(reachedScanning)

        controller.endSession()

        XCTAssertFalse(controller.isSessionActive)
        XCTAssertEqual(pauseGuard.snapshot, .inactive)
        XCTAssertEqual(mock.signalCount(SIGCONT, to: 501), 1)
        XCTAssertTrue(flashes.calls.isEmpty)

        await sleep(0.1)
        let callsAfterCancel = scans.callCount
        let attemptAfterCancel = scanningAttempt(controller)
        await sleep(0.1)
        XCTAssertEqual(scans.callCount, callsAfterCancel)
        XCTAssertEqual(scanningAttempt(controller), attemptAfterCancel)
    }

    func testManifestDigestMismatchBlocksDFUFlash() async throws {
        let contents = "denpod-bootloader-test-bytes"
        let image = try makeBootloaderImage(contents: contents)
        let manifest = try mismatchedBootloaderManifest(imageLength: UInt32(Data(contents.utf8).count))
        let mock = MockAppleDeviceManagerProcessController(
            pidsByName: ["AMPDevicesAgent": [501]])
        let pauseGuard = AppleDeviceManagerGuard(controller: mock, registerLifecycleHooks: false)
        let scans = ScanRecorder(result: .detected(detectedDevice()))
        let flashes = FlashRecorder(outcomes: [successOutcome()])
        let controller = makeController(
            appleGuard: pauseGuard,
            scanProbe: { _, _ in scans.next() },
            flashRunner: { url, elevate in flashes.next(imageURL: url, elevate: elevate) })

        await controller.startSession(bundledManifest: nil, activeManifest: manifest,
                                      prediscoveredArtifacts: artifacts(bootloaderURL: image))

        XCTAssertTrue(controller.manifestRefused)
        XCTAssertNotNil(controller.manifestStatus)
        XCTAssertTrue(controller.manifestStatus?.contains("Refused bootloader image") == true)
        XCTAssertEqual(controller.phase, DFUUpdateWizardPhase.scanning(attempt: 0))

        await sleep(0.1)
        XCTAssertEqual(scans.callCount, 0)
        XCTAssertTrue(flashes.calls.isEmpty)

        controller.endSession()
    }

    func testMissingDeviceVersionEvidenceBlocksScanAndFlash() async throws {
        let image = try makeBootloaderImage()
        let process = MockAppleDeviceManagerProcessController(
            pidsByName: ["AMPDevicesAgent": [509]])
        let pauseGuard = AppleDeviceManagerGuard(
            controller: process,
            registerLifecycleHooks: false)
        let scans = ScanRecorder(result: .detected(detectedDevice()))
        let flashes = FlashRecorder(outcomes: [successOutcome()])
        let controller = makeController(
            appleGuard: pauseGuard,
            scanProbe: { _, _ in scans.next() },
            flashRunner: { url, elevate in flashes.next(imageURL: url, elevate: elevate) },
            deviceProvider: { nil })

        await controller.startSession(bundledManifest: try matchingManifest(image), activeManifest: nil,
                                      prediscoveredArtifacts: artifacts(bootloaderURL: image))

        XCTAssertTrue(controller.manifestRefused)
        XCTAssertEqual(controller.manifestStatus, DFUCompatibilityRefusal.missingDevice.message)
        XCTAssertFalse(controller.applePauseSnapshot.isActive)
        XCTAssertEqual(process.signalCount(SIGSTOP, to: 509), 0)
        await sleep(0.05)
        XCTAssertEqual(scans.callCount, 0)
        XCTAssertTrue(flashes.calls.isEmpty)
        controller.endSession()
        XCTAssertEqual(process.signalCount(SIGCONT, to: 509), 0)
    }

    func testStaleFirmwareVersionEvidenceBlocksScanAndFlash() async throws {
        let image = try makeBootloaderImage()
        let pauseGuard = AppleDeviceManagerGuard(
            controller: MockAppleDeviceManagerProcessController(),
            registerLifecycleHooks: false)
        let scans = ScanRecorder(result: .detected(detectedDevice()))
        let flashes = FlashRecorder(outcomes: [successOutcome()])
        let stale = compatibleVersionDevice(
            firmware: DenPodVersion(major: 0, minor: 8, patch: 0))
        let controller = makeController(
            appleGuard: pauseGuard,
            scanProbe: { _, _ in scans.next() },
            flashRunner: { url, elevate in flashes.next(imageURL: url, elevate: elevate) },
            deviceProvider: { stale })

        await controller.startSession(bundledManifest: try matchingManifest(image), activeManifest: nil,
                                      prediscoveredArtifacts: artifacts(bootloaderURL: image))

        XCTAssertTrue(controller.manifestRefused)
        XCTAssertTrue(controller.manifestStatus?.contains("reports firmware 0.8.0") == true)
        await sleep(0.05)
        XCTAssertEqual(scans.callCount, 0)
        XCTAssertTrue(flashes.calls.isEmpty)
        controller.endSession()
    }

    func testCanDismissIsFalseOnlyWhileFlashing() async throws {
        let image = try makeBootloaderImage()
        let mock = MockAppleDeviceManagerProcessController(
            pidsByName: ["AMPDevicesAgent": [501]])
        let pauseGuard = AppleDeviceManagerGuard(controller: mock, registerLifecycleHooks: false)
        let scans = ScanRecorder(result: .detected(detectedDevice()))
        let flashes = FlashRecorder(outcomes: [successOutcome()])
        let controller = makeController(
            appleGuard: pauseGuard,
            scanProbe: { _, _ in scans.next() },
            flashRunner: { url, elevate in
                try? await Task.sleep(nanoseconds: 500_000_000)
                return flashes.next(imageURL: url, elevate: elevate)
            })

        await controller.startSession(bundledManifest: try matchingManifest(image), activeManifest: nil,
                                      prediscoveredArtifacts: artifacts(bootloaderURL: image))
        XCTAssertTrue(controller.canDismiss)

        let reachedFlashing = await waitUntil { controller.isFlashing }
        XCTAssertTrue(reachedFlashing)
        XCTAssertTrue(controller.isFlashing)
        XCTAssertFalse(controller.canDismiss)

        let reachedSuccess = await waitUntil { self.successValue(controller) != nil }
        XCTAssertTrue(reachedSuccess)
        XCTAssertFalse(controller.isFlashing)
        XCTAssertTrue(controller.canDismiss)

        controller.endSession()
    }
}
