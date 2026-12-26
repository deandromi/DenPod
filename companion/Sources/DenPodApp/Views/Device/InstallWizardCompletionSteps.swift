// DenPod companion — InstallWizardView verify, eject, done and blocked steps.

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

extension InstallWizardView {
    // MARK: - verify

    var verifyContent: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Verify the flashed part")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            if let name = model.firmwareImageName {
                infoLine("Image", name)
            }
            if let sha = model.firmwareImageSHA256 {
                technicalDetails("SHA-256 \(sha)", expanded: $verifyDetailsExpanded)
            }
            if let proof = model.readBackProof ?? stagedProof {
                Text(proof)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            Text("Verification requires real proof of what landed: the helper's on-device read-back recorded at the flash, or — for a staged `.denpod` — this package re-verified on the volume against the bundled/active manifest. The packed part is also re-hashed against the SHA-256 recorded at verification when it is still here. With no proof and no package to check, nothing is marked verified: this step does not pass on no check.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Verify Written Image") {
                    Task { await confirmVerification() }
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(isWorking || model.verificationRecorded)

                if isWorking {
                    ProgressView()
                        .controlSize(.small)
                }
            }

            if !model.hasReadBackProof, stagedPackageURL == nil {
                Text("No read-back proof is recorded yet — verification will refuse until the flash's on-device read-back (or a staged package) supplies one.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if let verifyResultText {
                Text(verifyResultText)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private func confirmVerification() async {
        isWorking = true
        errorText = nil
        defer { isWorking = false }

        // The bytes being confirmed are the bytes that were flashed: the
        // packed part, when it is still here, is re-hashed and held to the
        // digest recorded when it was verified, so a swapped or truncated
        // temporary cannot pass.
        if let package = firmwarePackage, let recorded = model.firmwareImageSHA256 {
            let actual = try? ContentHash.of(fileAt: package.url)
            guard actual?.hex == recorded.lowercased() else {
                errorText = "The packed part no longer hashes to the SHA-256 recorded at verification (\(recorded)), so the verification cannot be recorded."
                return
            }
        }

        if let manifest = effectiveManifest {
            let target = stagedPackageURL ?? firmwarePackage?.url
            guard let target else {
                errorText = "Neither the packed part nor a staged package is available to re-check against the release manifest, and no read-back proof is held — so the verification cannot be recorded."
                return
            }
            if let refusal = UpdatesAndRepairView.verifyFirmwarePart(at: target,
                                                                     against: manifest) {
                errorText = refusal
                return
            }
        }

        // Real proof, or nothing: the flash's captured read-back, or a
        // staged `.denpod` re-verified on the volume right now (inspected
        // in full, payload digest and all). When `firmwarePackage == nil`
        // and neither proof exists, the model refuses — no silent pass.
        var proof = model.readBackProof
        if proof == nil, let staged = stagedPackageURL {
            do {
                let inspected = try await Task.detached(priority: .userInitiated) {
                    try FirmwareUpdatePackage.inspect(at: staged)
                }.value
                proof = "Staged .denpod package re-verified on the volume "
                    + "(\(bytesText(inspected.totalBytes)), payload SHA-256 "
                    + "\(inspected.payloadSHA256.hex.prefix(12))…, board "
                    + boardText(inspected.header.boardID) + ")."
            } catch {
                errorText = "The staged package could not be re-verified on the volume: \(error.localizedDescription)"
                return
            }
        }
        guard let proof, !proof.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
            errorText = InstallWizardRefusal.missingReadBackProof.message
            return
        }

        if let refusal = model.recordVerificationConfirmed(readBackProof: proof) {
            errorText = refusal.message
            return
        }
        verifyResultText = "Verified: \(model.firmwareImageName ?? "firmware image"). Proof: \(proof)"
        if let package = firmwarePackage {
            removePackedTemporary(package)
            firmwarePackage = nil
        }
    }

    // MARK: - eject

    var ejectContent: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Eject the device")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Ejects /dev/\(model.detectedBSDDisk ?? "—") through the helper's `eject` (powering the bus node down, not a plain unmount), with the workspace eject as fallback while a volume is mounted. Only now — after the flash and its verification — may the device leave the bus. An ejected volume stays unmounted until the cable is replugged; macOS does not remount it on its own.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Eject Device") {
                    Task { await eject() }
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(isWorking || model.ejected)

                if isWorking {
                    ProgressView()
                        .controlSize(.small)
                }
            }

            if let ejectResultText {
                Text(ejectResultText)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private func eject() async {
        guard let disk = model.detectedBSDDisk, !disk.isEmpty else {
            errorText = "The detected disk identifier is unavailable, so the device cannot be ejected from here."
            return
        }
        guard !FirmwareDisks.isSystemDisk(disk) else {
            errorText = "Refusing to unmount the macOS startup disk (/dev/\(disk)) as an eject."
            return
        }

        isWorking = true
        errorText = nil
        defer { isWorking = false }

        // Before the device leaves, make sure a remounted volume carries
        // its empty index and real device.json — the files the next boot
        // reads first. Best effort here: the next sync writes both anyway,
        // and a failure is appended to the eject result, not hidden.
        var bootstrapNote = ""
        let mountedDevice = store.monitor.connectedDevice
        if let device = mountedDevice {
            do {
                try store.writeDeviceBootstrapFiles(
                    at: device.mountURL,
                    deviceName: device.name,
                    version: effectiveManifest?.firmware.version.numberText,
                    bootloader: effectiveManifest?.bootloader.version.numberText,
                    boardID: effectiveManifest?.boardID ?? device.boardID)
            } catch {
                bootstrapNote = " Its bootstrap files could not be written: "
                    + error.localizedDescription
            }
        }

        // Eject, not unmount: the helper's `eject` powers the device's bus
        // node down so the cable can come out cleanly. While a volume is
        // still mounted and the helper refused, the workspace eject is the
        // fallback — same end state, reached without privilege.
        let outcome = await DenPodHelperRunner.run(["eject", disk])
        var ejectedOK = outcome.ok
        var ejectHow = "through the helper's eject"
        if !ejectedOK, let device = mountedDevice {
            let workspaceEjected = await MainActor.run {
                (try? NSWorkspace.shared.unmountAndEjectDevice(at: device.mountURL)) != nil
            }
            if workspaceEjected {
                ejectedOK = true
                ejectHow = "through the workspace eject (the helper's eject refused: \(outcome.displayText))"
            }
        }
        guard ejectedOK else {
            errorText = "The disk /dev/\(disk) could not be ejected: \(outcome.displayText)"
                + bootstrapNote
            return
        }

        if let refusal = model.recordEjected() {
            errorText = refusal.message
            return
        }
        ejectResultText = "Ejected /dev/\(disk) \(ejectHow). It is now safe to "
            + "disconnect the cable. The volume stays unmounted until the "
            + "cable is replugged — macOS will not remount it automatically."
            + bootstrapNote
    }

    // MARK: - done

    var doneContent: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Installation complete")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            if let name = model.detectedDeviceName {
                infoLine("Device", name)
            }
            if let disk = model.detectedBSDDisk {
                infoLine("Disk", "/dev/\(disk)")
            }
            if let image = model.firmwareImageName {
                infoLine("Firmware image", image)
            }
            if let serial = model.usbSerial ?? detectedUSBSerial {
                infoLine("USB serial", serial)
            }
            if model.prepareSkipped {
                infoLine("Prepare", "Skipped — already prepared")
            }
            if let sha = model.firmwareImageSHA256 {
                technicalDetails("SHA-256 \(sha)", expanded: $doneDetailsExpanded)
            }
            if let proof = model.readBackProof {
                Text(proof)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            Text("The device was detected, its journal checked read-only, prepared (or its already-prepared state accepted), flashed with the verified part above on real proof, and ejected. The volume stays unmounted until the cable is replugged. Safely disconnect the cable.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    // MARK: - blocked (dirty journal)

    var blockedContent: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Stopped — journal check failed")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text(InstallWizardModel.dirtyJournalGuidance)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            if case let .dirtyJournal(detail) = model.health, !detail.isEmpty {
                technicalDetails(detail, expanded: $blockedDetailsExpanded)
            }

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Start Over") {
                    resetWizard()
                }
                .buttonStyle(.glass)
                .disabled(isWorking)

                Text("Start Over resets the wizard after the volume has been repaired elsewhere; re-detection runs from the first step.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    /// Start again from detect with nothing recorded — the only way out of
    /// the dirty-journal stop, taken only after a repair elsewhere.
    private func resetWizard() {
        model.reset()
        healthOutput = nil
        errorText = nil
        dfuConfirmed = false
        skipBootloaderFlash = false
        dfuFlashCompleted = false
        dfuFlashResultText = nil
        flashResultText = nil
        verifyResultText = nil
        ejectResultText = nil
        stagedPackageURL = nil
        stagedProof = nil
        if let package = firmwarePackage {
            removePackedTemporary(package)
            firmwarePackage = nil
        }
        Task { await detect() }
    }
}
