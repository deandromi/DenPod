// DenPod companion — the guided installation wizard (§7.8, §8.7, §8.8, §7.9).
//
// One walk over pieces that already exist on the Updates & Repair page, in the
// owner's order:
//
//   detect → health → prepare → dfu → flash → verify → eject → done
//
// This file draws `InstallWizardModel` (State/InstallWizard.swift) and runs the
// helper commands its gates call for. It re-derives nothing:
//
//   * detection is `DeviceMonitor`'s connected device, snapshotted before any
//     step unmounts it;
//   * the journal check is the helper's read-only `verify` (PrivilegedCommand
//     .verifyVolume), run before any write, and a failure is the model's stop
//     state — this wizard never repairs, formats or erases past it;
//   * prepare embeds `PrepareNewDeviceSheet` itself, whose claim / verified
//     raw image / typed-name gates guard the one format (§8.8);
//   * DFU shows `UpdatesAndRepairView`'s own guide plus an explicit
//     confirmation;
//   * flash packs through `FirmwarePacker`, verifies through the same
//     `UpdatesAndRepairView.verifyFirmwarePart` SHA-256 path the Updates page
//     runs before writing, then claims the disk and runs the helper's
//     `install-firmware` at the same seek sector;
//   * verify re-runs that part check and records it;
//   * eject is the helper's `unmount`, as the claim steps use.
//
// The step order, the gates and every refusal live in the model, so a button
// being enabled is a drawing of a predicate, not the predicate itself.

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

struct InstallWizardView: View {
    @Environment(CompanionStore.self) private var store
    @Environment(\.dismiss) private var dismiss

    @State private var model = InstallWizardModel()

    // The device as detected, kept after a later step unmounts it: the monitor
    // correctly reports nothing mounted then, but prepare, flash and eject
    // still act on this disk.
    @State private var detectedDevice: ConnectedDevice?
    @State private var detectedSlice: String?
    @State private var detectedEntryCount = 0

    @State private var isWorking = false
    @State private var errorText: String?
    @State private var healthOutput: String?

    @State private var dfuConfirmed = false
    @State private var bootloaderImage: URL?
    @State private var skipBootloaderFlash = false
    @State private var dfuFlashResultText: String?

    /// The DFU/Recovery device on the USB bus right now, if any. A device
    /// in DFU mounts no volume, so this — not `connectedDevice` — is the
    /// evidence the DFU step can honestly act on.
    private var attachedDFUDevice: AttachedDevice? {
        guard let attached = store.monitor.attachedDevice, attached.isDFU else {
            return nil
        }
        return attached
    }

    @State private var firmwareImage: URL?
    @State private var firmwarePackage: FirmwarePackage?
    @State private var flashResultText: String?
    @State private var verifyResultText: String?
    @State private var ejectResultText: String?

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                header
                stepList
                content
                if let errorText {
                    Text(errorText)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .textSelection(.enabled)
                        .fixedSize(horizontal: false, vertical: true)
                }
                footer
            }
            .padding(32)
            .frame(maxWidth: 640, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .task { await detect() }
        .onDisappear {
            // A packed temporary the wizard no longer needs is ours to remove,
            // as the Updates page does after a successful write. A `.part` the
            // person chose is theirs and stays.
            if let package = firmwarePackage, package.url != package.source {
                try? FileManager.default.removeItem(at: package.url)
            }
            firmwarePackage = nil
        }
    }

    // MARK: - chrome

    private var header: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Device")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            Text("Install DenPod on a device")
                .font(DenPodTheme.displayFont)
                .foregroundStyle(DenPodTheme.ink)
            Text("Detect, check the journal, prepare, confirm DFU, flash the verified firmware part, verify, and eject — in that order, and no step may be skipped.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.bottom, 8)
        .denPodBlockHairline()
    }

    private var stepList: some View {
        VStack(alignment: .leading, spacing: 2) {
            ForEach(Array(InstallWizardStep.allCases.enumerated()), id: \.offset) { index, step in
                HStack(alignment: .firstTextBaseline, spacing: 10) {
                    Text("\(index + 1).")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .frame(width: 18, alignment: .trailing)
                    Text(step.title)
                        .font(DenPodTheme.infoFont)
                    Spacer(minLength: 12)
                    if step.rawValue < model.step.rawValue {
                        Text("Done")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    } else if step == model.step {
                        Text(model.isBlocked ? "Stopped" : "Next")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                }
                .padding(.vertical, 5)
                .padding(.leading, 12)
                .denPodSelectionMark(isSelected: step == model.step,
                                     accent: store.accent.color)
            }
        }
    }

    @ViewBuilder
    private var content: some View {
        if model.isBlocked {
            blockedContent
        } else {
            switch model.step {
            case .detect: detectContent
            case .health: healthContent
            case .prepare: prepareContent
            case .dfu: dfuContent
            case .flash: flashContent
            case .verify: verifyContent
            case .eject: ejectContent
            case .done: doneContent
            }
        }
    }

    private var footer: some View {
        VStack(alignment: .leading, spacing: 8) {
            if !model.isBlocked, model.step != .done,
               let refusal = model.nextStepRefusal {
                Text(refusal.message)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                if model.isBlocked || model.step == .done {
                    Spacer()
                    Button("Close") {
                        dismiss()
                    }
                    .keyboardShortcut(.defaultAction)
                } else {
                    Button("Cancel") {
                        dismiss()
                    }
                    .keyboardShortcut(.cancelAction)
                    .disabled(isWorking)

                    Spacer(minLength: 12)

                    if isWorking {
                        ProgressView()
                            .controlSize(.small)
                    }
                    Button("Continue") {
                        advanceFromFooter()
                    }
                    .disabled(!model.canAdvance || isWorking)
                    .keyboardShortcut(.defaultAction)
                }
            }
            .padding(.top, 4)
        }
    }

    private func advanceFromFooter() {
        if let refusal = model.advance() {
            errorText = refusal.message
        } else {
            errorText = nil
        }
    }

    // MARK: - detect

    private var detectContent: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Connect the device with a cable. Detection reads the mounted volume and the USB bus; nothing is written.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            if let device = detectedDevice {
                infoLine("Device", device.name)
                infoLine("Board", boardText(device.boardID))
                if let disk = device.bsdDisk {
                    infoLine("Disk", "/dev/\(disk)")
                } else {
                    infoLine("Disk", "Not reported — the wizard cannot continue without it")
                }
                if let slice = detectedSlice {
                    infoLine("Volume slice", slice)
                }
                infoLine("Library items reported", "\(detectedEntryCount)")
            } else if let attached = store.monitor.attachedDevice {
                infoLine("Device", attached.name)
                if attached.isDFU {
                    infoLine("Mode", "DFU/Recovery — no volume mounts in DFU, by design")
                }
                infoLine("Volume", attached.isMounted ? "Mounted" : "Not mounted — connect the device so its volume mounts")
            } else {
                Text("No device connected. Connect a DenPod with a cable.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            Button("Refresh detection") {
                Task { await detect() }
            }
            .disabled(isWorking)
        }
    }

    private func detect() async {
        store.monitor.startMonitoring()
        await store.refreshFromDevice()

        guard let device = store.monitor.connectedDevice else {
            detectedDevice = nil
            detectedSlice = nil
            detectedEntryCount = 0
            if store.monitor.attachedDevice != nil {
                errorText = "The device is on the USB bus but its volume is not mounted, so there is nothing to check or install onto yet."
            }
            return
        }

        detectedDevice = device
        // A superfloppy volume mounts as the whole disk itself (`disk7`,
        // no slice); the journal check names the whole disk then, which
        // the helper accepts. The BSD disk is the fallback either way.
        detectedSlice = mountedSlice(for: device.mountURL) ?? device.bsdDisk
        detectedEntryCount = store.deviceSnapshot.entries.count
        if let refusal = model.recordDetection(
            deviceName: device.name,
            bsdDisk: device.bsdDisk,
            boardID: device.boardID,
            reportsNoLibrary: store.deviceSnapshot.entries.isEmpty) {
            errorText = refusal.message
        } else {
            errorText = nil
        }
    }

    // MARK: - health (the journal check, before any write)

    private var healthContent: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Check the journal")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Runs the helper's read-only `verifyVolume` on the mounted slice (\(detectedSlice ?? "unidentified")), before anything is written. If the journal is dirty or invalid the wizard stops here: it will not repair, format or erase past a failed check.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button(healthIsVerified ? "Journal check passed" : "Run Journal Check") {
                    Task { await runHealthCheck() }
                }
                .disabled(isWorking || healthIsVerified)

                if isWorking {
                    ProgressView()
                        .controlSize(.small)
                }
            }

            if healthIsVerified {
                Text("The volume checked out read-only. The next steps may now be considered — each still has its own gate.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if let healthOutput, !healthOutput.isEmpty {
                Text(healthOutput)
                    .font(.system(size: 11.5, design: .monospaced))
                    .foregroundStyle(DenPodTheme.ink)
                    .textSelection(.enabled)
                    .fixedSize(horizontal: false, vertical: true)
                    .padding(.vertical, 4)
                    .denPodBlockHairline()
            }
        }
    }

    private var healthIsVerified: Bool {
        if case .verified = model.health { return true }
        return false
    }

    private func runHealthCheck() async {
        guard let slice = detectedSlice else {
            // Without the mounted slice there is no read-only check to run, and
            // "probably fine" is not a health verdict. Stay on this step.
            errorText = "The mounted slice could not be identified, so the journal cannot be checked and the wizard stops here. Close the wizard and reconnect the device."
            return
        }
        isWorking = true
        errorText = nil
        defer { isWorking = false }

        let outcome = await DenPodHelperRunner.run(["verify", slice])
        let combined = [outcome.stdout, outcome.stderr]
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
            .joined(separator: "\n")
        healthOutput = combined.isEmpty ? outcome.displayText : combined

        // Only a volume failure is the dirty-journal stop. A helper refusal
        // — a malformed identifier, a missing executable, a cancelled
        // authorisation — is reported as itself and the step can be retried;
        // it must not trap the wizard as "dirty journal forever".
        switch InstallWizardModel.classifyHealthCheck(
            ok: outcome.ok, exitCode: outcome.exitCode, output: outcome.displayText) {
        case .verified:
            if let refusal = model.recordHealthVerified(detail: outcome.displayText) {
                errorText = refusal.message
            }
        case .dirtyJournal:
            _ = model.recordDirtyJournal(detail: outcome.displayText)
        case .helperError(let detail):
            errorText = "The journal check could not run (\(detail)). "
                + "This is a helper problem, not a dirty journal — check the "
                + "helper installation and run the check again."
        }
    }

    // MARK: - prepare (the §8.8 sheet itself, embedded)

    @ViewBuilder
    private var prepareContent: some View {
        if let device = detectedDevice {
            if model.deviceReportsNoLibrary {
                Text("Format HFS+ — first install only")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                Text("The sheet below is §8.8's own first-install sheet, with its gates unchanged: claim the disk, take a verified raw image, confirm the loss, and type the device's name exactly. Formatting runs only when all four hold.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)

                PrepareNewDeviceSheet(
                    device: device,
                    manifestBoardID: store.activeManifest?.boardID,
                    manifestVersion: store.activeManifest?.firmware.version.numberText,
                    manifestBootloader: store.activeManifest?.bootloader.version.numberText,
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
            } else {
                Text("Unavailable: \(device.name) reports \(detectedEntryCount) library item(s). A device with music is never formatted here, so the prepare step — and this wizard — cannot continue past it. Close the wizard; use the Updates and Repair flows above for a device that already holds a library.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }
        } else {
            Text("No device was detected, so there is nothing to prepare.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
        }
    }

    // MARK: - DFU

    private var dfuContent: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("DFU")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            Text("To flash a bootloader the device must be in DFU — and DFU and a mounted music volume are mutually exclusive states of the same device. This step says which one it can actually see:")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            if let dfu = attachedDFUDevice {
                infoLine("USB device", "\(dfu.name) · Apple 0x05AC:0x\(String(format: "%04X", dfu.productID))")
                Text("A DFU/Recovery device is detected on the USB bus. No volume is mounted in DFU; that is expected, not a missing device.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            } else if store.monitor.connectedDevice != nil {
                Text("A mounted music volume is present, so the device is not in DFU right now. Put it into DFU (screen stays dark) for a bootloader flash, or skip the flash below if the bootloader is already installed — the firmware step then runs against the mounted disk.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            } else {
                Text("No DFU device is detected on the USB bus yet.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            VStack(alignment: .leading, spacing: 5) {
                ForEach(Array(UpdatesAndRepairView.dfuSteps.enumerated()), id: \.offset) { index, step in
                    HStack(alignment: .firstTextBaseline, spacing: 10) {
                        Text("\(index + 1).")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .frame(width: 18, alignment: .trailing)
                        Text(step)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }
            }

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button(bootloaderImage == nil
                       ? "Choose Bootloader Image…"
                       : "Choose Another Image…") {
                    chooseBootloaderImage()
                }
                .disabled(isWorking)

                if let bootloaderImage {
                    Text(bootloaderImage.lastPathComponent)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                        .truncationMode(.middle)
                }
            }

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Flash Bootloader via DFU") {
                    Task { await flashBootloaderViaDFU() }
                }
                .disabled(attachedDFUDevice == nil || bootloaderImage == nil || isWorking)

                if isWorking {
                    ProgressView()
                        .controlSize(.small)
                }
            }

            if attachedDFUDevice == nil {
                Text("The DFU flash runs only against a device the USB bus reports in DFU/Recovery. A mounted volume is never claimed to be in DFU.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if let dfuFlashResultText {
                Text(dfuFlashResultText)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }

            Toggle("Bootloader already installed — skip the DFU flash (firmware only). No DFU flash is performed; the device stays in its normal mounted state for the firmware step.",
                   isOn: $skipBootloaderFlash)
                .toggleStyle(.checkbox)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)
                .onChange(of: skipBootloaderFlash) { _, skipped in
                    if skipped {
                        dfuConfirmed = true
                        _ = model.recordDFUConfirmed(true)
                    } else if dfuFlashResultText == nil {
                        // Withdrawing the skip withdraws its confirmation;
                        // a completed DFU flash stands on its own result.
                        dfuConfirmed = false
                        _ = model.recordDFUConfirmed(false)
                    }
                }

            Toggle("The device is in DFU mode (its screen stays dark) and the cable is connected. Keep it connected until the flash finishes — do not unplug.",
                   isOn: $dfuConfirmed)
                .toggleStyle(.checkbox)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)
                .onChange(of: dfuConfirmed) { _, confirmed in
                    _ = model.recordDFUConfirmed(confirmed)
                }
        }
    }

    private func chooseBootloaderImage() {
        let panel = NSOpenPanel()
        panel.title = "Choose the bootloader image"
        panel.prompt = "Choose"
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        // `.ipod` has no declared UTI; the generic data type keeps it
        // selectable (the helper's extension check remains the refusal).
        var types = ["ipod", "dfu", "bin", "img"].compactMap {
            UTType(filenameExtension: $0)
        }
        if types.count < 4 { types.append(.data) }
        panel.allowedContentTypes = types
        guard panel.runModal() == .OK, let url = panel.url else { return }
        bootloaderImage = url
        dfuFlashResultText = nil
    }

    private func flashBootloaderViaDFU() async {
        guard let dfu = attachedDFUDevice else {
            dfuFlashResultText = "No DFU/Recovery device is detected on the USB bus, so no bootloader flash was attempted."
            return
        }
        guard let image = bootloaderImage else {
            dfuFlashResultText = "Choose the bootloader image before flashing."
            return
        }

        isWorking = true
        errorText = nil
        defer { isWorking = false }

        let outcome = await DenPodHelperRunner.run(["dfu-flash", image.path])
        if outcome.ok {
            dfuFlashResultText = "Bootloader flashed to \(dfu.name) (Apple 0x05AC:0x\(String(format: "%04X", dfu.productID))) from \(image.lastPathComponent). The device is no longer in DFU for the firmware step that follows."
            dfuConfirmed = true
            _ = model.recordDFUConfirmed(true)
        } else {
            dfuFlashResultText = outcome.displayText
        }
    }

    // MARK: - flash

    private var flashContent: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Flash firmware")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("The part is verified before anything is written: an `.elf` is packed by `den_fw_pack.py`, a `.part`/`.img` must already begin with the DENPBOOT record header, and when a release manifest is active the payload SHA-256 must match it (`verifyFirmwarePart`). Only then is the disk claimed and the part written at the boot-record sector. The macOS startup disk is never a target.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button(firmwareImage == nil
                       ? "Choose Firmware Image…"
                       : "Choose Another Firmware…") {
                    chooseFirmwareImage()
                }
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
                .disabled(firmwareImage == nil || isWorking || model.firmwarePartVerified)

                Button("Flash Firmware\(model.detectedBSDDisk.map { " to /dev/\($0)" } ?? "")") {
                    Task { await flashFirmware() }
                }
                .disabled(!model.firmwarePartVerified || model.flashCompleted || isWorking)

                if isWorking {
                    ProgressView()
                        .controlSize(.small)
                }
            }

            if let package = firmwarePackage {
                Text("Verified \(bytesText(package.bytes)) · SHA-256 \(package.sha256)")
                    .font(.system(size: 11.5, design: .monospaced))
                    .foregroundStyle(DenPodTheme.muted)
                    .textSelection(.enabled)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if store.activeManifest == nil {
                Text("No release manifest is active in this session, so the part is checked by the packer's record and hash verification rather than against a release digest. The Updates page's manifest check still applies there.")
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
    }

    private func chooseFirmwareImage() {
        let panel = NSOpenPanel()
        panel.title = "Choose the firmware image"
        panel.prompt = "Choose"
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        panel.allowedContentTypes = ["elf", "part", "img"].compactMap {
            UTType(filenameExtension: $0)
        }
        guard panel.runModal() == .OK, let url = panel.url else { return }
        firmwareImage = url
        firmwarePackage = nil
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
        // against the active release manifest.
        if let manifest = store.activeManifest,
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
            errorText = "Verify the firmware part before flashing. No sectors are written for an unverified part."
            return
        }
        guard let disk = model.detectedBSDDisk, !disk.isEmpty else {
            errorText = "The detected disk identifier is unavailable, so the firmware cannot be written."
            return
        }
        guard !FirmwareDisks.isSystemDisk(disk) else {
            errorText = "Refusing to write the macOS startup disk (/dev/\(disk))."
            return
        }

        // A sync-mode LUN behind this identifier is not the physical disk:
        // raw sectors at physical offsets would corrupt the volume. The
        // helper refuses again as the backstop.
        let facts = rawDiskFacts(forDisk: disk,
                                 attached: store.monitor.attachedDevice,
                                 wholeDiskLayoutKnown: true)
        if RawDiskSafety.assess(facts) == .shroudedSyncLUN {
            errorText = RawDiskSafety.shroudedLUNRefusalMessage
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

        let outcome = await DenPodHelperRunner.run([
            "install-firmware",
            disk,
            package.url.path,
            String(FirmwarePacker.seekSectors),
        ])
        guard outcome.ok else {
            errorText = "The firmware was not written to /dev/\(disk): \(outcome.displayText)"
            return
        }

        // The disk is unmounted by the write; refresh device.json if the
        // volume has already remounted (the next sync writes it anyway).
        store.writeDeviceJSONToConnectedDevice()

        if let refusal = model.recordFlashCompleted() {
            errorText = refusal.message
            return
        }
        flashResultText = "Firmware written to /dev/\(disk) at sector "
            + "\(FirmwarePacker.seekSectors): \(bytesText(package.bytes)) from "
            + "\(package.source.lastPathComponent), SHA-256 \(package.sha256)."
    }

    // MARK: - verify

    private var verifyContent: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Verify the flashed part")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            if let name = model.firmwareImageName {
                infoLine("Image", name)
            }
            if let sha = model.firmwareImageSHA256 {
                Text("SHA-256")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Text(sha)
                    .font(.system(size: 11.5, design: .monospaced))
                    .foregroundStyle(DenPodTheme.ink)
                    .textSelection(.enabled)
                    .fixedSize(horizontal: false, vertical: true)
            }

            Text("Re-hashes the packed part that was written and compares it with the SHA-256 recorded at verification and — when a release manifest is active — with the manifest (board, slot, length and payload SHA-256 via `verifyFirmwarePart`, the same check that gated the flash), then records that verification. It does not read sectors back from the device; no such read-back exists in the Updates flow either, and this step does not claim one.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Verify Firmware Part") {
                    Task { await confirmVerification() }
                }
                .disabled(isWorking || model.verificationRecorded)

                if isWorking {
                    ProgressView()
                        .controlSize(.small)
                }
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
        // packed part is re-hashed and held to the digest recorded when it
        // was verified, so a swapped or truncated temporary cannot pass.
        if let package = firmwarePackage, let recorded = model.firmwareImageSHA256 {
            let actual = try? ContentHash.of(fileAt: package.url)
            guard actual?.hex == recorded.lowercased() else {
                errorText = "The packed part no longer hashes to the SHA-256 recorded at verification (\(recorded)), so the verification cannot be recorded."
                return
            }
        }

        if let manifest = store.activeManifest {
            guard let package = firmwarePackage else {
                errorText = "The packed part is no longer available to re-check against the release manifest, so the verification cannot be recorded."
                return
            }
            if let refusal = UpdatesAndRepairView.verifyFirmwarePart(at: package.url,
                                                                     against: manifest) {
                errorText = refusal
                return
            }
        }

        if let refusal = model.recordVerificationConfirmed() {
            errorText = refusal.message
            return
        }
        verifyResultText = "Verified: \(model.firmwareImageName ?? "firmware image"), SHA-256 \(model.firmwareImageSHA256 ?? "—")."
        if let package = firmwarePackage {
            removePackedTemporary(package)
            firmwarePackage = nil
        }
    }

    // MARK: - eject

    private var ejectContent: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Eject the device")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Unmounts /dev/\(model.detectedBSDDisk ?? "—") through the helper, as the claim steps do. Only now — after the flash and its verification — may the device leave the bus.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Eject\(model.detectedBSDDisk.map { " /dev/\($0)" } ?? "")") {
                    Task { await eject() }
                }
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
        if let device = store.monitor.connectedDevice {
            do {
                try store.writeDeviceBootstrapFiles(
                    at: device.mountURL,
                    deviceName: device.name,
                    version: store.activeManifest?.firmware.version.numberText,
                    bootloader: store.activeManifest?.bootloader.version.numberText,
                    boardID: store.activeManifest?.boardID ?? device.boardID)
            } catch {
                bootstrapNote = " Its bootstrap files could not be written: "
                    + error.localizedDescription
            }
        }

        let outcome = await DenPodHelperRunner.run(["unmount", disk])
        guard outcome.ok else {
            errorText = "The disk /dev/\(disk) could not be ejected: \(outcome.displayText)"
                + bootstrapNote
            return
        }

        if let refusal = model.recordEjected() {
            errorText = refusal.message
            return
        }
        ejectResultText = "Ejected /dev/\(disk). It is now safe to disconnect the cable."
            + bootstrapNote
    }

    // MARK: - done

    private var doneContent: some View {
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
            if let sha = model.firmwareImageSHA256 {
                Text("SHA-256")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Text(sha)
                    .font(.system(size: 11.5, design: .monospaced))
                    .foregroundStyle(DenPodTheme.ink)
                    .textSelection(.enabled)
                    .fixedSize(horizontal: false, vertical: true)
            }

            Text("The device was detected, its journal checked read-only, prepared, flashed with the verified part above, and ejected. Safely disconnect the cable.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    // MARK: - blocked (dirty journal)

    private var blockedContent: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Stopped — journal check failed")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text(InstallWizardModel.dirtyJournalGuidance)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            if case let .dirtyJournal(detail) = model.health, !detail.isEmpty {
                Text(detail)
                    .font(.system(size: 11.5, design: .monospaced))
                    .foregroundStyle(DenPodTheme.muted)
                    .textSelection(.enabled)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    // MARK: - small pieces

    private func infoLine(_ label: String, _ value: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 16) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 150, alignment: .leading)
            Text(value)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .textSelection(.enabled)
        }
    }

    private func removePackedTemporary(_ package: FirmwarePackage) {
        // A packed temporary is ours to remove; a `.part` the person chose is
        // theirs and stays where it is (the Updates page's own rule).
        if package.url != package.source {
            try? FileManager.default.removeItem(at: package.url)
        }
    }
}
