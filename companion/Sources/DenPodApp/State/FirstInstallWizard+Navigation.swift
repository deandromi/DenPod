// DenPod companion — FirstInstallWizardController navigation helpers.

import Foundation
import DenPodCompanion

extension FirstInstallWizardController {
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
        if stage == .preparing { return }

        resolveGeneration &+= 1
        let generation = resolveGeneration
        isResolvingTarget = true
        let task = Task { @MainActor [weak self] in
            guard let self else { return }
            let resolved = await targetResolver()
            guard generation == resolveGeneration else { return }
            guard let resolved else {
                understandsLoss = false
                target = nil
                targetDiskBytes = nil
                verifiedBackup = nil
                isResolvingTarget = false
                return
            }
            if let current = target,
               Self.targetKey(current) != Self.targetKey(resolved) || current.bsdDisk != resolved.bsdDisk {
                understandsLoss = false
                verifiedBackup = nil
            }
            target = resolved
            let size = await diskSizeProvider(resolved.bsdDisk)
            guard generation == resolveGeneration else { return }
            if let size {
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
        guard stage == .setup else { return }
        let trimmed = bsdDisk.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty,
              let whole = InstallWizardModel.wholeDiskIdentifier(trimmed),
              !InstallWizardModel.isSystemDisk(whole) else {
            return
        }
        resolveGeneration &+= 1
        let generation = resolveGeneration
        isResolvingTarget = true
        let size = await diskSizeProvider(whole)
        // The checker probes the disk synchronously; keep that off the
        // main actor, as the live target resolver does.
        let checker = wholeDiskChecker
        let wholeKnown = await Task.detached { checker(whole) }.value
        guard generation == resolveGeneration else { return }
        isResolvingTarget = false
        let assessment = RawDiskSafety.assess(
            RawDiskFacts(wholeDiskLayoutKnown: wholeKnown))
        understandsLoss = false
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
        preparedStep = .none
        understandsLoss = false
        prepareSubstep = nil
        stage = .setup
    }

}
