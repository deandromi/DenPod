// DenPod companion app — the automated first-install wizard's state machine.
//
// Welcome → setup → prepare → DFU → complete. Prepare is one automatic
// pipeline owned here: claim the disk, optionally take a verified raw
// backup, unlock Service Mode write access when it is held read-only,
// partition the new device (with the verified backup's proof, or with no
// backup when the person chose to proceed without one), write the bootstrap
// files and flash the bundled firmware part, relock, and eject — then hand
// off to the DFU wizard, which flashes the bootloader. This wizard never
// runs a volume health check: first install on a stock device has no
// journal to check, and a check failure must never gate the format.
//
// Every dependency that touches hardware, a process or the filesystem is
// injectable, so the suites drive the whole flow with doubles and await it
// deterministically through `awaitPipelineForTesting()` and
// `awaitDFUWatcherForTesting()`.

import AppKit
import Foundation
import Observation
import DenPodCompanion

/// Where the first-install wizard is.
public enum FirstInstallStage: Int, CaseIterable, Equatable, Sendable {
    case welcome
    case setup
    case preparing
    case dfu
    case complete
}

/// Whether a verified raw backup is taken before the disk is partitioned.
public enum FirstInstallBackupChoice: Equatable, Sendable {
    case withoutBackup
    case verifiedBackup(destinationURL: URL?)
}

/// The disk the wizard will prepare, as one value: the BSD name, the whole
/// disk's size, the USB identity behind it when the bus gave one, and the
/// Service Mode / DFU / shrouded-LUN facts the prepare gate refuses on.
public struct FirstInstallTarget: Equatable, Sendable {
    public var bsdDisk: String
    public var deviceName: String
    public var totalBytes: UInt64
    public var usbVendorID: UInt16?
    public var usbProductID: UInt16?
    public var usbProductName: String?
    public var usbSerial: String?
    public var isServiceMode: Bool
    public var isDFU: Bool
    public var isShroudedSyncLUN: Bool
    public var wholeDiskLayoutKnown: Bool
    public var isManualSelection: Bool

    public init(bsdDisk: String = "",
                deviceName: String = "",
                totalBytes: UInt64 = 0,
                usbVendorID: UInt16? = nil,
                usbProductID: UInt16? = nil,
                usbProductName: String? = nil,
                usbSerial: String? = nil,
                isServiceMode: Bool = false,
                isDFU: Bool = false,
                isShroudedSyncLUN: Bool = false,
                wholeDiskLayoutKnown: Bool = false,
                isManualSelection: Bool = false) {
        self.bsdDisk = bsdDisk
        self.deviceName = deviceName
        self.totalBytes = totalBytes
        self.usbVendorID = usbVendorID
        self.usbProductID = usbProductID
        self.usbProductName = usbProductName
        self.usbSerial = usbSerial
        self.isServiceMode = isServiceMode
        self.isDFU = isDFU
        self.isShroudedSyncLUN = isShroudedSyncLUN
        self.wholeDiskLayoutKnown = wholeDiskLayoutKnown
        self.isManualSelection = isManualSelection
    }

    /// The single app-side raw-write decision for this target. Unknown layout
    /// is a refusal, not permission to aim physical offsets at a disk.
    public var rawWriteRefusalMessage: String? {
        if isShroudedSyncLUN { return RawDiskSafety.shroudedLUNRefusalMessage }
        return RawDiskSafety.refusalMessage(for: RawDiskFacts(
            usbProductName: usbProductName,
            usbVendorID: usbVendorID,
            usbProductID: usbProductID,
            wholeDiskLayoutKnown: wholeDiskLayoutKnown))
    }

    public var isRawWriteRefused: Bool {
        rawWriteRefusalMessage != nil
    }
}

/// One step of the prepare pipeline, in the only order it runs.
public enum FirstInstallPrepareSubstep: Equatable, Sendable {
    case claiming
    case backingUp(fraction: Double?, bytesWritten: UInt64, totalBytes: UInt64?)
    case awaitingServiceUnlock(attempt: Int)
    case partitioning
    case writingBootstrapAndFirmware
    case ejecting
    case ejected
}

/// A raw-image backup the helper proved with its own SHA-256.
public struct FirstInstallBackupSummary: Equatable, Sendable {
    public let path: String
    public let bytes: UInt64
    public let sha256: String

    public init(path: String, bytes: UInt64, sha256: String) {
        self.path = path
        self.bytes = bytes
        self.sha256 = sha256
    }
}

/// A completed prepare run, as the wizard reports it before the DFU step.
public struct FirstInstallPrepareSummary: Equatable, Sendable {
    public let bsdDisk: String
    public let volumeName: String
    public let backup: FirstInstallBackupSummary?
    public let bootstrapWritten: Bool
    public let firmwareFlashed: Bool
    public let firmwareImageName: String?
    public let firmwareReadBackProof: String?
    public let ejected: Bool
    public let transcript: String

    public init(bsdDisk: String, volumeName: String,
                backup: FirstInstallBackupSummary?,
                bootstrapWritten: Bool, firmwareFlashed: Bool,
                firmwareImageName: String?, firmwareReadBackProof: String?,
                ejected: Bool, transcript: String) {
        self.bsdDisk = bsdDisk
        self.volumeName = volumeName
        self.backup = backup
        self.bootstrapWritten = bootstrapWritten
        self.firmwareFlashed = firmwareFlashed
        self.firmwareImageName = firmwareImageName
        self.firmwareReadBackProof = firmwareReadBackProof
        self.ejected = ejected
        self.transcript = transcript
    }
}

/// A refused or failed prepare run, as the wizard reports it.
public struct FirstInstallFailure: Equatable, Sendable {
    public let stage: FirstInstallStage
    public let stepTitle: String
    public let message: String
    public let detail: String

    public init(stage: FirstInstallStage, stepTitle: String,
                message: String, detail: String) {
        self.stage = stage
        self.stepTitle = stepTitle
        self.message = message
        self.detail = detail
    }
}

/// Resumes a phase wait exactly once: whichever of the observation change
/// or the fallback sleep finishes first.
final class DFUPhaseWaitBox: @unchecked Sendable {
    let lock = NSLock()
    var continuation: CheckedContinuation<Void, Never>?

    init(_ continuation: CheckedContinuation<Void, Never>) {
        self.continuation = continuation
    }

    func resumeOnce() {
        lock.lock()
        let continuation = self.continuation
        self.continuation = nil
        lock.unlock()
        continuation?.resume()
    }
}

@Observable
@MainActor
public final class FirstInstallWizardController {

    public typealias TargetResolver = @Sendable () async -> FirstInstallTarget?
    public typealias DiskSizeProvider = @Sendable (String) async -> UInt64?
    public typealias FreeSpaceProvider = @Sendable (URL) -> UInt64?
    public typealias FileSizeProvider = @Sendable (URL) -> UInt64?
    public typealias WholeDiskChecker = @Sendable (String) -> Bool
    public typealias HelperRunner = @Sendable ([String], Bool, TimeInterval?) async -> DenPodHelperRunner.Outcome
    public typealias ServiceModeStateProvider = @MainActor () -> (isServiceMode: Bool, isReadOnly: Bool)
    public typealias UnlockRequester = @MainActor () async -> ServiceUnlockOutcome
    public typealias RelockRequester = @MainActor () async -> Void
    public typealias BootstrapWriter = @Sendable (_ disk: String, _ volumeName: String, _ boardID: UInt32?, _ version: String?, _ bootloader: String?) async -> Result<Void, Error>
    public typealias ArtifactsProvider = @Sendable () async -> BundledReleaseArtifacts
    public typealias FirmwareVerifier = @Sendable (_ partURL: URL, _ manifest: UpdateManifest) -> String?
    public typealias WorkspaceEjectFallback = @MainActor (_ disk: String, _ volumeName: String) async -> Bool

    /// The Service Mode unlock attempt backstop before the pipeline gives
    /// up — the same bound the repair wizard asks with. The 10-second
    /// confirmation window governs first at the retry delay; this cap only
    /// stops a misconfigured zero delay from spinning.
    static let maxUnlockAttempts = 40

    public internal(set) var stage: FirstInstallStage = .welcome
    public internal(set) var target: FirstInstallTarget?
    public internal(set) var isResolvingTarget: Bool = false
    public var volumeName: String = "DenPod"
    public var understandsLoss: Bool = false
    public var backupChoice: FirstInstallBackupChoice = .withoutBackup
    public internal(set) var backupDestinationURL: URL?
    public internal(set) var targetDiskBytes: UInt64?
    public internal(set) var destinationFreeBytes: UInt64?
    public internal(set) var verifiedBackup: FirstInstallBackupSummary?
    public internal(set) var prepareSubstep: FirstInstallPrepareSubstep?
    public internal(set) var prepareSummary: FirstInstallPrepareSummary?
    public internal(set) var failure: FirstInstallFailure?
    public internal(set) var transcriptLines: [String] = []
    public internal(set) var discoveredArtifacts: BundledReleaseArtifacts?
    public let dfuController: DFUUpdateWizardController

    @ObservationIgnored let targetResolver: TargetResolver
    @ObservationIgnored let diskSizeProvider: DiskSizeProvider
    @ObservationIgnored let freeSpaceProvider: FreeSpaceProvider
    @ObservationIgnored let fileSizeProvider: FileSizeProvider
    @ObservationIgnored let wholeDiskChecker: WholeDiskChecker
    @ObservationIgnored let helperRunner: HelperRunner
    @ObservationIgnored let serviceModeStateProvider: ServiceModeStateProvider
    @ObservationIgnored let unlockRequester: UnlockRequester
    @ObservationIgnored let relockRequester: RelockRequester
    @ObservationIgnored let bootstrapWriter: BootstrapWriter
    @ObservationIgnored let artifactsProvider: ArtifactsProvider
    @ObservationIgnored let firmwareVerifier: FirmwareVerifier
    @ObservationIgnored let workspaceEjectFallback: WorkspaceEjectFallback
    @ObservationIgnored let unlockRetryDelayNanoseconds: UInt64
    /// The existing 10-second confirmation window a Centre hold gets. The
    /// bootloader's confirm is nonblocking — it samples the physical hold
    /// and refuses immediately with DATA_PROTECT until Centre has been held
    /// continuously for its confirm interval — so this window, not a
    /// device-side wait, is what the retry loop may spend.
    @ObservationIgnored let unlockConfirmationWindowNanoseconds: UInt64
    @ObservationIgnored let backupPollIntervalNanoseconds: UInt64
    @ObservationIgnored let postEjectHoldNanoseconds: UInt64
    @ObservationIgnored let dfuSuccessHoldNanoseconds: UInt64

    @ObservationIgnored var storedBundledManifest: UpdateManifest?
    @ObservationIgnored var storedActiveManifest: UpdateManifest?
    @ObservationIgnored var pipelineTask: Task<Void, Never>?
    @ObservationIgnored var resolveTask: Task<Void, Never>?
    @ObservationIgnored var resolveGeneration: UInt64 = 0
    @ObservationIgnored var dfuWatcherTask: Task<Void, Never>?
    @ObservationIgnored var dfuWatcherGeneration: UInt64 = 0
    @ObservationIgnored var dfuWatcherIsArmed = false
    enum PreparedStep: Codable {
        case none, partitioned, bootstrapped, installed(String), ejected
    }
    struct Checkpoint: Codable {
        let serial, volume, firmware, bootloader: String
        let date: Date
        let step: PreparedStep
    }
    static let recoveryKey = "denpod.firstInstall.recovery.v1"
    @ObservationIgnored let recoveryDefaults: UserDefaults?
    @ObservationIgnored let validateResumeVolume: @Sendable (String, String, UInt32) -> Bool
    @ObservationIgnored var resumedFromDisk = false
    var checkpoint: Checkpoint?
    @ObservationIgnored var preparedStep: PreparedStep = .none

    var release: UpdateManifest? {
        FirmwareVerification.preferredManifest(bundled: storedBundledManifest,
            active: storedActiveManifest, isBundledFile: true)
    }

    func remember(_ step: PreparedStep, for device: FirstInstallTarget,
                          volume: String, manifest: UpdateManifest) {
        preparedStep = step
        guard let recoveryDefaults, let serial = device.usbSerial,
              !serial.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty,
              !device.isManualSelection else { return }
        let record = Checkpoint(serial: serial, volume: volume,
            firmware: manifest.imageSHA256(for: .firmware).hex,
            bootloader: manifest.imageSHA256(for: .bootloader).hex,
            date: Date(), step: step)
        guard let data = try? JSONEncoder().encode(record) else { return }
        recoveryDefaults.set(data, forKey: Self.recoveryKey)
        checkpoint = record
    }

    public var recoveryBlock: String? {
        guard let checkpoint, stage == .setup else { return nil }
        guard (0...86400).contains(Date().timeIntervalSince(checkpoint.date)),
              VolumeNameValidator.isValid(checkpoint.volume) else {
            return "This saved step is invalid or older than 24 hours. Review the disk before starting over."
        }
        guard let release, checkpoint.firmware == release.imageSHA256(for: .firmware).hex,
              checkpoint.bootloader == release.imageSHA256(for: .bootloader).hex else {
            return "Reopen the same DenPod build to continue. The installation files have changed or are unavailable."
        }
        return nil
    }

    public var resumeDescription: String? {
        guard let checkpoint, stage == .setup else { return nil }
        if let recoveryBlock { return recoveryBlock }
        switch checkpoint.step {
        case .none: return nil
        case .partitioned: return "Finish preparing “\(checkpoint.volume)” without formatting again."
        case .bootstrapped: return "Install the firmware on “\(checkpoint.volume)” without formatting again."
        case .installed: return "Firmware was verified. Resume at safe eject."
        case .ejected: return "Preparation finished. Connect only the prepared iPod to continue with DFU."
        }
    }

    public var canResume: Bool {
        guard recoveryBlock == nil, resumeDescription != nil, let checkpoint, !isResolvingTarget else { return false }
        if case .ejected = checkpoint.step {
            return target == nil || target?.usbSerial == checkpoint.serial
        }
        guard let target else { return false }
        return !target.isManualSelection && !target.isDFU && !target.bsdDisk.isEmpty
            && target.usbSerial == checkpoint.serial && target.wholeDiskLayoutKnown
            && !InstallWizardModel.isSystemDisk(target.bsdDisk) && !Self.isTargetRawWriteRefused(target)
    }

    public func discardRecovery() {
        guard stage == .setup, !isWorking else { return }
        checkpoint = nil
        resumedFromDisk = false
        recoveryDefaults?.removeObject(forKey: Self.recoveryKey)
        understandsLoss = false
        preparedStep = .none
    }

    public func resumePreparation() {
        guard canResume, let checkpoint else { return }
        if case .ejected = checkpoint.step {
            enterDFUStage()
            return
        }
        guard let target else { return }
        // Never restore permission to format. Only an explicit Resume can
        // enter this path, after partitioning has already succeeded.
        volumeName = checkpoint.volume
        resumedFromDisk = true
        preparedStep = checkpoint.step
        launchPreparation(target, volume: checkpoint.volume)
    }

    /// Set when the current pipeline unlocked Service Mode and has not
    /// relocked it yet, so the relock runs exactly once whether the
    /// pipeline finishes or fails after the unlock.
    @ObservationIgnored var pipelineNeedsRelock = false

    public init(
        recoveryDefaults: UserDefaults? = nil,
        validateResumeVolume: @escaping @Sendable (String, String, UInt32) -> Bool = { disk, name, board in
            let root = URL(fileURLWithPath: "/Volumes/\(name)", isDirectory: true)
            return FirstInstallWizardController.isMountedVolume(root, on: disk)
                && DeviceBootstrap.readDeviceJSON(at: root)?.effectiveBoardID == board
                && FileManager.default.isReadableFile(atPath: DeviceBootstrap.indexURL(at: root).path)
        },
        dfuController: DFUUpdateWizardController = DFUUpdateWizardController(),
        targetResolver: @escaping TargetResolver = { nil },
        diskSizeProvider: @escaping DiskSizeProvider = { _ in nil },
        freeSpaceProvider: @escaping FreeSpaceProvider = { url in
            let attrs = try? FileManager.default.attributesOfFileSystem(forPath: url.path)
            return (attrs?[.systemFreeSize] as? NSNumber)?.uint64Value
        },
        fileSizeProvider: @escaping FileSizeProvider = { url in
            let attrs = try? FileManager.default.attributesOfItem(atPath: url.path)
            return (attrs?[.size] as? NSNumber)?.uint64Value
        },
        wholeDiskChecker: @escaping WholeDiskChecker = FirstInstallWizardController.liveWholeDiskChecker(),
        helperRunner: @escaping HelperRunner = { arguments, elevate, timeout in
            await DenPodHelperRunner.run(arguments, elevateIfNeeded: elevate,
                                          timeoutSeconds: timeout)
        },
        serviceModeStateProvider: @escaping ServiceModeStateProvider = {
            (isServiceMode: false, isReadOnly: false)
        },
        unlockRequester: @escaping UnlockRequester = {
            ServiceUnlockOutcome.failed("Service Mode unlock is not available.")
        },
        relockRequester: @escaping RelockRequester = {},
        bootstrapWriter: @escaping BootstrapWriter = FirstInstallWizardController.liveBootstrapWriter(),
        artifactsProvider: @escaping ArtifactsProvider = {
            BundledReleaseArtifacts.discover()
        },
        firmwareVerifier: @escaping FirmwareVerifier = FirstInstallWizardController.liveFirmwareVerifier(),
        workspaceEjectFallback: @escaping WorkspaceEjectFallback = { disk, volumeName in
            let url = URL(fileURLWithPath: "/Volumes/\(volumeName)", isDirectory: true)
            guard FirstInstallWizardController.isMountedVolume(url, on: disk) else { return false }
            return (try? NSWorkspace.shared.unmountAndEjectDevice(at: url)) != nil
        },
        unlockRetryDelayNanoseconds: UInt64 = 250_000_000,
        unlockConfirmationWindowNanoseconds: UInt64 = 10_000_000_000,
        backupPollIntervalNanoseconds: UInt64 = 400_000_000,
        postEjectHoldNanoseconds: UInt64 = 950_000_000,
        dfuSuccessHoldNanoseconds: UInt64 = 900_000_000
    ) {
        self.validateResumeVolume = validateResumeVolume
        self.recoveryDefaults = recoveryDefaults
        if let data = recoveryDefaults?.data(forKey: Self.recoveryKey) {
            checkpoint = try? JSONDecoder().decode(Checkpoint.self, from: data)
        }
        self.dfuController = dfuController
        self.targetResolver = targetResolver
        self.diskSizeProvider = diskSizeProvider
        self.freeSpaceProvider = freeSpaceProvider
        self.fileSizeProvider = fileSizeProvider
        self.wholeDiskChecker = wholeDiskChecker
        self.helperRunner = helperRunner
        self.serviceModeStateProvider = serviceModeStateProvider
        self.unlockRequester = unlockRequester
        self.relockRequester = relockRequester
        self.bootstrapWriter = bootstrapWriter
        self.artifactsProvider = artifactsProvider
        self.firmwareVerifier = firmwareVerifier
        self.workspaceEjectFallback = workspaceEjectFallback
        self.unlockRetryDelayNanoseconds = unlockRetryDelayNanoseconds
        self.unlockConfirmationWindowNanoseconds = unlockConfirmationWindowNanoseconds
        self.backupPollIntervalNanoseconds = backupPollIntervalNanoseconds
        self.postEjectHoldNanoseconds = postEjectHoldNanoseconds
        self.dfuSuccessHoldNanoseconds = dfuSuccessHoldNanoseconds
    }

    // MARK: - computed gates

    public var isVolumeNameValid: Bool {
        VolumeNameValidator.isValid(volumeName)
    }

    /// A verified backup wants the whole disk plus 64 MiB of headroom at
    /// the destination.
    public var insufficientFreeSpace: Bool {
        guard verifiedBackup == nil, case .verifiedBackup = backupChoice,
              let free = destinationFreeBytes,
              let required = targetDiskBytes, required > 0 else {
            return false
        }
        return free < required || free - required < 64 * 1024 * 1024
    }

    public var backupDestinationMissing: Bool {
        guard case let .verifiedBackup(destinationURL) = backupChoice else { return false }
        return (destinationURL ?? backupDestinationURL) == nil
    }

    public var isWorking: Bool {
        if dfuController.isFlashing { return true }
        return stage == .preparing && failure == nil
    }

    public var canDismiss: Bool {
        !isWorking
    }

    public var canStartPrepare: Bool {
        guard resumeDescription == nil, !isResolvingTarget, let target, !target.bsdDisk.isEmpty, !target.isDFU,
              !Self.isTargetRawWriteRefused(target),
              !InstallWizardModel.isSystemDisk(target.bsdDisk),
              isVolumeNameValid, understandsLoss,
              !backupDestinationMissing, !insufficientFreeSpace else {
            return false
        }
        return stage == .setup || (stage == .preparing && failure != nil)
    }
}
