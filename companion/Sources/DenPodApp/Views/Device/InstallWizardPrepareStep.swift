// DenPod companion — InstallWizardView prepare step.

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

extension InstallWizardView {
    // MARK: - prepare (the §8.8 sheet itself, embedded)

    @ViewBuilder
    var prepareContent: some View {
        if model.prepareSkipped {
            alreadyPreparedSummary(
                name: model.detectedDeviceName ?? detectedAttachedName ?? "device",
                detail: "Prepare was skipped: this DenPod is already set up, so no first-install format runs. The later steps keep their own gates — the verified part, the flash proof, and verification.")
        } else if let device = detectedDevice {
            if model.deviceReportsNoLibrary {
                // Shrouded-LUN check upfront, before the sheet can capture
                // a raw backup of a sync-mode LUN: a format aimed at
                // physical offsets this cable cannot reach is refused
                // here, with the way into Service Mode named.
                if let disk = device.bsdDisk,
                   let refusal = RawDiskSafety.refusalMessage(for: rawDiskFacts(
                    forDisk: disk,
                    attached: store.monitor.attachedDevice,
                    wholeDiskLayoutKnown: device.isServiceMode)) {
                    VStack(alignment: .leading, spacing: 8) {
                        Text("Format unavailable over this connection")
                            .font(DenPodTheme.nameFont)
                            .foregroundStyle(DenPodTheme.ink)
                        Text(refusal)
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.ink)
                            .fixedSize(horizontal: false, vertical: true)
                        Text("No raw image was captured: the shrouded-LUN check runs before any backup, so nothing was read for a format that cannot run here.")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                } else {
                    Text("Format HFS+ — first install only")
                        .font(DenPodTheme.nameFont)
                        .foregroundStyle(DenPodTheme.ink)
                    Text("The sheet below is §8.8's own first-install sheet, with its gates unchanged: claim the disk, take a verified raw image, confirm the loss, and type the device's name exactly. Formatting runs only when all four hold.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .fixedSize(horizontal: false, vertical: true)

                    PrepareNewDeviceSheet(
                        device: device,
                        manifestBoardID: effectiveManifest?.boardID,
                        manifestVersion: effectiveManifest?.firmware.version.numberText,
                        manifestBootloader: effectiveManifest?.bootloader.version.numberText,
                        attachedUSBProductName: attachedDevice(forDisk: device.bsdDisk, in: store.monitor.attachedDevice)?.name,
                        attachedUSBVendorID: attachedDevice(forDisk: device.bsdDisk, in: store.monitor.attachedDevice)?.vendorID,
                        attachedUSBProductID: attachedDevice(forDisk: device.bsdDisk, in: store.monitor.attachedDevice)?.productID) { _ in
                        // The sheet's Format button enables only on claimed &&
                        // verifiedRawImage && understandsLoss && typedNameMatches,
                        // and its runFormat re-guards the same gates; a format that
                        // ran has therefore met the model's prepare facts.
                        _ = model.recordPrepare(InstallWizardPrepareFacts(
                            claimed: true,
                            verifiedRawImage: true,
                            understandsLoss: true,
                            typedNameMatches: true))
                        errorText = nil
                    }
                }
            } else {
                alreadyPreparedSummary(
                    name: device.name,
                    detail: "\(device.name) reports \(detectedEntryCount) library item(s), so it is already set up: a device with music is never formatted here. Skipping prepare only skips the first-install format — for a guided firmware update that is the honest path, and the later steps still verify, flash with proof, and verify again.")
            }
        } else if detectedIsServiceMode || model.isServiceMode {
            alreadyPreparedSummary(
                name: detectedAttachedName ?? model.detectedDeviceName ?? "device",
                detail: "This DenPod is in Service Mode without a mounted volume, so there is no mounted first-install format to run on this path. Skipping prepare records no format: the firmware flash later re-finds the device by USB serial, requests the Centre-confirmed write unlock, and records the helper's read-back proof.")
        } else {
            Text("No device was detected, so there is nothing to prepare.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
        }
    }

    /// The already-prepared summary with its one honest action: skip the
    /// format, explicitly, without claiming any prepare facts were met.
    private func alreadyPreparedSummary(name: String, detail: String) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Already prepared — no format")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)
            if let disk = model.detectedBSDDisk {
                infoLine("Device", name)
                infoLine("Disk", "/dev/\(disk)")
            }
            if let serial = detectedUSBSerial ?? model.usbSerial {
                infoLine("USB serial", serial)
            }
            Text(detail)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Skip Prepare") {
                    if let refusal = model.recordPrepareSkipped() {
                        errorText = refusal.message
                    } else {
                        errorText = nil
                    }
                }
                .buttonStyle(.glass)
                .disabled(isWorking || model.prepareSkipped)

                if model.prepareSkipped {
                    Text("Prepare skipped — Continue when ready.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }
        }
    }
}
