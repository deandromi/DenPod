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
    @Environment(CompanionStore.self) private var store
    @Environment(\.dismiss) private var dismiss

    @State private var model = InstallWizardModel()

    // The device as detected, kept after a later step unmounts it: the monitor
    // correctly reports nothing mounted then, but prepare, flash and eject
    // still act on this disk.
    @State private var detectedDevice: ConnectedDevice?
    @State private var detectedSlice: String?
    @State private var detectedEntryCount = 0
    /// The bus identity at detection, kept beside the model so the steps
    /// can re-find the same physical device (by USB serial) after a DFU
    /// reboot or re-enumeration moved its BSD disk name.
    @State private var detectedUSBSerial: String?
    @State private var detectedIsServiceMode = false
    @State private var detectedAttachedName: String?

    @State private var isWorking = false
    @State private var errorText: String?
    @State private var healthOutput: String?

    @State private var dfuConfirmed = false
    @State private var bootloaderImage: URL?
    @State private var skipBootloaderFlash = false
    @State private var dfuFlashResultText: String?
    /// True only when a DFU flash actually completed in this wizard with
    /// the currently chosen image. The skip checkbox withdraws its
    /// confirmation on uncheck only while this is false.
    @State private var dfuFlashCompleted = false
    @State private var bootloaderManifestStatus: String?
    @State private var bootloaderManifestRefused = false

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
    /// The `.denpod` package staged on the mounted volume at flash, and the
    /// staging proof sentence. Verification re-verifies this file on the
    /// volume; it is never a proof invented from the Mac-side copy alone.
    @State private var stagedPackageURL: URL?
    @State private var stagedProof: String?

    // Technical-details disclosures start collapsed (long mono hashes and
    // raw helper output are there when wanted, not the headline).
    @State private var healthDetailsExpanded = false
    @State private var flashDetailsExpanded = false
    @State private var verifyDetailsExpanded = false
    @State private var blockedDetailsExpanded = false
    @State private var doneDetailsExpanded = false

    /// The release the bundled images belong to, falling back to the
    /// session's active manifest: bundled verification must hold the
    /// bundled bytes to the bundled manifest first.
    private var effectiveManifest: UpdateManifest? {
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

    private func detect() async {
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
    private func preselectBundledImages() {
        let bundled = BundledReleaseArtifacts.discover()
        if bootloaderImage == nil, let url = bundled.bootloaderURL {
            bootloaderImage = url
            Task { await verifyBootloaderSelection() }
        }
        preselectFirmwareImage(bundled: bundled)
    }

    private func preselectFirmwareImage(bundled: BundledReleaseArtifacts? = nil) {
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
    private func verifyBootloaderSelection() async {
        bootloaderManifestStatus = nil
        bootloaderManifestRefused = false
        guard let image = bootloaderImage else { return }
        guard let manifest = effectiveManifest else {
            bootloaderManifestRefused = true
            bootloaderManifestStatus = "No bundled or active release manifest is available to check the bootloader against."
            return
        }
        if let device = detectedDevice ?? store.monitor.connectedDevice,
           device.version != manifest.firmware.version || device.isServiceMode {
            bootloaderManifestRefused = true
            bootloaderManifestStatus = "Update and confirm the firmware before changing the bootloader."
            return
        }
        guard manifest.offersBootloader else {
            bootloaderManifestRefused = true
            bootloaderManifestStatus = "This release does not offer a hardware-tested bootloader."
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
                .buttonStyle(.glass)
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
                technicalDetails(healthOutput, expanded: $healthDetailsExpanded)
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
        // All three texts, combined once: stdout, stderr and the runner's
        // displayText (which precedence-merges them) — classified from the
        // combination, so a refusal carried on any stream is seen.
        let combined = InstallWizardModel.combinedDiagnosticOutput(
            stdout: outcome.stdout,
            stderr: outcome.stderr,
            displayText: outcome.displayText)
        healthOutput = combined.isEmpty ? outcome.displayText : combined

        // Only a volume failure is the dirty-journal stop. A helper refusal
        // — a malformed identifier, a missing executable, a cancelled
        // authorisation — is reported as itself and the step can be retried;
        // it must not trap the wizard as "dirty journal forever".
        switch InstallWizardModel.classifyHealthCheck(
            ok: outcome.ok, exitCode: outcome.exitCode,
            stdout: outcome.stdout, stderr: outcome.stderr,
            displayText: outcome.displayText) {
        case .verified:
            if let refusal = model.recordHealthVerified(detail: combined) {
                errorText = refusal.message
            }
        case .dirtyJournal:
            _ = model.recordDirtyJournal(detail: combined)
        case .helperError(let detail):
            errorText = "The journal check could not run (\(detail)). "
                + "This is a helper problem, not a dirty journal — check the "
                + "helper installation and run the check again."
        }
    }

    // MARK: - prepare (the §8.8 sheet itself, embedded)

    @ViewBuilder
    private var prepareContent: some View {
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
                   RawDiskSafety.assess(rawDiskFacts(
                    forDisk: disk,
                    attached: store.monitor.attachedDevice,
                    wholeDiskLayoutKnown: device.isServiceMode)) == .shroudedSyncLUN {
                    VStack(alignment: .leading, spacing: 8) {
                        Text("Format unavailable over this connection")
                            .font(DenPodTheme.nameFont)
                            .foregroundStyle(DenPodTheme.ink)
                        Text(RawDiskSafety.shroudedLUNRefusalMessage)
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
                .buttonStyle(.glass)
                .disabled(isWorking)

                if let bootloaderImage {
                    Text(bootloaderImage.lastPathComponent)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                        .truncationMode(.middle)
                }
            }

            if let bootloaderManifestStatus {
                Text(bootloaderManifestStatus)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(bootloaderManifestRefused ? DenPodTheme.ink : DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Flash Bootloader via DFU") {
                    Task { await flashBootloaderViaDFU() }
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(attachedDFUDevice == nil || bootloaderImage == nil
                          || bootloaderManifestRefused || isWorking)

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
            } else if bootloaderManifestRefused {
                Text("The chosen bootloader does not match the release manifest above, so the DFU flash is refused until a matching image is chosen.")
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
                    } else if !dfuFlashCompleted {
                        // Withdrawing the skip withdraws its confirmation,
                        // unless a DFU flash actually completed — that
                        // stands on its own result, not on the checkbox.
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
        .onAppear {
            // Pre-select the bundled bootloader on arrival (never
            // overwriting a person's choice) and hold it to the manifest.
            if bootloaderImage == nil {
                bootloaderImage = BundledReleaseArtifacts.discover().bootloaderURL
            }
            if bootloaderImage != nil {
                Task { await verifyBootloaderSelection() }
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
        // A new image is a new flash: any completion recorded against the
        // old one no longer stands, and neither does its confirmation
        // (unless the skip is what confirms DFU).
        dfuFlashCompleted = false
        if !skipBootloaderFlash {
            dfuConfirmed = false
            _ = model.recordDFUConfirmed(false)
        }
        Task { await verifyBootloaderSelection() }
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
        await verifyBootloaderSelection()
        guard !bootloaderManifestRefused else {
            dfuFlashResultText = bootloaderManifestStatus
                ?? "The bootloader does not match the release manifest, so no DFU flash was attempted."
            return
        }

        isWorking = true
        errorText = nil
        defer { isWorking = false }

        let outcome = await DenPodHelperRunner.run(["dfu-flash", image.path])
        if outcome.ok {
            dfuFlashResultText = "Bootloader flashed to \(dfu.name) (Apple 0x05AC:0x\(String(format: "%04X", dfu.productID))) from \(image.lastPathComponent). The device is no longer in DFU for the firmware step that follows."
            dfuFlashCompleted = true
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
        let facts = rawDiskFacts(forDisk: disk,
                                 attached: store.monitor.attachedDevice,
                                 wholeDiskLayoutKnown: isServiceFlashContext)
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

    private var ejectContent: some View {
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

    // MARK: - small pieces

    /// Long mono output (a SHA-256, raw `diskutil`/`fsck_hfs` text) behind a
    /// collapsed disclosure: available without shouting over the step.
    private func technicalDetails(_ text: String,
                                  expanded: Binding<Bool>) -> some View {
        DisclosureGroup(isExpanded: expanded) {
            Text(text)
                .font(.system(size: 11.5, design: .monospaced))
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

    private func infoLine(_ label: String, _ value: String) -> some View {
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

    private func removePackedTemporary(_ package: FirmwarePackage) {
        // A packed temporary is ours to remove; a `.part` the person chose is
        // theirs and stays where it is (the Updates page's own rule).
        if package.url != package.source {
            try? FileManager.default.removeItem(at: package.url)
        }
    }
}
