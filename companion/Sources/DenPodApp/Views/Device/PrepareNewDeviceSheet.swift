// DenPod companion — §8.8's one format, in its own sheet.
//
// Reachable only through its gates, every one drawn: claim the disk,
// take a verified raw image, confirm the loss, and type the (editable)
// volume name twice. A Service Mode device must also pass a verified
// write unlock before the helper is asked to erase anything. The button's
// enablement is the whole promise; a format reachable without those
// gates is a bug in this file.
//
// Internal init signature preserved exactly: InstallWizardView embeds
// this sheet at its prepare step and relies on `onPrepared`.

import SwiftUI
import DenPodCompanion

struct PrepareNewDeviceSheet: View {
    let device: ConnectedDevice

    /// The verified release's facts, when one is active, so the
    /// `device.json` written after the format carries the real board
    /// (never 0). Nil is honest: the device's own reported facts are used.
    var manifestBoardID: UInt32? = nil
    var manifestVersion: String? = nil
    var manifestBootloader: String? = nil

    /// The USB identity of the attached device behind this disk, when the
    /// caller could match one to it. The shrouded-LUN guard refuses the
    /// format when this is a sync-mode DenPod/iPod.
    var attachedUSBProductName: String? = nil
    var attachedUSBVendorID: UInt16? = nil
    var attachedUSBProductID: UInt16? = nil

    /// Called once, with the verified raw image, when the format has run.
    var onPrepared: ((VerifiedRawImage) -> Void)? = nil

    @Environment(CompanionStore.self) private var store
    @Environment(\.dismiss) private var dismiss

    @State private var claimed = false
    @State private var rawImage: VerifiedRawImage?
    @State private var understandsLoss = false
    @State private var volumeName: String
    @State private var typedName = ""
    @State private var isWorking = false
    @State private var error: String?
    @State private var formatResult: String?

    init(device: ConnectedDevice,
         manifestBoardID: UInt32? = nil,
         manifestVersion: String? = nil,
         manifestBootloader: String? = nil,
         attachedUSBProductName: String? = nil,
         attachedUSBVendorID: UInt16? = nil,
         attachedUSBProductID: UInt16? = nil,
         onPrepared: ((VerifiedRawImage) -> Void)? = nil) {
        self.device = device
        self.manifestBoardID = manifestBoardID
        self.manifestVersion = manifestVersion
        self.manifestBootloader = manifestBootloader
        self.attachedUSBProductName = attachedUSBProductName
        self.attachedUSBVendorID = attachedUSBVendorID
        self.attachedUSBProductID = attachedUSBProductID
        self.onPrepared = onPrepared
        _volumeName = State(initialValue: Self.suggestedVolumeName(for: device.name))
    }

    /// A Service Mode volume or a fresh `Untitled` reports a name nobody
    /// would choose; the editable field starts at `DenPod` for those, and
    /// keeps the device's own name otherwise.
    static func suggestedVolumeName(for name: String) -> String {
        (name == "DenPod Service" || name == "Untitled") ? "DenPod" : name
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                header

                Text("This erases the whole disk and prepares it for a first installation. Every item on it will be gone. There is no undo except the raw backup below.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)

                claimStep
                imageStep
                lossStep
                nameStep

                if let error {
                    Text(error)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.roomEmpty)
                        .fixedSize(horizontal: false, vertical: true)
                }

                if let formatResult {
                    Text(formatResult)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(store.accent.color)
                        .fixedSize(horizontal: false, vertical: true)
                }

                HStack(alignment: .firstTextBaseline, spacing: 16) {
                    Button("Format \(device.name)") {
                        Task { await runFormat() }
                    }
                    .buttonStyle(.glassProminent)
                    .tint(DenPodTheme.roomEmpty)
                    .disabled(!gatesAreMet || isWorking)
                    .keyboardShortcut(.defaultAction)
                    .help(gatesAreMet
                          ? "Erase and prepare this disk."
                          : "Claim the disk, take the verified backup, confirm the loss, and type the volume name twice.")

                    Button("Cancel") {
                        dismiss()
                    }
                    .buttonStyle(.glass)
                    .keyboardShortcut(.cancelAction)
                    .disabled(isWorking)
                    .help(isWorking ? "Wait for the current step to finish." : "Close without formatting.")

                    if isWorking {
                        ProgressView().controlSize(.small)
                    }
                }
                .padding(.top, 4)

                if !gatesAreMet && !isWorking {
                    UpdatesChrome.helperText("Format stays locked until every step above is done.")
                }
            }
            .padding(32)
            .frame(maxWidth: 640, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
    }

    private var header: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("First Install")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            Text("Prepare New Device…")
                .font(DenPodTheme.displayFont)
                .foregroundStyle(DenPodTheme.ink)
            Text("\(device.name) · board \(boardText(device.boardID))")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
        }
        .padding(.bottom, 8)
        .denPodBlockHairline()
    }

    private var claimStep: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("1. Claim the disk")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)
            Text("Unmount it before reading the raw image, so nothing on the Mac changes it in between.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
            HStack(spacing: 12) {
                Button(claimed ? "Disk Claimed" : "Claim Disk") {
                    Task { await claim() }
                }
                .buttonStyle(.glass)
                .disabled(claimed || device.bsdDisk == nil || isWorking)
                .help(claimed ? "The disk is claimed." : "Unmount the disk before the backup.")

                if claimed {
                    Text("Claimed.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }
        }
    }

    private var imageStep: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("2. Take a verified raw backup")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)
            Text("Required with no exception. The image is read back twice and hashed before it counts.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
            RawImageCaptureControl(bsdDisk: device.bsdDisk,
                                   deviceName: device.name,
                                   image: $rawImage)
                .disabled(!claimed)
            if !claimed {
                UpdatesChrome.helperText("Claim the disk first.")
            }
        }
    }

    private var lossStep: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("3. Confirm the loss")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)
            Toggle("I understand that every item on this device will be erased.",
                   isOn: $understandsLoss)
                .toggleStyle(.checkbox)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
        }
    }

    private var nameStep: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("4. Name the volume")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            if Self.suggestedVolumeName(for: device.name) != device.name {
                Text("This volume reports as “\(device.name)”, so the name starts as “DenPod” — edit it to what this DenPod should be called.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            TextField("Volume name", text: $volumeName)
                .textFieldStyle(.plain)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .padding(.vertical, 5)
                .frame(maxWidth: 320, alignment: .leading)
                .denPodBlockHairline()

            VStack(alignment: .leading, spacing: 4) {
                Text("Type the volume name again to confirm")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                TextField("Type \u{201C}\(volumeName)\u{201D} exactly", text: $typedName)
                    .textFieldStyle(.plain)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .padding(.vertical, 5)
                    .frame(maxWidth: 320, alignment: .leading)
                    .denPodBlockHairline()
            }

            if !volumeName.isEmpty && !VolumeNameValidator.isValid(volumeName) {
                Text("That cannot be a volume name: 1–31 printable characters, no leading or trailing space (an apostrophe is fine).")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomEmpty)
            } else if !typedName.isEmpty && typedName != volumeName {
                Text("That does not match the volume name above yet.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        }
    }

    private var gatesAreMet: Bool {
        claimed && rawImage != nil && understandsLoss
            && !volumeName.isEmpty
            && VolumeNameValidator.isValid(volumeName)
            && typedName == volumeName
    }

    private func claim() async {
        guard let disk = device.bsdDisk else {
            error = "The disk identifier is unavailable, so the disk cannot be claimed."
            return
        }
        isWorking = true
        error = nil
        defer { isWorking = false }

        let outcome = await DenPodHelperRunner.run(["unmount", disk])
        if outcome.ok {
            claimed = true
        } else {
            error = outcome.displayText
        }
    }

    private func runFormat() async {
        guard gatesAreMet,
              let disk = device.bsdDisk,
              let verified = rawImage else { return }

        // A shrouded sync-mode LUN must never be partitioned at physical
        // offsets; the helper refuses again as the backstop.
        let facts = RawDiskFacts(
            usbProductName: attachedUSBProductName,
            usbVendorID: attachedUSBVendorID,
            usbProductID: attachedUSBProductID,
            wholeDiskLayoutKnown: device.isServiceMode)
        if let refusal = RawDiskSafety.refusalMessage(for: facts) {
            error = refusal
            return
        }

        isWorking = true
        error = nil
        formatResult = nil
        defer { isWorking = false }

        // A Service Mode disk is read-only until the hardware confirms the
        // unlock: verify it before asking the helper to erase anything.
        if (device.isServiceMode || store.isServiceMode) && store.serviceModeReadOnly {
            let unlock = await store.requestServiceWriteUnlock()
            guard unlock == .unlocked || !store.serviceModeReadOnly else {
                error = "Write unlock is still waiting for Centre on the DenPod. Nothing was erased — hold Centre while it asks, then try again."
                return
            }
        }

        let outcome = await DenPodHelperRunner.run([
            "prepare-new-device",
            disk,
            volumeName,
            verified.hash,
            verified.path,
        ])
        if outcome.ok {
            formatResult = "Device formatted and prepared for DenPod. A verified raw backup was taken first."
            onPrepared?(verified)
            await writeBootstrapFilesAfterFormat()
        } else {
            error = outcome.displayText
        }
    }

    /// Once the new volume remounts, give it an empty `/denpod-index` and a
    /// real `.denpod/device.json`, so the first boot does not stop at E-09.
    /// Polls briefly because partitioning remounts asynchronously; if the
    /// volume has not appeared, says so rather than claiming the files.
    private func writeBootstrapFilesAfterFormat() async {
        let mountURL = URL(fileURLWithPath: "/Volumes/\(volumeName)",
                           isDirectory: true)
        for _ in 0..<20 {
            if FileManager.default.fileExists(atPath: mountURL.path) {
                let boardID: UInt32? = {
                    if let manifestBoardID, manifestBoardID != 0 { return manifestBoardID }
                    return device.boardID != 0 ? device.boardID : nil
                }()
                let version = manifestVersion
                    ?? (device.version.major != 0 || device.version.minor != 0
                        || device.version.patch != 0
                        ? device.version.numberText : nil)
                let bootloader = manifestBootloader
                    ?? (device.bootloaderVersion.major != 0
                        || device.bootloaderVersion.minor != 0
                        || device.bootloaderVersion.patch != 0
                        ? device.bootloaderVersion.numberText : nil)
                do {
                    try DeviceBootstrap.writeBootstrapFiles(
                        at: mountURL,
                        deviceName: volumeName,
                        version: version,
                        bootloader: bootloader,
                        boardID: boardID)
                    formatResult = (formatResult ?? "")
                        + " An empty library index and device information have been written."
                } catch {
                    formatResult = (formatResult ?? "")
                        + " The volume mounted, but its first-boot files could not be written: "
                        + error.localizedDescription
                }
                return
            }
            try? await Task.sleep(nanoseconds: 250_000_000)
        }
        formatResult = (formatResult ?? "")
            + " The volume has not remounted yet; its first-boot files will be written on the next sync."
    }
}
