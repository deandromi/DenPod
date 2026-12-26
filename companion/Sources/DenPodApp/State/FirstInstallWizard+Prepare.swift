// DenPod companion — FirstInstallWizardController prepare pipeline.

import Foundation
import DenPodCompanion

extension FirstInstallWizardController {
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

        guard checkpoint == nil, canStartPrepare, let currentTarget = target else {
            if let currentTarget = target,
               currentTarget.isDFU || Self.isTargetRawWriteRefused(currentTarget)
                   || InstallWizardModel.isSystemDisk(currentTarget.bsdDisk)
                   || currentTarget.bsdDisk.isEmpty {
                let message = Self.illegalTargetMessage(currentTarget)
                failure = FirstInstallFailure(stage: stage,
                                              stepTitle: "Prepare New Device",
                                              message: message, detail: message)
            }
            return
        }

        launchPreparation(currentTarget, volume: volumeName)
    }

    func launchPreparation(_ currentTarget: FirstInstallTarget, volume volumeNameAtStart: String) {
        pipelineTask?.cancel()
        pipelineNeedsRelock = false
        failure = nil
        prepareSummary = nil
        if stage == .setup { transcriptLines = [] }
        prepareSubstep = nil
        stage = .preparing
        pipelineTask = Task {
            await runPipeline(target: currentTarget, volumeName: volumeNameAtStart)
        }
    }

    private func matchesSelection(_ selected: FirstInstallTarget) async -> Bool {
        if selected.isManualSelection {
            guard let size = await diskSizeProvider(selected.bsdDisk) else { return false }
            return size > 0 && size == selected.totalBytes
        }
        for attempt in 0...6 {
            guard !Task.isCancelled else { return false }
            if let live = await targetResolver() {
                return live.bsdDisk == selected.bsdDisk && Self.targetKey(live) == Self.targetKey(selected)
                    && !live.isDFU && !Self.isTargetRawWriteRefused(live)
            }
            // Only retry discovery. Never replay a destructive command.
            guard attempt < 6, selected.usbSerial?.isEmpty == false else { return false }
            if attempt == 0 { appendTranscript("Waiting for the same iPod to reconnect…") }
            do { try await Task.sleep(for: .milliseconds(500)) } catch { return false }
        }
        return false
    }

    private func runPipeline(target currentTarget: FirstInstallTarget,
                             volumeName: String) async {
        let disk = currentTarget.bsdDisk

        // Verify both release images before even claiming the device.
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
        guard let manifest = release, let partURL = artifacts.partURL,
              let bootURL = artifacts.bootloaderURL,
              FileManager.default.isReadableFile(atPath: partURL.path),
              FileManager.default.isReadableFile(atPath: bootURL.path) else {
            await failPrepare(stepTitle: "Check Installation Files",
                              message: "Open a complete DenPod release containing its manifest, firmware and bootloader.")
            return
        }
        guard manifest.offersBootloader,
              case .verified? = try? manifest.checkDownload(at: bootURL, for: .bootloader) else {
            await failPrepare(stepTitle: "Verify Bootloader",
                              message: "The bootloader does not match the release. Download the complete release again.")
            return
        }
        if let refusal = firmwareVerifier(partURL, manifest) {
            await failPrepare(stepTitle: "Verify Firmware Part", message: refusal)
            return
        }
        guard await matchesSelection(currentTarget), !Task.isCancelled else {
            await failPrepare(stepTitle: "Check Device", message: "The selected disk changed. Return to setup and select it again.")
            return
        }

        if case .none = preparedStep {
            prepareSubstep = .claiming
            let claim = await helperRunner(["unmount", disk], false, 45)
            appendTranscript(claim.displayText)
            if Task.isCancelled { return }
            guard claim.ok else {
                await failPrepare(stepTitle: "Claim Disk", message: claim.displayText)
                return
            }
        }

        // 2. Verified raw backup, only when asked for one and none is
        // verified yet — a retry after a later failure reuses the backup
        // this run already proved.
        if case .none = preparedStep, case let .verifiedBackup(choiceURL) = backupChoice,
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

        let needsWrite: Bool
        if case .installed = preparedStep { needsWrite = false } else { needsWrite = true }
        // 3. Service Mode held read-only must be unlocked by a Centre hold
        // before anything writes. The bootloader's confirm is nonblocking: it
        // samples the physical Centre hold and refuses immediately with
        // DATA_PROTECT until Centre has been held continuously for its
        // confirm interval, so the confirmation window lives here. Only a
        // definitive refusal (`.awaitingHardwareConfirm`) is retried, with a
        // short delay, inside the existing 10-second window and the attempt
        // backstop — never forever, and never an ambiguous transport failure,
        // which the helper has already answered with relock cleanup.
        let serviceState = serviceModeStateProvider()
        if needsWrite && serviceState.isServiceMode && serviceState.isReadOnly {
            var didUnlockServiceMode = false
            let windowStart = Date()
            let windowSeconds = Double(unlockConfirmationWindowNanoseconds) / 1_000_000_000
            var attempt = 0
            while attempt < Self.maxUnlockAttempts {
                attempt += 1
                if Task.isCancelled { return }
                prepareSubstep = .awaitingServiceUnlock(attempt: attempt)
                let unlock = await unlockRequester()
                let state = serviceModeStateProvider()
                if Task.isCancelled {
                    if unlock == .unlocked { await relockRequester() }
                    return
                }
                if unlock == .unlocked || (state.isServiceMode && !state.isReadOnly) {
                    didUnlockServiceMode = true
                    pipelineNeedsRelock = true
                    appendTranscript("Service Mode unlocked on attempt \(attempt).")
                    break
                }
                if case let .failed(message) = unlock {
                    // A failed request is not a Centre refusal. An ambiguous
                    // transport failure may have reached the device — the
                    // helper runs its relock cleanup for exactly those — so
                    // it fails here instead of being retried as a plain
                    // refusal. A cancelled authorization fails too.
                    appendTranscript("Service Mode unlock error: \(message)")
                    await failPrepare(stepTitle: "Service Mode Unlock",
                                      message: message)
                    return
                }
                // `.awaitingHardwareConfirm`: a definitive DATA_PROTECT
                // refusal. Keep holding Centre; retry inside the window.
                appendTranscript(
                    "Waiting for Centre hold on DenPod (attempt \(attempt)/\(Self.maxUnlockAttempts))…")
                if attempt >= Self.maxUnlockAttempts { break }
                if Date().timeIntervalSince(windowStart) >= windowSeconds { break }
                try? await Task.sleep(nanoseconds: unlockRetryDelayNanoseconds)
            }
            guard didUnlockServiceMode else {
                let message = "Still waiting for Centre confirmation on your "
                    + "DenPod. Nothing was prepared — hold Centre and try again."
                appendTranscript(message)
                await failPrepare(stepTitle: "Service Mode Unlock", message: message)
                return
            }
            // Verify the status the unlock reported before anything writes:
            // an unlock claim the device still answers read-only is not an
            // unlock, and no format may run against it. `failPrepare` runs
            // the pipeline's own exactly-once relock cleanup.
            let verifiedState = serviceModeStateProvider()
            if verifiedState.isServiceMode && verifiedState.isReadOnly {
                let message = "The DenPod still reports read-only after the unlock. "
                    + "Nothing was prepared — hold Centre and try again."
                appendTranscript(message)
                await failPrepare(stepTitle: "Service Mode Unlock", message: message)
                return
            }
        }

        // 4. Partition the new device, handing the helper the verified
        // backup's proof when one exists.
        guard await matchesSelection(currentTarget), !Task.isCancelled else {
            await failPrepare(stepTitle: "Check Device", message: "The disk changed during preparation. Select the device again.")
            return
        }
        if case .none = preparedStep {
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
            remember(.partitioned, for: currentTarget, volume: volumeName, manifest: manifest)
        }

        prepareSubstep = .writingBootstrapAndFirmware
        if case .partitioned = preparedStep {
            switch await bootstrapWriter(disk, volumeName, manifest.boardID,
                                         manifest.firmware.version.numberText,
                                         manifest.bootloader.version.numberText) {
            case .success:
                remember(.bootstrapped, for: currentTarget, volume: volumeName, manifest: manifest)
                appendTranscript("Bootstrap files written.")
            case let .failure(error):
                await failPrepare(stepTitle: "Write Bootstrap Files", message: error.localizedDescription)
                return
            }
        }
        if case .bootstrapped = preparedStep {
            if resumedFromDisk {
                let validate = validateResumeVolume
                let matchesVolume = await Task.detached(priority: .utility) {
                    validate(disk, volumeName, manifest.boardID)
                }.value
                guard matchesVolume else {
                    await failPrepare(stepTitle: "Check Prepared Volume",
                        message: "Reconnect the prepared iPod in Disk Mode and wait for its DenPod volume to mount before retrying.")
                    return
                }
            }
            guard !Task.isCancelled, await matchesSelection(currentTarget), !Task.isCancelled else {
                await failPrepare(stepTitle: "Check Device", message: "Reconnect the same iPod before installing firmware.")
                return
            }
            if let refusal = firmwareVerifier(partURL, manifest) {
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
            guard install.ok, let proof = Self.trimmedProof(install.stdout) else {
                await failPrepare(stepTitle: "Install Firmware", message: install.ok
                    ? "The installer returned no firmware read-back result." : install.displayText)
                return
            }
            remember(.installed(proof), for: currentTarget, volume: volumeName, manifest: manifest)
        }
        guard case let .installed(firmwareReadBackProof) = preparedStep else {
            await failPrepare(stepTitle: "Install Firmware", message: "Firmware verification is incomplete.")
            return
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
            ejected = await workspaceEjectFallback(disk, volumeName)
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
        remember(.ejected, for: currentTarget, volume: volumeName, manifest: manifest)
        prepareSubstep = .ejected
        prepareSummary = FirstInstallPrepareSummary(
            bsdDisk: disk, volumeName: volumeName, backup: verifiedBackup,
            bootstrapWritten: true, firmwareFlashed: true,
            firmwareImageName: partURL.lastPathComponent,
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
}
