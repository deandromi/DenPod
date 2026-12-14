// DenPod companion — Card 4: First Install.
//
// The quiet card: one status pill, "Prepare New Device…", and the guided
// wizard entry (moved here from the top of the page). Preparing is
// available for a mounted device that reports no library, and for an
// unmounted Service Mode device — whose blank drive can be prepared from
// a descriptor built here, so Service Mode never dead-ends.

import SwiftUI
import DenPodCompanion

struct FirstInstallCard: View {
    @Environment(CompanionStore.self) private var store

    var hasReadDevice: Bool = false
    var isReadingDevice: Bool = false
    var onOpenWizard: () -> Void = {}

    @State private var showingPrepareSheet = false
    @State private var formatTarget: ConnectedDevice?

    var body: some View {
        UpdatesChrome.settingsGroup("First Install") {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                UpdatesChrome.pill(statusPillText, color: statusPillColor)

                Spacer(minLength: 12)

                Button("Prepare New Device…") {
                    formatTarget = prepareDevice
                    showingPrepareSheet = formatTarget != nil
                }
                .buttonStyle(.glass)
                .disabled(prepareDevice == nil)
                .help(prepareHelp)

                Button("First Install Wizard…") {
                    onOpenWizard()
                }
                .buttonStyle(.glass)
                .help("Open the welcome splash, format & partition (with or without backup), safe eject, and animated DFU bootloader wizard.")
            }

            UpdatesChrome.helperText(availabilityText)
        }
        .sheet(isPresented: $showingPrepareSheet) {
            if let target = formatTarget {
                let attached = attachedDevice(forDisk: target.bsdDisk,
                                              in: store.monitor.attachedDevice)
                let manifest = store.bundledManifest ?? store.activeManifest
                PrepareNewDeviceSheet(
                    device: target,
                    manifestBoardID: manifest?.boardID,
                    manifestVersion: manifest?.firmware.version.numberText,
                    manifestBootloader: manifest?.bootloader.version.numberText,
                    attachedUSBProductName: attached?.name,
                    attachedUSBVendorID: attached?.vendorID,
                    attachedUSBProductID: attached?.productID)
            }
        }
    }

    /// The device a prepare run would act on: the mounted empty device, or
    /// a descriptor for an unmounted Service Mode drive.
    private var prepareDevice: ConnectedDevice? {
        if let device = store.monitor.connectedDevice {
            guard hasReadDevice, !isReadingDevice,
                  let disk = device.bsdDisk,
                  store.deviceSnapshot.entries.isEmpty else { return nil }
            let facts = rawDiskFacts(forDisk: disk,
                                     attached: store.monitor.attachedDevice,
                                     wholeDiskLayoutKnown: device.isServiceMode)
            if RawDiskSafety.assess(facts) == .shroudedSyncLUN { return nil }
            return device
        }

        guard let attached = store.monitor.attachedDevice,
              attached.isServiceMode, !attached.isDFU,
              let disk = attached.bsdDisks
                  .map(DeviceSignature.rootDisk)
                  .first(where: { RepairTargetResolver.isWholeDiskIdentifier($0)
                      && !FirmwareDisks.isSystemDisk($0) })
        else { return nil }

        let manifest = store.bundledManifest ?? store.activeManifest
        return ConnectedDevice(
            id: attached.serial ?? disk,
            name: attached.name,
            mountURL: URL(fileURLWithPath: "/Volumes/\(attached.name)",
                          isDirectory: true),
            bsdDisk: disk,
            totalBytes: 0,
            freeBytes: 0,
            version: DenPodVersion(major: 0, minor: 0, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 0, patch: 0),
            boardID: manifest?.boardID ?? 0,
            failureCode: nil,
            isServiceMode: true)
    }

    private var prepareHelp: String {
        if prepareDevice != nil {
            return "Open the prepare sheet: claim, verified backup, confirm, format."
        }
        return availabilityText
    }

    private var statusPillText: String {
        if prepareDevice != nil { return "Ready to prepare" }
        if store.monitor.connectedDevice != nil {
            if isReadingDevice || !hasReadDevice { return "Reading device…" }
            if !store.deviceSnapshot.entries.isEmpty {
                return "Unavailable — device holds music"
            }
            return "Unavailable"
        }
        if store.monitor.attachedDevice?.isServiceMode == true {
            return "Service Mode drive not identified"
        }
        return "No device"
    }

    private var statusPillColor: Color {
        prepareDevice != nil ? DenPodTheme.roomSync : DenPodTheme.muted
    }

    private var availabilityText: String {
        if prepareDevice != nil {
            return "This device reports no library. Preparing erases it and sets it up for a first installation — its own sheet gates the format."
        }
        if let device = store.monitor.connectedDevice {
            let shrouded = device.bsdDisk.map {
                RawDiskSafety.assess(rawDiskFacts(
                    forDisk: $0, attached: store.monitor.attachedDevice,
                    wholeDiskLayoutKnown: device.isServiceMode)) == .shroudedSyncLUN
            } == true
            if shrouded {
                return RawDiskSafety.shroudedLUNRefusalMessage
            }
            if device.bsdDisk == nil {
                return "Unavailable: the disk identifier could not be read, so no raw backup can be taken."
            }
            if isReadingDevice || !hasReadDevice {
                return "Reading the device before the gate can open…"
            }
            return "Unavailable: \(device.name) holds \(store.deviceSnapshot.entries.count) item(s). A device with music is never formatted here."
        }
        if let attached = store.monitor.attachedDevice, attached.isServiceMode {
            return "Unavailable: no blank Service Mode disk is identified yet."
        }
        return "Unavailable: connect a device that has never been set up."
    }
}
