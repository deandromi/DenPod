// DenPod companion app — the DFU bootloader wizard's state machine.
//
// Scan, hold a beat so the person sees the device was recognised, then
// flash. Apple Device Manager is paused for the whole session (and swept
// for late helpers), a manifest-mismatched image is refused before any
// scan starts, and an unprivileged flash that fails on access is retried
// elevated exactly once. Every dependency that touches hardware or a
// process is injectable, so the suites drive the whole flow with doubles.

import Foundation
import Observation
import os
import DenPodCompanion

/// A completed DFU flash, as the wizard reports it.
public struct DFUFlashSuccess: Equatable, Sendable {
    public let device: DFUDetectedDevice
    public let imageName: String
    public let usedElevation: Bool
    public let transcript: String

    public init(device: DFUDetectedDevice, imageName: String,
                usedElevation: Bool, transcript: String) {
        self.device = device
        self.imageName = imageName
        self.usedElevation = usedElevation
        self.transcript = transcript
    }
}

/// A DFU flash that was refused or failed, as the wizard reports it.
public struct DFUFlashFailure: Equatable, Sendable {
    public let message: String
    public let detail: String
    public let device: DFUDetectedDevice?

    public init(message: String, detail: String, device: DFUDetectedDevice?) {
        self.message = message
        self.detail = detail
        self.device = device
    }
}

/// Where the wizard is: scanning (with the attempt count), a device held
/// for recognition, a flash in flight, or a terminal verdict.
public enum DFUUpdateWizardPhase: Equatable, Sendable {
    case scanning(attempt: Int)
    case detected(DFUDetectedDevice)
    case flashing(DFUDetectedDevice)
    case succeeded(DFUFlashSuccess)
    case failed(DFUFlashFailure)
}

/// The process a `mks5lboot --dfuscan` run is driving, so structured
/// cancellation can terminate it at once. The OSAllocatedUnfairLock owns
/// the box exactly as the helper runner's does.
private final class DFUScanProcessBox: @unchecked Sendable {
    private struct State {
        var process: Process?
        var terminationRequested = false
    }

    private let stateLock = OSAllocatedUnfairLock(initialState: State())

    func set(_ process: Process?) {
        stateLock.withLock { $0.process = process }
    }

    func requestTermination() {
        let process = stateLock.withLock { state -> Process? in
            state.terminationRequested = true
            return state.process
        }
        if let process, process.isRunning {
            process.terminate()
        }
    }

    func takeTerminationRequest() -> Bool {
        stateLock.withLock { state in
            let requested = state.terminationRequested
            state.terminationRequested = false
            return requested
        }
    }
}

@Observable
@MainActor
public final class DFUUpdateWizardController {

    public typealias ScanProbe = @Sendable (_ imageURL: URL?, _ mks5lbootURL: URL?) async -> DFUScanProbeResult
    public typealias FlashRunner = @Sendable (_ imageURL: URL, _ elevate: Bool) async -> DenPodHelperRunner.Outcome
    public typealias DeviceMonitorScanner = @MainActor () -> AttachedDevice?
    public typealias ConnectedDeviceProvider = @MainActor () -> ConnectedDevice?

    public private(set) var phase: DFUUpdateWizardPhase = .scanning(attempt: 0)
    public private(set) var bootloaderImage: URL?
    public private(set) var bundledArtifacts: BundledReleaseArtifacts?
    public private(set) var manifestStatus: String?
    public private(set) var manifestRefused: Bool = false
    public private(set) var applePauseSnapshot: AppleDeviceManagerGuard.PauseSnapshot = .inactive
    public private(set) var lastScanDiagnostic: String?
    public private(set) var isSessionActive: Bool = false
    public private(set) var isBusyAccessingUSB: Bool = false

    public var isFlashing: Bool {
        if case .flashing = phase { return true }
        return false
    }

    public var canDismiss: Bool {
        !isFlashing
    }

    public var canChangeImage: Bool {
        switch phase {
        case .scanning, .failed:
            return true
        case .detected, .flashing, .succeeded:
            return false
        }
    }

    @ObservationIgnored private let appleGuard: AppleDeviceManagerGuard
    @ObservationIgnored private let scanIntervalNanoseconds: UInt64
    @ObservationIgnored private let detectedHoldNanoseconds: UInt64
    @ObservationIgnored private let scanProbe: ScanProbe
    @ObservationIgnored private let flashRunner: FlashRunner
    @ObservationIgnored private let monitorScanner: DeviceMonitorScanner
    @ObservationIgnored private let connectedDeviceProvider: ConnectedDeviceProvider

    private enum VersionEvidence {
        case connected(ConnectedDevice?)
        case verifiedFirstInstall
    }

    @ObservationIgnored private var versionEvidence: VersionEvidence?
    @ObservationIgnored private var ownsApplePauseLease = false
    @ObservationIgnored private var storedBundledManifest: UpdateManifest?
    @ObservationIgnored private var storedActiveManifest: UpdateManifest?
    @ObservationIgnored private var scannerTask: Task<Void, Never>?
    @ObservationIgnored private var flashTask: Task<Void, Never>?
    @ObservationIgnored private var consecutiveBusyTicks = 0

    public init(
        appleGuard: AppleDeviceManagerGuard = .shared,
        scanIntervalNanoseconds: UInt64 = 500_000_000,
        detectedHoldNanoseconds: UInt64 = 850_000_000,
        scanProbe: @escaping ScanProbe = DFUUpdateWizardController.liveScanOnce,
        flashRunner: @escaping FlashRunner = DFUUpdateWizardController.liveFlash,
        monitorScanner: @escaping DeviceMonitorScanner = { nil },
        connectedDeviceProvider: @escaping ConnectedDeviceProvider = { nil }
    ) {
        self.appleGuard = appleGuard
        self.scanIntervalNanoseconds = scanIntervalNanoseconds
        self.detectedHoldNanoseconds = detectedHoldNanoseconds
        self.scanProbe = scanProbe
        self.flashRunner = flashRunner
        self.monitorScanner = monitorScanner
        self.connectedDeviceProvider = connectedDeviceProvider
    }

    // MARK: - production probes

    /// One `mks5lboot --dfuscan` shot, for a `.ipod` image (or no image yet)
    /// with an executable tool beside the app. Any other shape is a plain
    /// IOKit-shaped "not found": the monitor fallback in the scan loop is
    /// what drives those flashes. Cancellation terminates the probe.
    public nonisolated static func liveScanOnce(imageURL: URL?, mks5lbootURL: URL?) async -> DFUScanProbeResult {
        guard imageURL == nil || imageURL?.pathExtension.lowercased() == "ipod",
              let tool = mks5lbootURL,
              FileManager.default.isExecutableFile(atPath: tool.path)
        else {
            return .notFound("Waiting for USB DFU device via IOKit")
        }

        let processBox = DFUScanProcessBox()
        return await withTaskCancellationHandler {
            await Task.detached(priority: .userInitiated) {
                Self.runDFUScan(tool: tool, processBox: processBox)
            }.value
        } onCancel: {
            processBox.requestTermination()
        }
    }

    /// Starts one `mks5lboot --dfuscan`, reads both pipes, and parses the
    /// result. Synchronous, like the helper runner's execute: reading a
    /// pipe to EOF blocks, and `DispatchGroup.wait` is not available from
    /// an asynchronous context.
    private nonisolated static func runDFUScan(tool: URL, processBox: DFUScanProcessBox) -> DFUScanProbeResult {
        let process = Process()
        process.executableURL = tool
        process.arguments = ["--dfuscan"]

        let outPipe = Pipe()
        let errPipe = Pipe()
        process.standardOutput = outPipe
        process.standardError = errPipe

        do {
            try process.run()
        } catch {
            return .notFound("Could not run \(tool.path): \(error.localizedDescription)")
        }

        processBox.set(process)
        if processBox.takeTerminationRequest(), process.isRunning {
            process.terminate()
        }
        defer { processBox.set(nil) }

        final class DataBox: @unchecked Sendable {
            var data = Data()
        }
        let outBox = DataBox()
        let errBox = DataBox()
        let group = DispatchGroup()
        group.enter()
        DispatchQueue.global(qos: .utility).async {
            outBox.data = outPipe.fileHandleForReading.readDataToEndOfFile()
            group.leave()
        }
        group.enter()
        DispatchQueue.global(qos: .utility).async {
            errBox.data = errPipe.fileHandleForReading.readDataToEndOfFile()
            group.leave()
        }
        group.wait()
        process.waitUntilExit()

        return DFUScanParser.parse(
            stdout: String(decoding: outBox.data, as: UTF8.self),
            stderr: String(decoding: errBox.data, as: UTF8.self),
            exitCode: process.terminationStatus)
    }

    /// The production flash: §7.9's helper, `dfu-flash`, elevated only when
    /// the smart-elevation decision in `handleDetected` says so.
    public nonisolated static func liveFlash(imageURL: URL, elevate: Bool) async -> DenPodHelperRunner.Outcome {
        await DenPodHelperRunner.run(["dfu-flash", imageURL.path], elevateIfNeeded: elevate)
    }

    // MARK: - session lifecycle

    /// Opens a standalone session only with a connected device's reported
    /// board and versions. The evidence is captured before DFU removes the
    /// mounted volume and is checked again immediately before flashing.
    public func startSession(bundledManifest: UpdateManifest?, activeManifest: UpdateManifest?,
                             prediscoveredArtifacts: BundledReleaseArtifacts? = nil) async {
        await beginSession(bundledManifest: bundledManifest,
                           activeManifest: activeManifest,
                           prediscoveredArtifacts: prediscoveredArtifacts,
                           versionEvidence: .connected(connectedDeviceProvider()))
    }

    /// First Install reaches DFU only after its firmware read-back and safe
    /// eject (or its validated saved checkpoint). This separate entry keeps
    /// that supported flow without weakening the standalone evidence gate.
    func startVerifiedFirstInstallSession(bundledManifest: UpdateManifest?,
                                          activeManifest: UpdateManifest?,
                                          prediscoveredArtifacts: BundledReleaseArtifacts? = nil) async {
        await beginSession(bundledManifest: bundledManifest,
                           activeManifest: activeManifest,
                           prediscoveredArtifacts: prediscoveredArtifacts,
                           versionEvidence: .verifiedFirstInstall)
    }

    /// Discovers the bundled artifacts if none were handed in, pre-selects
    /// the bundled bootloader, validates image and version evidence, pauses
    /// Apple Device Manager off the main actor, and starts scanning only
    /// when both checks pass. Idempotent while a session is active.
    private func beginSession(bundledManifest: UpdateManifest?,
                              activeManifest: UpdateManifest?,
                              prediscoveredArtifacts: BundledReleaseArtifacts?,
                              versionEvidence: VersionEvidence) async {
        guard !isSessionActive else { return }
        self.versionEvidence = versionEvidence

        storedBundledManifest = bundledManifest
        storedActiveManifest = activeManifest

        if let prediscoveredArtifacts {
            bundledArtifacts = prediscoveredArtifacts
        } else {
            bundledArtifacts = await Task.detached(priority: .userInitiated) {
                BundledReleaseArtifacts.discover()
            }.value
        }

        if bootloaderImage == nil {
            bootloaderImage = bundledArtifacts?.bootloaderURL
        }

        validateBootloaderSelection(bundledManifest: bundledManifest, activeManifest: activeManifest)

        if bootloaderImage != nil && !manifestRefused {
            let guardToAcquire = appleGuard
            applePauseSnapshot = await Task.detached(priority: .userInitiated) {
                guardToAcquire.acquirePause()
            }.value
            ownsApplePauseLease = true
            isSessionActive = true
            startScanLoop()
        } else {
            applePauseSnapshot = .inactive
            isSessionActive = true
            phase = .scanning(attempt: 0)
        }
    }

    /// The person picked a different bootloader image: store and revalidate
    /// it, and restart the scan under the new image when a session is live.
    public func selectImage(_ url: URL, bundledManifest: UpdateManifest?, activeManifest: UpdateManifest?) {
        guard canChangeImage else { return }

        storedBundledManifest = bundledManifest
        storedActiveManifest = activeManifest
        bootloaderImage = url
        validateBootloaderSelection(bundledManifest: bundledManifest, activeManifest: activeManifest)

        scannerTask?.cancel()
        scannerTask = nil

        if isSessionActive && !manifestRefused {
            phase = .scanning(attempt: 0)
            startScanLoop()
        }
    }

    /// Back to scanning after a failure. Apple Device Manager stays paused
    /// — the lease is re-swept, never released — and the image is
    /// revalidated against the manifests the session stored.
    public func retry() {
        guard !isFlashing, isSessionActive else { return }

        scannerTask?.cancel()
        scannerTask = nil
        isBusyAccessingUSB = false
        lastScanDiagnostic = nil
        consecutiveBusyTicks = 0
        phase = .scanning(attempt: 0)

        validateBootloaderSelection(bundledManifest: storedBundledManifest,
                                    activeManifest: storedActiveManifest)

        if bootloaderImage != nil && !manifestRefused {
            applePauseSnapshot = appleGuard.sweepAndPauseAdditional()
            startScanLoop()
        }
    }

    /// Closes the session and releases the pause, synchronously, so
    /// dismissing the wizard can never leak a frozen Apple Device Manager.
    /// A flash already in flight is left to finish: `canDismiss` is false
    /// while flashing, so this is the programmatic path, not the person's.
    public func endSession() {
        scannerTask?.cancel()
        scannerTask = nil

        if !isFlashing {
            flashTask?.cancel()
            flashTask = nil
        }

        if isSessionActive {
            isSessionActive = false
            if ownsApplePauseLease {
                applePauseSnapshot = appleGuard.releasePause()
            }
            ownsApplePauseLease = false
        }
    }

    // MARK: - image and version validation

    /// Holds both checks at the flashing boundary, not only in the card's
    /// button: a mismatched image or missing/incompatible version evidence
    /// is refused before scanning and again before any flash.
    private func validateBootloaderSelection(bundledManifest: UpdateManifest?,
                                             activeManifest: UpdateManifest?) {
        validateBootloaderImage(bundledManifest: bundledManifest,
                                activeManifest: activeManifest)
        guard !manifestRefused, let url = bootloaderImage else { return }

        let isBundledFile = url == bundledArtifacts?.bootloaderURL
        guard let manifest = FirmwareVerification.preferredManifest(
            bundled: bundledManifest,
            active: activeManifest,
            isBundledFile: isBundledFile) else { return }
        guard let versionEvidence else {
            manifestRefused = true
            manifestStatus = "No device version evidence is available. No bootloader will be flashed."
            return
        }

        switch versionEvidence {
        case .verifiedFirstInstall:
            break
        case let .connected(device):
            if let refusal = DFUCompatibility.refusal(for: device, release: manifest) {
                manifestRefused = true
                manifestStatus = refusal.message
            }
        }
    }

    /// The bundled file checks against the bundled manifest first; any
    /// other file prefers the active manifest. Placeholder proof, a length
    /// mismatch, or a digest mismatch is named in `manifestStatus`.
    private func validateBootloaderImage(bundledManifest: UpdateManifest?,
                                         activeManifest: UpdateManifest?) {
        manifestRefused = false
        manifestStatus = nil

        guard let url = bootloaderImage else { return }

        let isBundledFile = url == bundledArtifacts?.bootloaderURL
        guard let manifest = FirmwareVerification.preferredManifest(
            bundled: bundledManifest,
            active: activeManifest,
            isBundledFile: isBundledFile) else {
            manifestRefused = true
            manifestStatus = "No release manifest is available. No bootloader will be flashed."
            return
        }

        guard manifest.offersBootloader else {
            manifestRefused = true
            manifestStatus = "This release does not offer a hardware-tested bootloader. Do not flash it."
            return
        }

        do {
            switch try manifest.checkDownload(at: url, for: .bootloader) {
            case .verified:
                return
            case let .refused(.length(_, expected, actual)):
                manifestRefused = true
                manifestStatus = "Refused bootloader image: expected \(expected) bytes, found \(actual) bytes."
            case let .refused(.digest(_, expected, actual)):
                manifestRefused = true
                manifestStatus = "Refused bootloader image: its hash (\(actual.hex.prefix(12))…) does not match this release (\(expected.hex.prefix(12))…)."
            }
        } catch {
            manifestRefused = true
            manifestStatus = "The bootloader image could not be verified: \(error.localizedDescription)"
        }
    }

    /// Whether the scan loop's probes are the real `mks5lboot` ones: a
    /// `.ipod` image and an executable tool. Anything else is driven by
    /// the IOKit monitor fallback instead.
    private var usesMks5lbootScan: Bool {
        guard let image = bootloaderImage,
              image.pathExtension.lowercased() == "ipod",
              let tool = bundledArtifacts?.mks5lbootURL
        else { return false }
        return FileManager.default.isExecutableFile(atPath: tool.path)
    }

    // MARK: - scanning

    private func startScanLoop() {
        scannerTask?.cancel()
        scannerTask = Task { await runScanLoop() }
    }

    /// One attempt per interval: sweep for newly spawned helpers, ask the
    /// monitor, then probe. A detected device, three busy ticks against a
    /// DFU device the monitor confirms, or a DFU device the monitor sees
    /// while no `mks5lboot` scan is in use each hand off to
    /// `handleDetected` and end the loop.
    private func runScanLoop() async {
        var attempt = 0
        while !Task.isCancelled && isSessionActive {
            attempt += 1
            phase = .scanning(attempt: attempt)

            applePauseSnapshot = appleGuard.sweepAndPauseAdditional()
            let attached = monitorScanner()
            let result = await scanProbe(bootloaderImage, bundledArtifacts?.mks5lbootURL)

            if Task.isCancelled || !isSessionActive { return }

            switch result {
            case let .detected(device):
                isBusyAccessingUSB = false
                consecutiveBusyTicks = 0
                lastScanDiagnostic = device.rawOutput
                handleDetected(device, forceElevatedFlash: false)
                return

            case let .busyOrAccessDenied(detail):
                isBusyAccessingUSB = true
                lastScanDiagnostic = detail
                consecutiveBusyTicks += 1
                if let attached, attached.isDFU, consecutiveBusyTicks >= 3 {
                    let device = DFUDetectedDevice(
                        vendorID: attached.vendorID,
                        productID: attached.productID,
                        modelName: attached.name,
                        mode: "DFU",
                        dfuState: nil,
                        rawOutput: detail)
                    handleDetected(device, forceElevatedFlash: true)
                    return
                }

            case let .notFound(detail):
                isBusyAccessingUSB = false
                consecutiveBusyTicks = 0
                lastScanDiagnostic = detail
                if !usesMks5lbootScan, let attached, attached.isDFU {
                    let device = DFUDetectedDevice(
                        vendorID: attached.vendorID,
                        productID: attached.productID,
                        modelName: attached.name,
                        mode: "DFU",
                        dfuState: nil,
                        rawOutput: detail)
                    handleDetected(device, forceElevatedFlash: true)
                    return
                }
            }

            do {
                try await Task.sleep(nanoseconds: scanIntervalNanoseconds)
            } catch {
                return
            }
        }
    }

    // MARK: - detected, held, flashed

    /// Recognition beats once (`detectedHoldNanoseconds`) so the person
    /// sees the device, then the flash runs on its own task — separate
    /// from the scanner, which has already returned. Smart elevation: a
    /// `.ipod` flash first tries unprivileged and retries elevated only
    /// when the failure is a privilege/access error; a non-`.ipod` image,
    /// or a device only the monitor could confirm, flashes elevated from
    /// the start.
    private func handleDetected(_ device: DFUDetectedDevice, forceElevatedFlash: Bool) {
        guard let image = bootloaderImage else {
            phase = .failed(DFUFlashFailure(
                message: "No bootloader image is selected, so no flash was attempted.",
                detail: "No bootloader image is selected, so no flash was attempted.",
                device: device))
            return
        }
        validateBootloaderSelection(bundledManifest: storedBundledManifest,
                                    activeManifest: storedActiveManifest)
        guard !manifestRefused else {
            let refusal = manifestStatus ?? "Refused bootloader image."
            phase = .failed(DFUFlashFailure(message: refusal, detail: refusal, device: device))
            return
        }

        phase = .detected(device)

        flashTask?.cancel()
        flashTask = Task {
            do {
                try await Task.sleep(nanoseconds: detectedHoldNanoseconds)
            } catch {
                return
            }
            guard !Task.isCancelled && isSessionActive else { return }

            phase = .flashing(device)

            let isIPodImage = image.pathExtension.lowercased() == "ipod"
            var outcome: DenPodHelperRunner.Outcome
            var usedElevation: Bool
            if isIPodImage && !forceElevatedFlash {
                let first = await flashRunner(image, false)
                if first.ok {
                    outcome = first
                    usedElevation = false
                } else if DFUScanParser.isPrivilegeOrAccessError(first.displayText) {
                    outcome = await flashRunner(image, true)
                    usedElevation = true
                } else {
                    outcome = first
                    usedElevation = false
                }
            } else {
                outcome = await flashRunner(image, true)
                usedElevation = true
            }

            if outcome.ok {
                phase = .succeeded(DFUFlashSuccess(
                    device: device,
                    imageName: image.lastPathComponent,
                    usedElevation: usedElevation,
                    transcript: outcome.displayText))
            } else {
                phase = .failed(DFUFlashFailure(
                    message: outcome.displayText,
                    detail: outcome.displayText,
                    device: device))
            }
        }
    }
}
