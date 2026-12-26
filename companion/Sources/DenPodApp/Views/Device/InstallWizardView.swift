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
//   * verify requires real proof — the helper's on-device read-back from the
//     flash, or the staged `.denpod` re-verified on the volume — and records
//     nothing without it;
//   * eject is the helper's `eject`, with the workspace eject as fallback.
//
// The step order, the gates and every refusal live in the model, so a button
// being enabled is a drawing of a predicate, not the predicate itself.

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

struct InstallWizardView: View {
    @Environment(CompanionStore.self) var store
    @Environment(\.dismiss) private var dismiss

    @State var model = InstallWizardModel()

    // The device as detected, kept after a later step unmounts it: the monitor
    // correctly reports nothing mounted then, but prepare, flash and eject
    // still act on this disk.
    @State var detectedDevice: ConnectedDevice?
    @State var detectedSlice: String?
    @State var detectedEntryCount = 0
    /// The bus identity at detection, kept beside the model so the steps
    /// can re-find the same physical device (by USB serial) after a DFU
    /// reboot or re-enumeration moved its BSD disk name.
    @State var detectedUSBSerial: String?
    @State var detectedIsServiceMode = false
    @State var detectedAttachedName: String?

    @State var isWorking = false
    @State var errorText: String?
    @State var healthOutput: String?

    @State var dfuConfirmed = false
    @State var bootloaderImage: URL?
    @State var skipBootloaderFlash = false
    @State var dfuFlashResultText: String?
    /// True only when a DFU flash actually completed in this wizard with
    /// the currently chosen image. The skip checkbox withdraws its
    /// confirmation on uncheck only while this is false.
    @State var dfuFlashCompleted = false
    @State var bootloaderManifestStatus: String?
    @State var bootloaderManifestRefused = false

    /// The DFU/Recovery device on the USB bus right now, if any. A device
    /// in DFU mounts no volume, so this — not `connectedDevice` — is the
    /// evidence the DFU step can honestly act on.
    var attachedDFUDevice: AttachedDevice? {
        guard let attached = store.monitor.attachedDevice, attached.isDFU else {
            return nil
        }
        return attached
    }

    @State var firmwareImage: URL?
    @State var firmwarePackage: FirmwarePackage?
    @State var flashResultText: String?
    @State var verifyResultText: String?
    @State var ejectResultText: String?
    /// The `.denpod` package staged on the mounted volume at flash, and the
    /// staging proof sentence. Verification re-verifies this file on the
    /// volume; it is never a proof invented from the Mac-side copy alone.
    @State var stagedPackageURL: URL?
    @State var stagedProof: String?

    // Technical-details disclosures start collapsed (long mono hashes and
    // raw helper output are there when wanted, not the headline).
    @State var healthDetailsExpanded = false
    @State var flashDetailsExpanded = false
    @State var verifyDetailsExpanded = false
    @State var blockedDetailsExpanded = false
    @State var doneDetailsExpanded = false

    /// The release the bundled images belong to, falling back to the
    /// session's active manifest: bundled verification must hold the
    /// bundled bytes to the bundled manifest first.
    var effectiveManifest: UpdateManifest? {
        store.bundledManifest ?? store.activeManifest
    }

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
        .task {
            await detect()
            preselectBundledImages()
        }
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
                if model.step == .done {
                    Spacer()
                    Button("Close") {
                        dismiss()
                    }
                    .buttonStyle(.glassProminent)
                    .tint(store.accent.color)
                    .keyboardShortcut(.defaultAction)
                } else if model.isBlocked {
                    Spacer()
                    Button("Close") {
                        dismiss()
                    }
                    .buttonStyle(.glass)
                    .keyboardShortcut(.defaultAction)
                } else {
                    Button("Cancel") {
                        dismiss()
                    }
                    .buttonStyle(.glass)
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
                    .buttonStyle(.glassProminent)
                    .tint(store.accent.color)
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
                if detectedIsServiceMode || model.isServiceMode {
                    infoLine("Mode", "Service Mode")
                }
                if let serial = detectedUSBSerial ?? model.usbSerial {
                    infoLine("USB serial", serial)
                }
            } else if let attached = store.monitor.attachedDevice {
                infoLine("Device", attached.name)
                if attached.isDFU {
                    infoLine("Mode", "DFU/Recovery — no volume mounts in DFU, by design")
                } else if attached.isServiceMode {
                    infoLine("Mode", "Service Mode — volume not mounted")
                    Text("An unmounted Service Mode device is detected on the USB bus. The wizard can continue from here: the journal check names the HFS+ slice resolved from `diskutil`, prepare is skipped (there is no mounted first-install format on this path), and the firmware flash re-finds this device by its USB serial before writing.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .fixedSize(horizontal: false, vertical: true)
                }
                if !attached.bsdDisks.isEmpty {
                    infoLine("Disk", attached.bsdDisks.map { "/dev/\($0)" }.joined(separator: ", "))
                }
                if let serial = attached.serial ?? detectedUSBSerial {
                    infoLine("USB serial", serial)
                }
                if let slice = detectedSlice {
                    infoLine("Volume slice", slice)
                }
                infoLine("Volume", attached.isMounted ? "Mounted" : "Not mounted")
            } else if let name = detectedAttachedName {
                infoLine("Device", name)
                Text("No device is mounted or attached right now. Connect a DenPod with a cable.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                Text("No device connected. Connect a DenPod with a cable.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            Button("Refresh detection") {
                Task { await detect() }
            }
            .buttonStyle(.glass)
            .disabled(isWorking)
        }
    }

    func detect() async {
        store.monitor.startMonitoring()
        await store.refreshFromDevice()

        // Mounted first: the volume's own facts, plus the USB identity
        // behind its disk (serial, Service Mode) when the bus reports one.
        if let device = store.monitor.connectedDevice {
            let attachedMatch = attachedDevice(forDisk: device.bsdDisk,
                                               in: store.monitor.attachedDevice)
            detectedDevice = device
            detectedAttachedName = attachedMatch?.name
            detectedUSBSerial = attachedMatch?.serial
            detectedIsServiceMode = device.isServiceMode
                || attachedMatch?.isServiceMode == true
            // A superfloppy volume mounts as the whole disk itself (`disk7`,
            // no slice); the journal check names the whole disk then, which
            // the helper accepts. The BSD disk is the fallback either way.
            detectedSlice = mountedSlice(for: device.mountURL) ?? device.bsdDisk
            detectedEntryCount = store.deviceSnapshot.entries.count
            if let refusal = model.recordDetection(
                InstallWizardDetectFacts(
                    deviceName: device.name,
                    bsdDisk: device.bsdDisk,
                    boardID: device.boardID,
                    reportsNoLibrary: store.deviceSnapshot.entries.isEmpty,
                    usbSerial: attachedMatch?.serial,
                    isServiceMode: detectedIsServiceMode)) {
                errorText = refusal.message
            } else {
                errorText = nil
            }
            return
        }

        // Unmounted but attached — a Service Mode device whose volume need
        // not mount to be flashed. Resolve its whole disk (and, in Service
        // Mode, only the plist-verified HFS+ slice) through the repair
        // resolver, and record the serial so later steps re-find this
        // device by identity, not by a stale BSD number. Its library is
        // unknown while unmounted, so `reportsNoLibrary` stays false:
        // prepare is then the explicit already-prepared skip, never a
        // guessed-empty format.
        if let attached = store.monitor.attachedDevice, !attached.isDFU {
            detectedDevice = nil
            detectedAttachedName = attached.name
            detectedUSBSerial = attached.serial
            detectedIsServiceMode = attached.isServiceMode
            detectedEntryCount = 0
            let resolved = RepairTargetResolver.resolve(
                connected: nil,
                attached: attached,
                mountedSliceProvider: { mountedSlice(for: $0) },
                plistProvider: { wizardDiskutilListPlist(wholeDisk: $0) })
            if let resolved, let disk = resolved.bsdDisk {
                detectedSlice = resolved.bsdSlice
                if let refusal = model.recordDetection(
                    InstallWizardDetectFacts(
                        deviceName: resolved.name,
                        bsdDisk: disk,
                        boardID: 0,
                        reportsNoLibrary: false,
                        usbSerial: attached.serial ?? resolved.usbSerial,
                        isServiceMode: attached.isServiceMode)) {
                    errorText = refusal.message
                } else {
                    errorText = nil
                }
                return
            }
            detectedSlice = nil
            errorText = "The device is on the USB bus but no whole disk or HFS+ slice could be resolved for it, so there is nothing to check or install onto yet."
            return
        }

        detectedDevice = nil
        detectedSlice = nil
        detectedEntryCount = 0
        detectedUSBSerial = nil
        detectedIsServiceMode = false
        if store.monitor.attachedDevice != nil {
            errorText = "The device is on the USB bus but its volume is not mounted, so there is nothing to check or install onto yet."
        }
    }

    /// `diskutil list -plist /dev/<disk>` stdout for the repair resolver,
    /// or empty data when the listing cannot be read (its fallbacks then
    /// apply). The wizard's own copy of the Updates page's helper.
    private func wizardDiskutilListPlist(wholeDisk: String) -> Data {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/sbin/diskutil")
        process.arguments = ["list", "-plist", "/dev/\(wholeDisk)"]
        let stdout = Pipe()
        process.standardOutput = stdout
        process.standardError = FileHandle.nullDevice
        do {
            try process.run()
        } catch {
            return Data()
        }

        final class DataBox: @unchecked Sendable { var data = Data() }
        let box = DataBox()
        let group = DispatchGroup()
        let semaphore = DispatchSemaphore(value: 0)
        group.enter()
        DispatchQueue.global(qos: .utility).async {
            box.data = stdout.fileHandleForReading.readDataToEndOfFile()
            group.leave()
            semaphore.signal()
        }

        if semaphore.wait(timeout: .now() + 15) == .timedOut {
            if process.isRunning { process.terminate() }
            _ = group.wait(timeout: .now() + 1)
            if process.isRunning {
                kill(process.processIdentifier, SIGKILL)
                process.waitUntilExit()
            }
            return Data()
        }

        process.waitUntilExit()
        return process.terminationStatus == 0 ? box.data : Data()
    }

    /// Pre-select the bundled images for this device's mode, never
    /// overwriting a choice already made: the bundled `.ipod` bootloader,
    /// and the firmware image this mode installs — the `.part` for Service
    /// Mode / SD-card raw writes, the `.denpod` for a mounted Sync Mode
    /// device (staged over the cable, no raw sectors).
    func preselectBundledImages() {
        let bundled = BundledReleaseArtifacts.discover()
        if bootloaderImage == nil, let url = bundled.bootloaderURL {
            bootloaderImage = url
            Task { await verifyBootloaderSelection() }
        }
        preselectFirmwareImage(bundled: bundled)
    }

    func preselectFirmwareImage(bundled: BundledReleaseArtifacts? = nil) {
        guard firmwareImage == nil else { return }
        let bundled = bundled ?? BundledReleaseArtifacts.discover()
        let inMountedSyncMode = detectedDevice != nil
            && !detectedIsServiceMode && !model.isServiceMode
        firmwareImage = inMountedSyncMode
            ? (bundled.denpodURL ?? bundled.partURL ?? FirmwarePacker.defaultImage())
            : (bundled.partURL ?? bundled.denpodURL ?? FirmwarePacker.defaultImage())
    }

    /// The bundled/active manifest's word on the chosen bootloader, when
    /// the manifest carries a real (non-placeholder) bootloader digest:
    /// length and SHA-256 must match, or the DFU flash is refused here
    /// rather than by the device after the cable is in DFU.
    func verifyBootloaderSelection() async {
        bootloaderManifestStatus = nil
        bootloaderManifestRefused = false
        guard let image = bootloaderImage else { return }
        guard let manifest = effectiveManifest else {
            bootloaderManifestRefused = true
            bootloaderManifestStatus = "No bundled or active release manifest is available to check the bootloader against."
            return
        }
        if let refusal = DFUCompatibility.refusal(
            for: detectedDevice ?? store.monitor.connectedDevice, release: manifest) {
            bootloaderManifestRefused = true
            bootloaderManifestStatus = refusal.message
            return
        }
        do {
            switch try manifest.checkDownload(at: image, for: .bootloader) {
            case let .verified(hash):
                bootloaderManifestStatus = "Bootloader matches the release manifest (SHA-256 \(hash.hex.prefix(12))…)."
            case let .refused(.length(_, expected, actual)):
                bootloaderManifestRefused = true
                bootloaderManifestStatus = "Refused bootloader: \(actual) bytes, the release expects \(expected) bytes."
            case let .refused(.digest(_, expected, actual)):
                bootloaderManifestRefused = true
                bootloaderManifestStatus = "Refused bootloader: SHA-256 \(actual.hex.prefix(12))… does not match the release \(expected.hex.prefix(12))…."
            }
        } catch {
            bootloaderManifestRefused = true
            bootloaderManifestStatus = "The bootloader could not be checked against the release manifest: \(error.localizedDescription)"
        }
    }

    // MARK: - small pieces

    /// Long mono output (a SHA-256, raw `diskutil`/`fsck_hfs` text) behind a
    /// collapsed disclosure: available without shouting over the step.
    func technicalDetails(_ text: String,
                                  expanded: Binding<Bool>) -> some View {
        DisclosureGroup(isExpanded: expanded) {
            Text(text)
                .font(DenPodTheme.metaFont.monospacedDigit())
                .foregroundStyle(DenPodTheme.muted)
                .textSelection(.enabled)
                .fixedSize(horizontal: false, vertical: true)
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.vertical, 4)
        } label: {
            Text("Technical details")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
        }
    }

    func infoLine(_ label: String, _ value: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 16) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 96, alignment: .leading)
            Text(value)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .textSelection(.enabled)
        }
    }

    func removePackedTemporary(_ package: FirmwarePackage) {
        // A packed temporary is ours to remove; a `.part` the person chose is
        // theirs and stays where it is (the Updates page's own rule).
        if package.url != package.source {
            try? FileManager.default.removeItem(at: package.url)
        }
    }
}
