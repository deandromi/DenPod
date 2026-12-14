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
private final class DFUPhaseWaitBox: @unchecked Sendable {
    private let lock = NSLock()
    private var continuation: CheckedContinuation<Void, Never>?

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
    public typealias BootstrapWriter = @Sendable (_ volumeName: String, _ boardID: UInt32?, _ version: String?, _ bootloader: String?) async -> Result<Void, Error>
    public typealias ArtifactsProvider = @Sendable () async -> BundledReleaseArtifacts
    public typealias FirmwareVerifier = @Sendable (_ partURL: URL, _ manifest: UpdateManifest) -> String?
    public typealias WorkspaceEjectFallback = @MainActor (_ volumeName: String) async -> Bool

    /// The Service Mode unlock attempts before the pipeline gives up — the
    /// same bound the repair wizard asks with.
    private static let maxUnlockAttempts = 6

    public private(set) var stage: FirstInstallStage = .welcome
    public private(set) var target: FirstInstallTarget?
    public private(set) var isResolvingTarget: Bool = false
    public var volumeName: String = "DenPod"
    public var understandsLoss: Bool = false
    public var backupChoice: FirstInstallBackupChoice = .withoutBackup
    public private(set) var backupDestinationURL: URL?
    public private(set) var targetDiskBytes: UInt64?
    public private(set) var destinationFreeBytes: UInt64?
    public private(set) var verifiedBackup: FirstInstallBackupSummary?
    public private(set) var prepareSubstep: FirstInstallPrepareSubstep?
    public private(set) var prepareSummary: FirstInstallPrepareSummary?
    public private(set) var failure: FirstInstallFailure?
    public private(set) var transcriptLines: [String] = []
    public private(set) var discoveredArtifacts: BundledReleaseArtifacts?
    public let dfuController: DFUUpdateWizardController

    @ObservationIgnored private let targetResolver: TargetResolver
    @ObservationIgnored private let diskSizeProvider: DiskSizeProvider
    @ObservationIgnored private let freeSpaceProvider: FreeSpaceProvider
    @ObservationIgnored private let fileSizeProvider: FileSizeProvider
    @ObservationIgnored private let wholeDiskChecker: WholeDiskChecker
    @ObservationIgnored private let helperRunner: HelperRunner
    @ObservationIgnored private let serviceModeStateProvider: ServiceModeStateProvider
    @ObservationIgnored private let unlockRequester: UnlockRequester
    @ObservationIgnored private let relockRequester: RelockRequester
    @ObservationIgnored private let bootstrapWriter: BootstrapWriter
    @ObservationIgnored private let artifactsProvider: ArtifactsProvider
    @ObservationIgnored private let firmwareVerifier: FirmwareVerifier
    @ObservationIgnored private let workspaceEjectFallback: WorkspaceEjectFallback
    @ObservationIgnored private let unlockRetryDelayNanoseconds: UInt64
    @ObservationIgnored private let backupPollIntervalNanoseconds: UInt64
    @ObservationIgnored private let postEjectHoldNanoseconds: UInt64
    @ObservationIgnored private let dfuSuccessHoldNanoseconds: UInt64

    @ObservationIgnored private var storedBundledManifest: UpdateManifest?
    @ObservationIgnored private var storedActiveManifest: UpdateManifest?
    @ObservationIgnored private var pipelineTask: Task<Void, Never>?
    @ObservationIgnored private var resolveTask: Task<Void, Never>?
    @ObservationIgnored private var resolveGeneration: UInt64 = 0
    @ObservationIgnored private var dfuWatcherTask: Task<Void, Never>?
    @ObservationIgnored private var dfuWatcherGeneration: UInt64 = 0
    @ObservationIgnored private var dfuWatcherIsArmed = false
    /// Set when the current pipeline unlocked Service Mode and has not
    /// relocked it yet, so the relock runs exactly once whether the
    /// pipeline finishes or fails after the unlock.
    @ObservationIgnored private var pipelineNeedsRelock = false

    public init(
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
        workspaceEjectFallback: @escaping WorkspaceEjectFallback = { volumeName in
            let url = URL(fileURLWithPath: "/Volumes/\(volumeName)", isDirectory: true)
            return (try? NSWorkspace.shared.unmountAndEjectDevice(at: url)) != nil
        },
        unlockRetryDelayNanoseconds: UInt64 = 600_000_000,
        backupPollIntervalNanoseconds: UInt64 = 400_000_000,
        postEjectHoldNanoseconds: UInt64 = 950_000_000,
        dfuSuccessHoldNanoseconds: UInt64 = 900_000_000
    ) {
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
        guard case .verifiedBackup = backupChoice,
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
        guard let target, !target.bsdDisk.isEmpty, !target.isDFU,
              !Self.isTargetShrouded(target),
              !InstallWizardModel.isSystemDisk(target.bsdDisk),
              isVolumeNameValid, understandsLoss,
              !backupDestinationMissing, !insufficientFreeSpace else {
            return false
        }
        return stage == .setup || (stage == .preparing && failure != nil)
    }

    // MARK: - navigation

    /// Leaves the welcome step for setup: stores the manifests the later
    /// steps verify against, resolves the target, and discovers the
    /// bundled artifacts once.
    public func beginSetup(bundledManifest: UpdateManifest? = nil,
                           activeManifest: UpdateManifest? = nil) async {
        if let bundledManifest { storedBundledManifest = bundledManifest }
        if let activeManifest { storedActiveManifest = activeManifest }
        if stage == .welcome { stage = .setup }
        await refreshTarget()
        discoveredArtifacts = await artifactsProvider()
    }

    /// Resolves the target once, single-flight by generation: each call
    /// supersedes the last, so a slow earlier resolve can never overwrite
    /// a fresher result. A verified backup survives only while the
    /// target's identity does. Skipped while a prepare is running (with
    /// no failure yet), in the DFU step, and once complete.
    public func refreshTarget() async {
        if stage == .dfu || stage == .complete { return }
        if stage == .preparing && failure == nil { return }

        resolveGeneration &+= 1
        let generation = resolveGeneration
        isResolvingTarget = true
        let task = Task { @MainActor [weak self] in
            guard let self else { return }
            let resolved = await targetResolver()
            guard generation == resolveGeneration else { return }
            guard let resolved else {
                target = nil
                targetDiskBytes = nil
                verifiedBackup = nil
                isResolvingTarget = false
                return
            }
            if let current = target,
               Self.targetKey(current) != Self.targetKey(resolved) {
                verifiedBackup = nil
            }
            target = resolved
            if let size = await diskSizeProvider(resolved.bsdDisk) {
                guard generation == resolveGeneration else { return }
                targetDiskBytes = size
            } else if resolved.totalBytes > 0 {
                targetDiskBytes = resolved.totalBytes
            } else {
                targetDiskBytes = nil
            }
            if let destination = backupDestinationURL {
                destinationFreeBytes = probeFreeSpace(at: destination)
            }
            isResolvingTarget = false
        }
        resolveTask = task
        await task.value
        if generation == resolveGeneration {
            isResolvingTarget = false
        }
    }

    /// Names a whole disk directly, for a device the resolver could not
    /// name. The startup disk is refused by name and the previous target
    /// stands; anything else replaces the target cleanly — no stale USB
    /// identity from the device it supersedes, and no verified backup
    /// (that backup was of a different disk).
    public func selectManualDisk(_ bsdDisk: String) async {
        let trimmed = bsdDisk.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty,
              let whole = InstallWizardModel.wholeDiskIdentifier(trimmed),
              !InstallWizardModel.isSystemDisk(whole) else {
            return
        }
        resolveGeneration &+= 1
        isResolvingTarget = false
        let size = await diskSizeProvider(whole)
        // The checker probes the disk synchronously; keep that off the
        // main actor, as the live target resolver does.
        let checker = wholeDiskChecker
        let wholeKnown = await Task.detached { checker(whole) }.value
        let assessment = RawDiskSafety.assess(
            RawDiskFacts(wholeDiskLayoutKnown: wholeKnown))
        target = FirstInstallTarget(
            bsdDisk: whole,
            deviceName: whole,
            totalBytes: size ?? 0,
            isShroudedSyncLUN: assessment == .shroudedSyncLUN,
            wholeDiskLayoutKnown: wholeKnown,
            isManualSelection: true)
        targetDiskBytes = size
        verifiedBackup = nil
    }

    /// Chooses whether the prepare takes a verified raw backup first.
    public func selectBackupChoice(_ choice: FirstInstallBackupChoice) {
        backupChoice = choice
        if case let .verifiedBackup(destinationURL) = choice {
            if verifiedBackup?.path != destinationURL?.path {
                verifiedBackup = nil
            }
            backupDestinationURL = destinationURL
            if let destinationURL {
                destinationFreeBytes = probeFreeSpace(at: destinationURL)
            } else {
                destinationFreeBytes = nil
            }
        }
    }

    /// Chooses the backup destination (which selects the verified-backup
    /// path), probes its free space, and clears a verified backup only
    /// when the new path is not the file that backup already proved.
    public func setBackupDestination(_ url: URL) {
        if verifiedBackup?.path != url.path {
            verifiedBackup = nil
        }
        backupDestinationURL = url
        backupChoice = .verifiedBackup(destinationURL: url)
        destinationFreeBytes = probeFreeSpace(at: url)
    }

    /// Skips prepare entirely and starts the DFU session — for a device
    /// that needs only its bootloader flashed.
    public func skipToDFU() {
        enterDFUStage()
    }

    /// Back to setup, when nothing is working: ends a live DFU session
    /// and clears the failure and prepare substep.
    public func backToSetup() {
        guard canDismiss else { return }
        if dfuController.isSessionActive {
            dfuController.endSession()
        }
        dfuWatcherTask?.cancel()
        dfuWatcherGeneration &+= 1
        dfuWatcherIsArmed = false
        failure = nil
        prepareSubstep = nil
        stage = .setup
    }

    // MARK: - the prepare pipeline

    /// Starts the one automatic prepare pipeline. Manifests handed in
    /// here replace the stored ones; nil arguments keep what
    /// `beginSetup` stored. A gate that is simply unmet yet (no target,
    /// volume name not valid, loss not understood, backup destination
    /// missing, destination too full) starts nothing; an illegal target
    /// (DFU, the shrouded sync LUN, or the startup disk) also records
    /// why, so the setup step can say so instead of doing nothing
    /// silently.
    public func startPrepare(bundledManifest: UpdateManifest? = nil,
                             activeManifest: UpdateManifest? = nil) {
        if let bundledManifest { storedBundledManifest = bundledManifest }
        if let activeManifest { storedActiveManifest = activeManifest }

        guard canStartPrepare, let currentTarget = target else {
            if let currentTarget = target,
               currentTarget.isDFU || Self.isTargetShrouded(currentTarget)
                   || InstallWizardModel.isSystemDisk(currentTarget.bsdDisk)
                   || currentTarget.bsdDisk.isEmpty {
                let message = Self.illegalTargetMessage(currentTarget)
                failure = FirstInstallFailure(stage: stage,
                                              stepTitle: "Prepare New Device",
                                              message: message, detail: message)
            }
            return
        }

        let volumeNameAtStart = volumeName
        pipelineTask?.cancel()
        pipelineNeedsRelock = false
        failure = nil
        prepareSummary = nil
        transcriptLines = []
        prepareSubstep = nil
        stage = .preparing
        pipelineTask = Task {
            await runPipeline(target: currentTarget, volumeName: volumeNameAtStart)
        }
    }

    private func runPipeline(target currentTarget: FirstInstallTarget,
                             volumeName: String) async {
        let disk = currentTarget.bsdDisk
        var bootstrapWritten = false
        var firmwareFlashed = false
        var firmwareImageName: String?
        var firmwareReadBackProof: String?

        // 1. Claim: unmount so nothing else writes under the prepare.
        prepareSubstep = .claiming
        let claim = await helperRunner(["unmount", disk], false, 45)
        appendTranscript(claim.displayText)
        if Task.isCancelled { return }
        guard claim.ok else {
            await failPrepare(stepTitle: "Claim Disk", message: claim.displayText)
            return
        }

        // 2. Verified raw backup, only when asked for one and none is
        // verified yet — a retry after a later failure reuses the backup
        // this run already proved.
        if case let .verifiedBackup(choiceURL) = backupChoice,
           verifiedBackup == nil {
            guard let destination = choiceURL ?? backupDestinationURL else {
                let message = "Choose where to save the verified raw backup."
                appendTranscript(message)
                await failPrepare(stepTitle: "Verified Raw Backup", message: message)
                return
            }
            if let probed = probeFreeSpace(at: destination) {
                destinationFreeBytes = probed
            }
            if insufficientFreeSpace {
                let message = "Not enough free space at the backup destination "
                    + "for a verified raw backup of the whole disk."
                appendTranscript(message)
                await failPrepare(stepTitle: "Verified Raw Backup", message: message)
                return
            }
            prepareSubstep = .backingUp(
                fraction: targetDiskBytes.map { _ in 0.0 },
                bytesWritten: 0, totalBytes: targetDiskBytes)
            let progressTask = Task { @MainActor [weak self] in
                guard let self else { return }
                while !Task.isCancelled {
                    try? await Task.sleep(nanoseconds: backupPollIntervalNanoseconds)
                    if Task.isCancelled { return }
                    let written = fileSizeProvider(destination) ?? 0
                    let total = targetDiskBytes
                    let fraction: Double? = total.flatMap { sum in
                        sum > 0
                            ? min(1.0, max(0.0, Double(written) / Double(sum)))
                            : nil
                    }
                    prepareSubstep = .backingUp(fraction: fraction,
                                                bytesWritten: written,
                                                totalBytes: total)
                }
            }
            let backupOutcome = await helperRunner(
                ["raw-image", disk, destination.path], true, 3600)
            progressTask.cancel()
            appendTranscript(backupOutcome.displayText)
            if Task.isCancelled { return }
            guard backupOutcome.ok else {
                await failPrepare(stepTitle: "Verified Raw Backup",
                                  message: backupOutcome.displayText)
                return
            }
            guard let parsed = RepairWizardController.parseRawImageResult(
                stdout: backupOutcome.stdout,
                destinationPath: destination.path) else {
                let message = "The backup finished without a verified SHA-256 proof."
                appendTranscript(message)
                await failPrepare(stepTitle: "Verified Raw Backup", message: message)
                return
            }
            verifiedBackup = FirstInstallBackupSummary(
                path: parsed.path, bytes: parsed.bytes, sha256: parsed.sha256)
        }

        // 3. Service Mode held read-only must be unlocked by a Centre hold
        // before anything writes; ask a bounded number of times.
        let serviceState = serviceModeStateProvider()
        if serviceState.isServiceMode && serviceState.isReadOnly {
            var didUnlockServiceMode = false
            for attempt in 1...Self.maxUnlockAttempts {
                if Task.isCancelled { return }
                prepareSubstep = .awaitingServiceUnlock(attempt: attempt)
                let unlock = await unlockRequester()
                if Task.isCancelled { return }
                if unlock == .unlocked || !serviceModeStateProvider().isReadOnly {
                    didUnlockServiceMode = true
                    pipelineNeedsRelock = true
                    appendTranscript("Service Mode unlocked on attempt \(attempt).")
                    break
                }
                if case let .failed(message) = unlock {
                    appendTranscript("Service Mode unlock error: \(message)")
                    if message.localizedCaseInsensitiveContains("cancel") {
                        await failPrepare(stepTitle: "Service Mode Unlock",
                                          message: message)
                        return
                    }
                } else {
                    appendTranscript(
                        "Waiting for Centre hold on DenPod (attempt \(attempt)/\(Self.maxUnlockAttempts))…")
                }
                if attempt < Self.maxUnlockAttempts {
                    try? await Task.sleep(nanoseconds: unlockRetryDelayNanoseconds)
                }
            }
            guard didUnlockServiceMode else {
                let message = "Still waiting for Centre confirmation on your "
                    + "DenPod. Nothing was prepared — hold Centre and try again."
                appendTranscript(message)
                await failPrepare(stepTitle: "Service Mode Unlock", message: message)
                return
            }
        }

        // 4. Partition the new device, handing the helper the verified
        // backup's proof when one exists.
        prepareSubstep = .partitioning
        let prepareArguments: [String]
        if let backup = verifiedBackup {
            prepareArguments = ["prepare-new-device", disk, volumeName,
                                backup.sha256, backup.path]
        } else {
            prepareArguments = ["prepare-new-device", disk, volumeName, "--no-backup"]
        }
        let partition = await helperRunner(prepareArguments, true, 240)
        appendTranscript(partition.displayText)
        if Task.isCancelled {
            await relockServiceModeIfUnlocked()
            return
        }
        guard partition.ok else {
            await failPrepare(stepTitle: "Prepare New Device",
                              message: partition.displayText)
            return
        }

        // 5. Bootstrap files on the remounted volume, then the firmware
        // part at its records sector. A bootstrap failure does not abort
        // the run: the volume may still be mounting, and the next sync
        // writes the same files. A firmware verification refusal does
        // abort, before any sector is written.
        prepareSubstep = .writingBootstrapAndFirmware
        let artifacts: BundledReleaseArtifacts
        if let discoveredArtifacts {
            artifacts = discoveredArtifacts
        } else {
            artifacts = await artifactsProvider()
            discoveredArtifacts = artifacts
        }
        if Task.isCancelled {
            await relockServiceModeIfUnlocked()
            return
        }
        let preferredManifest = FirmwareVerification.preferredManifest(
            bundled: storedBundledManifest, active: storedActiveManifest,
            isBundledFile: true)
        switch await bootstrapWriter(volumeName, preferredManifest?.boardID,
                                     preferredManifest?.firmware.version.numberText,
                                     preferredManifest?.bootloader.version.numberText) {
        case .success:
            bootstrapWritten = true
            appendTranscript("Bootstrap files written.")
        case let .failure(error):
            bootstrapWritten = false
            appendTranscript(
                "Bootstrap files could not be written: \(error.localizedDescription)")
        }
        if Task.isCancelled {
            await relockServiceModeIfUnlocked()
            return
        }
        if let partURL = artifacts.partURL {
            if let manifest = preferredManifest,
               let refusal = firmwareVerifier(partURL, manifest) {
                appendTranscript(refusal)
                await failPrepare(stepTitle: "Verify Firmware Part", message: refusal)
                return
            }
            let install = await helperRunner(
                ["install-firmware", disk, partURL.path,
                 String(FirmwarePacker.seekSectors)], true, 120)
            appendTranscript(install.displayText)
            if Task.isCancelled {
                await relockServiceModeIfUnlocked()
                return
            }
            guard install.ok else {
                await failPrepare(stepTitle: "Install Firmware",
                                  message: install.displayText)
                return
            }
            firmwareFlashed = true
            firmwareImageName = partURL.lastPathComponent
            firmwareReadBackProof = Self.trimmedProof(install.stdout)
                ?? Self.trimmedProof(install.displayText)
        }

        // Relock what this run unlocked, before the device leaves.
        await relockServiceModeIfUnlocked()

        // 6. Eject: the helper powers the bus node down; while a volume
        // is still mounted and the helper refused, the workspace eject
        // reaches the same end state without privilege.
        prepareSubstep = .ejecting
        let eject = await helperRunner(["eject", disk], false, 45)
        appendTranscript(eject.displayText)
        if Task.isCancelled { return }
        var ejected = eject.ok
        if !ejected {
            ejected = await workspaceEjectFallback(volumeName)
            if ejected {
                appendTranscript("Ejected through the workspace fallback.")
            }
        }
        guard ejected else {
            await failPrepare(stepTitle: "Eject Device", message: eject.displayText)
            return
        }

        // 7. Record the summary, hold a beat with the device ejected,
        // then hand off to the DFU step.
        prepareSubstep = .ejected
        prepareSummary = FirstInstallPrepareSummary(
            bsdDisk: disk, volumeName: volumeName, backup: verifiedBackup,
            bootstrapWritten: bootstrapWritten, firmwareFlashed: firmwareFlashed,
            firmwareImageName: firmwareImageName,
            firmwareReadBackProof: firmwareReadBackProof,
            ejected: true, transcript: transcriptText)
        do {
            try await Task.sleep(nanoseconds: postEjectHoldNanoseconds)
        } catch {
            return
        }
        guard !Task.isCancelled else { return }
        enterDFUStage()
    }

    /// Retries after a failure: a failed prepare restarts the pipeline
    /// (reusing any verified backup), a DFU step asks its controller to
    /// scan again and re-arms the watcher when that watcher's run ended
    /// at the failure.
    public func retry() {
        switch stage {
        case .preparing:
            startPrepare()
        case .dfu:
            dfuController.retry()
            if !dfuWatcherIsArmed {
                armDFUWatcher(startSession: !dfuController.isSessionActive)
            }
        case .welcome, .setup, .complete:
            break
        }
    }

    /// Cancels every task this wizard owns and ends the DFU session.
    public func endSession() {
        pipelineTask?.cancel()
        resolveTask?.cancel()
        dfuWatcherTask?.cancel()
        dfuWatcherGeneration &+= 1
        dfuWatcherIsArmed = false
        dfuController.endSession()
    }

    // MARK: - DFU transition and watcher

    /// Enters the DFU step: starts (or restarts) the DFU session with the
    /// stored manifests and the artifacts discovered so far, and watches
    /// its phase until a terminal verdict. The DFU controller owns the
    /// flash itself, through the helper's DFU subcommand only.
    public func enterDFUStage() {
        stage = .dfu
        failure = nil
        armDFUWatcher(startSession: true)
    }

    private func armDFUWatcher(startSession shouldStartSession: Bool) {
        dfuWatcherTask?.cancel()
        dfuWatcherGeneration &+= 1
        let generation = dfuWatcherGeneration
        dfuWatcherIsArmed = true
        let bundled = storedBundledManifest
        let active = storedActiveManifest
        let artifacts = discoveredArtifacts
        dfuWatcherTask = Task { @MainActor [weak self] in
            guard let self else { return }
            if shouldStartSession {
                await dfuController.startSession(
                    bundledManifest: bundled, activeManifest: active,
                    prediscoveredArtifacts: artifacts)
                if Task.isCancelled || generation != dfuWatcherGeneration {
                    dfuController.endSession()
                    return
                }
            }
            var sawActivePhase = false
            while !Task.isCancelled {
                switch dfuController.phase {
                case let .succeeded(success) where sawActivePhase:
                    _ = success
                    try? await Task.sleep(
                        nanoseconds: dfuSuccessHoldNanoseconds)
                    guard !Task.isCancelled,
                          generation == dfuWatcherGeneration else { return }
                    dfuController.endSession()
                    stage = .complete
                    if generation == dfuWatcherGeneration {
                        dfuWatcherIsArmed = false
                    }
                    return
                case .failed where sawActivePhase:
                    if generation == dfuWatcherGeneration {
                        dfuWatcherIsArmed = false
                    }
                    return
                case .scanning, .detected, .flashing:
                    sawActivePhase = true
                case .succeeded, .failed:
                    // A terminal verdict from a previous session, seen
                    // before this session's scanner has run: wait for
                    // the phase to move on rather than ending on it.
                    break
                }
                await waitForDFUPhaseChange()
            }
            if generation == dfuWatcherGeneration {
                dfuWatcherIsArmed = false
            }
        }
    }

    /// Waits for the DFU controller's phase to change, with a 25 ms
    /// fallback poll so a missed observation can never wedge the watcher.
    private func waitForDFUPhaseChange() async {
        await withCheckedContinuation {
            (continuation: CheckedContinuation<Void, Never>) in
            let box = DFUPhaseWaitBox(continuation)
            withObservationTracking {
                _ = dfuController.phase
            } onChange: {
                box.resumeOnce()
            }
            Task {
                try? await Task.sleep(nanoseconds: 25_000_000)
                box.resumeOnce()
            }
        }
    }

    // MARK: - testing helpers

    /// The current pipeline's own completion, for the suites.
    public func awaitPipelineForTesting() async {
        if let pipelineTask {
            await pipelineTask.value
        }
    }

    /// The current DFU watcher's own completion, for the suites.
    public func awaitDFUWatcherForTesting() async {
        if let dfuWatcherTask {
            await dfuWatcherTask.value
        }
    }

    // MARK: - pipeline utilities

    private var transcriptText: String {
        transcriptLines.joined(separator: "\n")
    }

    /// Free space for a backup destination file, which usually does not
    /// exist yet: its containing directory is probed first, and the file
    /// path itself only when the directory answers nothing.
    private func probeFreeSpace(at destination: URL) -> UInt64? {
        freeSpaceProvider(destination.deletingLastPathComponent())
            ?? freeSpaceProvider(destination)
    }

    private func appendTranscript(_ text: String) {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        if !trimmed.isEmpty {
            transcriptLines.append(trimmed)
        }
    }

    /// Relocks Service Mode when this pipeline unlocked it — exactly
    /// once, on the way out whether the run finished or failed.
    private func relockServiceModeIfUnlocked() async {
        guard pipelineNeedsRelock else { return }
        pipelineNeedsRelock = false
        await relockRequester()
        appendTranscript("Service Mode relocked read-only.")
    }

    private func failPrepare(stepTitle: String, message: String) async {
        await relockServiceModeIfUnlocked()
        failure = FirstInstallFailure(
            stage: .preparing, stepTitle: stepTitle, message: message,
            detail: transcriptText.isEmpty ? message : transcriptText)
    }

    private static func trimmedProof(_ text: String) -> String? {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? nil : trimmed
    }

    /// The stable identity a verified backup is kept for: the same
    /// device re-resolved keeps its backup; a different one clears it.
    private static func targetKey(_ target: FirstInstallTarget) -> String {
        if let serial = target.usbSerial, !serial.isEmpty { return serial }
        if !target.bsdDisk.isEmpty { return target.bsdDisk }
        return target.deviceName
    }

    private static func illegalTargetMessage(_ target: FirstInstallTarget) -> String {
        if target.isDFU {
            return "This device is in DFU mode, so it cannot be prepared "
                + "here. Skip to the DFU step to flash its bootloader."
        }
        if InstallWizardModel.isSystemDisk(target.bsdDisk) {
            return "Refusing /dev/\(target.bsdDisk): that is the macOS "
                + "startup disk, never an installation target."
        }
        if Self.isTargetShrouded(target) {
            return RawDiskSafety.shroudedLUNRefusalMessage
        }
        return "The device's disk identifier could not be read, so no "
            + "step that writes can run."
    }

    private static func isTargetShrouded(_ target: FirstInstallTarget) -> Bool {
        if target.isShroudedSyncLUN { return true }
        return RawDiskSafety.assess(RawDiskFacts(
            usbProductName: target.usbProductName,
            usbVendorID: target.usbVendorID,
            usbProductID: target.usbProductID,
            wholeDiskLayoutKnown: target.wholeDiskLayoutKnown)) == .shroudedSyncLUN
    }

    // MARK: - production wiring

    /// The live target resolver for a monitor: the mounted device's whole
    /// disk, else the first non-system whole disk the attached device
    /// claims, assessed for the shrouded sync LUN from its USB identity
    /// and layout. The registry and filesystem reads behind the monitor
    /// are already captured; the layout probe (`diskutil`) runs off the
    /// main actor. A DFU device has no disk by design and still resolves
    /// to a target that names it, so the setup step can refuse the
    /// prepare and offer the DFU step instead of showing no device.
    public static func liveTargetResolver(monitor: DeviceMonitor) -> TargetResolver {
        return { [weak monitor] in
            let connected = await MainActor.run { monitor?.connectedDevice }
            let attached = await MainActor.run { monitor?.attachedDevice }
            return await Task.detached(priority: .utility) {
                FirstInstallWizardController.resolveLiveTarget(
                    connected: connected, attached: attached)
            }.value
        }
    }

    private nonisolated static func resolveLiveTarget(
        connected: ConnectedDevice?, attached: AttachedDevice?
    ) -> FirstInstallTarget? {
        if let attached, attached.isDFU {
            let disk = attached.bsdDisks
                .map(DeviceSignature.rootDisk)
                .first(where: { !InstallWizardModel.isSystemDisk($0) })
                ?? connected?.bsdDisk ?? ""
            let wholeDisk = disk.isEmpty ? false : isWholeDiskLayout(for: disk)
            let assessment = RawDiskSafety.assess(RawDiskFacts(
                usbProductName: attached.name,
                usbVendorID: attached.vendorID,
                usbProductID: attached.productID,
                wholeDiskLayoutKnown: wholeDisk))
            return FirstInstallTarget(
                bsdDisk: disk,
                deviceName: attached.name,
                totalBytes: connected?.totalBytes ?? 0,
                usbVendorID: attached.vendorID,
                usbProductID: attached.productID,
                usbProductName: attached.name,
                usbSerial: attached.serial,
                isServiceMode: attached.isServiceMode,
                isDFU: true,
                isShroudedSyncLUN: assessment == .shroudedSyncLUN,
                wholeDiskLayoutKnown: wholeDisk,
                isManualSelection: false)
        }

        let disk: String?
        if let connectedDisk = connected?.bsdDisk, !connectedDisk.isEmpty {
            disk = connectedDisk
        } else {
            disk = attached?.bsdDisks
                .map(DeviceSignature.rootDisk)
                .first(where: { !InstallWizardModel.isSystemDisk($0) })
        }
        guard let disk, !disk.isEmpty else { return nil }

        let match = attachedDevice(forDisk: disk, in: attached)
        let wholeDisk = isWholeDiskLayout(for: disk)
        let assessment = RawDiskSafety.assess(RawDiskFacts(
            usbProductName: match?.name,
            usbVendorID: match?.vendorID,
            usbProductID: match?.productID,
            wholeDiskLayoutKnown: wholeDisk))
        return FirstInstallTarget(
            bsdDisk: disk,
            deviceName: connected?.name ?? match?.name ?? disk,
            totalBytes: connected?.totalBytes ?? 0,
            usbVendorID: match?.vendorID,
            usbProductID: match?.productID,
            usbProductName: match?.name,
            usbSerial: match?.serial,
            isServiceMode: connected?.isServiceMode == true
                || match?.isServiceMode == true,
            isDFU: false,
            isShroudedSyncLUN: assessment == .shroudedSyncLUN,
            wholeDiskLayoutKnown: wholeDisk,
            isManualSelection: false)
    }

    /// The live bootstrap writer: wait up to 20 × 250 ms for the new
    /// volume to remount at `/Volumes/<volumeName>`, then write its
    /// empty index and `device.json`.
    public static func liveBootstrapWriter() -> BootstrapWriter {
        return { volumeName, boardID, version, bootloader in
            let mountURL = URL(fileURLWithPath: "/Volumes/\(volumeName)",
                               isDirectory: true)
            for _ in 0..<20 {
                if FileManager.default.fileExists(atPath: mountURL.path) {
                    do {
                        try DeviceBootstrap.writeBootstrapFiles(
                            at: mountURL, deviceName: volumeName,
                            version: version, bootloader: bootloader,
                            boardID: boardID)
                        return .success(())
                    } catch {
                        return .failure(error)
                    }
                }
                try? await Task.sleep(nanoseconds: 250_000_000)
            }
            return .failure(NSError(
                domain: "DenPod.FirstInstallWizard", code: 1,
                userInfo: [NSLocalizedDescriptionKey:
                    "The volume /Volumes/\(volumeName) did not remount "
                    + "within five seconds, so its bootstrap files were "
                    + "not written."]))
        }
    }

    /// The whole-disk layout probe the prepare gate assesses from.
    public static func liveWholeDiskChecker() -> WholeDiskChecker {
        return { isWholeDiskLayout(for: $0) }
    }

    /// The live firmware-part verification, against a release manifest.
    /// A factory (rather than the check named inline) because the check
    /// itself is internal to this module and a public default argument
    /// may not reference it.
    public static func liveFirmwareVerifier() -> FirmwareVerifier {
        return { partURL, manifest in
            FirmwareVerification.verifyFirmwarePart(at: partURL, against: manifest)
        }
    }
}
