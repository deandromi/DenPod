// DenPod companion — InstallWizardView flash step.

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

extension InstallWizardView {
    // MARK: - flash

    var flashContent: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Flash firmware")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text(flashModeGuidance)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button(firmwareImage == nil
                       ? "Choose Firmware Image…"
                       : "Choose Another Firmware…") {
                    chooseFirmwareImage()
                }
                .buttonStyle(.glass)
                .disabled(isWorking || model.flashCompleted)

                if let image = firmwareImage {
                    Text(image.lastPathComponent)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                        .truncationMode(.middle)
                }
            }

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Verify Firmware Part") {
                    Task { await verifyFirmwarePartStep() }
                }
                .buttonStyle(.glass)
                .disabled(firmwareImage == nil || isWorking || model.firmwarePartVerified)

                Button("Flash Firmware") {
                    Task { await flashFirmware() }
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(!model.firmwarePartVerified || model.flashCompleted || isWorking)

                if isWorking {
                    ProgressView()
                        .controlSize(.small)
                }
            }

            if !model.firmwarePartVerified {
                Text("Verify the part first — Flash stays disabled until its SHA-256 (and the release manifest, when one is present) has checked out.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            } else if let disk = model.detectedBSDDisk, !isDenpodImage(firmwareImage ?? firmwarePackage?.source) {
                Text("Writes to /dev/\(disk) at sector \(FirmwarePacker.seekSectors). The macOS startup disk is never a target.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if let package = firmwarePackage {
                Text("Verified \(bytesText(package.bytes))")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
                technicalDetails("SHA-256 \(package.sha256)",
                                 expanded: $flashDetailsExpanded)
            }

            if effectiveManifest == nil {
                Text("No bundled or active release manifest is available in this session, so the part is checked by the packer's record and hash verification rather than against a release digest.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if let flashResultText {
                Text(flashResultText)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .onAppear { preselectFirmwareImage() }
    }

    /// The sentence that says how this flash will install, for the mode the
    /// device is actually in: staging a `.denpod` on a mounted Sync Mode
    /// volume, or a raw `.part` write in Service Mode after Centre unlock.
    private var flashModeGuidance: String {
        if isDenpodImage(firmwareImage) {
            return "A `.denpod` dual-slot package on a mounted Sync Mode device installs by staging: it is verified, staged atomically at `.denpod/update.denpod` on the volume (re-hashed there), and installs itself on reboot — no raw sectors, no administrator password. The part is still verified (SHA-256 against the bundled/active manifest) before anything is staged."
        }
        return "The part is verified before anything is written: an `.elf` is packed by `den_fw_pack.py`, a `.part`/`.img` must already begin with the DENPBOOT record header, and when a release manifest is present the payload SHA-256 must match it (`verifyFirmwarePart`). Only then is the disk claimed, Service Mode write access unlocked with a Centre hold, and the part written at the boot-record sector — with the helper's on-device read-back recorded as proof. The macOS startup disk is never a target."
    }

    private func isDenpodImage(_ url: URL?) -> Bool {
        url?.pathExtension.lowercased() == "denpod"
    }

    private var isMountedSyncMode: Bool {
        guard let device = detectedDevice ?? store.monitor.connectedDevice else { return false }
        return !device.isServiceMode && !detectedIsServiceMode && !model.isServiceMode
    }

    private var isServiceFlashContext: Bool {
        detectedIsServiceMode || model.isServiceMode
            || store.monitor.attachedDevice?.isServiceMode == true
            || detectedDevice?.isServiceMode == true
    }

    private func chooseFirmwareImage() {
        let panel = NSOpenPanel()
        panel.title = "Choose the firmware image"
        panel.prompt = "Choose"
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        var types = ["denpod", "elf", "part", "img"].compactMap {
            UTType(filenameExtension: $0)
        }
        if types.count < 4 { types.append(.data) }
        panel.allowedContentTypes = types
        guard panel.runModal() == .OK, let url = panel.url else { return }
        firmwareImage = url
        firmwarePackage = nil
        stagedPackageURL = nil
        stagedProof = nil
        flashResultText = nil
        errorText = nil
        // A new image is a new part: nothing verified against the old one —
        // flash or verification included — may stand.
        _ = model.clearFirmwareVerification()
    }

    private func verifyFirmwarePartStep() async {
        guard let image = firmwareImage else {
            errorText = "Choose a firmware image first."
            return
        }
        isWorking = true
        errorText = nil
        defer { isWorking = false }

        let package: FirmwarePackage
        do {
            package = try await FirmwarePacker.prepare(image)
        } catch {
            firmwarePackage = nil
            _ = model.clearFirmwareVerification()
            errorText = "The firmware image could not be prepared: \(error.localizedDescription)"
            return
        }

        // The same mandatory check the Updates page runs in writeFirmware,
        // through the same function: board, slot, length and payload SHA-256
        // against the bundled (else active) release manifest. A `.denpod`
        // package verifies as a package through that same function.
        if let manifest = effectiveManifest,
           let refusal = UpdatesAndRepairView.verifyFirmwarePart(at: package.url,
                                                                 against: manifest) {
            firmwarePackage = nil
            _ = model.clearFirmwareVerification()
            removePackedTemporary(package)
            errorText = refusal
            return
        }

        firmwarePackage = package
        if let refusal = model.recordFirmwarePartVerified(
            imageName: package.source.lastPathComponent,
            sha256: package.sha256) {
            errorText = refusal.message
        }
    }

    private func flashFirmware() async {
        guard model.firmwarePartVerified, let package = firmwarePackage else {
            errorText = "Verify the firmware part before flashing. Nothing is written or staged for an unverified part."
            return
        }

        // Option A: a `.denpod` package on a mounted Sync Mode device
        // installs by staging onto the volume, never by raw sectors.
        if isDenpodImage(package.source) || isDenpodImage(package.url) {
            await flashDenpodByStaging(package)
            return
        }

        // Service Mode / SD-card raw write. Re-find the device *now*: a
        // DFU reboot or re-enumeration may have moved its BSD name since
        // detection, so the recorded disk is only trusted when the live
        // bus (matched by the recorded USB serial) still claims it.
        guard let disk = resolveLiveDiskForFlash() else {
            errorText = "The detected device could not be re-found on the USB bus (USB serial \(model.usbSerial ?? detectedUSBSerial ?? "unknown")), so no disk is trusted for the raw write. Reconnect the device and refresh detection."
            return
        }
        guard !FirmwareDisks.isSystemDisk(disk) else {
            errorText = "Refusing to write the macOS startup disk (/dev/\(disk))."
            return
        }
        _ = model.recordReresolvedDisk(
            disk,
            usbSerial: store.monitor.attachedDevice?.serial ?? detectedUSBSerial,
            isServiceMode: isServiceFlashContext ? true : nil)

        // A sync-mode LUN behind this identifier is not the physical disk:
        // raw sectors at physical offsets would corrupt the volume. The
        // helper refuses again as the backstop.
        let wholeDiskKnown = await Task.detached(priority: .userInitiated) {
            isWholeDiskLayout(for: disk)
        }.value
        let facts = rawDiskFacts(forDisk: disk,
                                 attached: store.monitor.attachedDevice,
                                 wholeDiskLayoutKnown: wholeDiskKnown)
        if let refusal = RawDiskSafety.refusalMessage(for: facts) {
            errorText = refusal
            return
        }

        isWorking = true
        errorText = nil
        defer { isWorking = false }

        // Claim the whole disk first, as the Updates page does: writing raw
        // sectors under a mounted volume is the failure this step prevents.
        let claim = await DenPodHelperRunner.run(["unmount", disk])
        guard claim.ok else {
            errorText = "The disk /dev/\(disk) could not be claimed before the write: \(claim.displayText)"
            return
        }

        // A read-only Service Mode disk refuses the raw write at the
        // device: request the write unlock and refuse to proceed unless
        // it actually unlocked (or the disk already reports writable).
        // `.awaitingHardwareConfirm` means a person still has to hold
        // Centre on the DenPod — stop and say so, write nothing.
        var requestedUnlock = false
        if isServiceFlashContext {
            requestedUnlock = true
            flashResultText = "Requesting Service Mode write unlock — hold Centre on the DenPod to confirm…"
            let unlock = await store.requestServiceWriteUnlock()
            guard unlock == .unlocked || !store.serviceModeReadOnly else {
                await store.relockServiceMode()
                flashResultText = nil
                errorText = "Service Mode did not unlock"
                    + (unlock == .awaitingHardwareConfirm
                       ? " — hold Centre on the DenPod while unlocking, then flash again."
                       : ": \(unlock).")
                    + " No sectors were written."
                if case let .failed(detail) = unlock {
                    errorText = "Service Mode write unlock failed: \(detail) Hold Centre on the DenPod while unlocking, then flash again. No sectors were written."
                }
                return
            }
            // Give macOS a moment to observe the UNIT ATTENTION, as the
            // Updates page does after its unlock.
            try? await Task.sleep(nanoseconds: 600_000_000)
            flashResultText = nil
        }

        let outcome = await DenPodHelperRunner.run([
            "install-firmware",
            disk,
            package.url.path,
            String(FirmwarePacker.seekSectors),
        ])

        // The device returns to read-only Service Mode either way.
        if requestedUnlock {
            await store.relockServiceMode()
        }
        guard outcome.ok else {
            errorText = "The firmware was not written to /dev/\(disk): \(outcome.displayText)"
            return
        }

        // The helper's read-back sentence is the proof this flash landed
        // where the bootloader reads it; it is recorded with the flash so
        // verification has a check to stand on, not an assertion.
        let proof = outcome.stdout.trimmingCharacters(in: .whitespacesAndNewlines)
        let readBackProof = proof.isEmpty ? outcome.displayText : proof

        // The disk is unmounted by the write; refresh device.json if the
        // volume has already remounted (the next sync writes it anyway).
        store.writeDeviceJSONToConnectedDevice()

        if let refusal = model.recordFlashCompleted(readBackProof: readBackProof) {
            errorText = refusal.message
            return
        }
        flashResultText = "Firmware written to /dev/\(disk) at sector "
            + "\(FirmwarePacker.seekSectors): \(bytesText(package.bytes)) from "
            + "\(package.source.lastPathComponent). Read-back proof: \(readBackProof)"
    }

    /// Option A staging for a mounted Sync Mode device: inspect and stage
    /// the verified `.denpod` package onto the volume (the stage re-hashes
    /// the staged file and inspects it there), and record that staged
    /// proof with the flash. The DenPod finishes the install itself on
    /// reboot; the wizard's verify step re-verifies the staged file.
    private func flashDenpodByStaging(_ package: FirmwarePackage) async {
        guard isMountedSyncMode,
              let device = detectedDevice ?? store.monitor.connectedDevice,
              let disk = device.bsdDisk ?? model.detectedBSDDisk,
              !FirmwareDisks.isSystemDisk(disk) else {
            errorText = "A .denpod update package installs over USB Sync Mode on a mounted volume: connect the DenPod mounted (not in Service Mode) with a readable disk identifier, or choose the .part image for a Service Mode raw write."
            return
        }

        isWorking = true
        errorText = nil
        defer { isWorking = false }
        flashResultText = "Verifying and staging the update package on the mounted volume…"

        let staged: StagedUpdate
        do {
            staged = try await Task.detached(priority: .userInitiated) {
                try FirmwareUpdatePackage.stage(from: package.url,
                                                toVolume: device.mountURL)
            }.value
        } catch {
            flashResultText = nil
            errorText = "The .denpod package could not be staged: \(error.localizedDescription)"
            return
        }

        let proof = "Staged verified .denpod package at .denpod/update.denpod "
            + "(\(bytesText(staged.totalBytes)), payload SHA-256 "
            + "\(staged.payloadSHA256.hex.prefix(12))…), re-hashed and "
            + "inspected on the volume after staging."
        stagedPackageURL = staged.destinationURL
        stagedProof = proof

        if let refusal = model.recordFlashCompleted(readBackProof: proof) {
            errorText = refusal.message
            return
        }
        flashResultText = "Update staged at .denpod/update.denpod "
            + "from \(package.source.lastPathComponent). \(proof) "
            + "On reboot the DenPod verifies the signatures and payload hash itself, flashes its inactive A/B slot, and starts the new firmware."
    }

    /// The disk to write the raw flash to, re-resolved from live monitor
    /// state: the attached device with the recorded USB serial (in
    /// Service Mode, still unmounted), else the recorded disk when the bus
    /// no longer contradicts it. Nil when a recorded serial no longer
    /// matches the attached device — a different device is not flashed.
    private func resolveLiveDiskForFlash() -> String? {
        let attached = store.monitor.attachedDevice
        if let live = model.liveBSDDisk(
            attachedSerial: attached?.serial ?? detectedUSBSerial,
            attachedBSDDisks: attached?.bsdDisks ?? []) {
            return live
        }
        // Serial mismatch: refuse rather than fall back to a stale disk.
        if model.detectedUSBSerial != nil || detectedUSBSerial != nil {
            return nil
        }
        return model.detectedBSDDisk
    }
}
