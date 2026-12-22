// DenPod companion — Card 1: Firmware Update.
//
// One primary action, chosen by the device's live mode:
//   * Mounted Sync Mode — stage the verified `.denpod` package on the
//     volume and eject; the DenPod verifies and flashes its inactive slot
//     itself on reboot. No administrator password, no raw disk.
//   * Service Mode (mounted or not) — unlock with a verified hardware
//     confirmation, then write the `.part` to the whole disk and relock.
//     A `.denpod` is never passed to the raw writer.
//   * Anything else — write to an SD card / external disk via the picker.
//
// "Check for Updates" sits beside the primary action, and everything
// developer-facing (bundled-build provenance, custom-image packing, the
// §7.8 flow catalog) lives in one collapsed disclosure.

import AppKit
import Foundation
import SwiftUI
import DenPodCompanion

struct DeviceUpdateCard: View {
    @Environment(CompanionStore.self) private var store

    var isReadingDevice: Bool = false

    @State private var bundledArtifacts: BundledReleaseArtifacts?
    @State private var hasLoadedBundled = false
    @State private var firmwareImage: URL?
    @State private var firmwarePackage: FirmwarePackage?
    @State private var firmwareTargetDisk: String?
    @State private var updateResult: String?
    @State private var updateResultIsError = false
    @State private var checkFeedback: String?
    @State private var checkFeedbackIsError = false
    @State private var isWorking = false
    @State private var isCheckingForUpdates = false
    @State private var showingFirmwareDiskSheet = false

    var body: some View {
        UpdatesChrome.settingsGroup("Firmware Update") {
            infoTable
            UpdatesChrome.divider()
            primaryAction
            checkForUpdatesRow
            advancedDisclosure
        }
        .task { await refreshBundledArtifacts() }
        .onChange(of: store.monitor.connectedDevice?.id) { _, _ in
            updateResult = nil
        }
        .sheet(isPresented: $showingFirmwareDiskSheet) {
            ExternalDiskPickerSheet(
                title: "Write Firmware to SD Card / Disk",
                message: "This writes the packed firmware image to the chosen disk's boot-record area and cannot be undone. The macOS startup disk is never offered.",
                confirmTitle: "Write Firmware") { disk in
                showingFirmwareDiskSheet = false
                Task { await writeFirmwareToChosenDisk(disk) }
            }
        }
    }

    // MARK: - info table

    private var infoTable: some View {
        VStack(alignment: .leading, spacing: 8) {
            UpdatesChrome.infoRow("Device", deviceNameText)
            UpdatesChrome.infoRow("Mode", modeText)
            UpdatesChrome.infoRow("Bootloader", bootloaderText)
            UpdatesChrome.infoRow("Firmware", firmwareText)
            UpdatesChrome.infoRow("Board", boardRowText)
            UpdatesChrome.infoRow("Bundled", bundledStatusText)
            if let firmwareTargetDisk {
                UpdatesChrome.infoRow("Last target", firmwareTargetDisk)
            }
        }
    }

    private var deviceNameText: String {
        store.monitor.connectedDevice?.name
            ?? store.monitor.attachedDevice?.name
            ?? "None connected"
    }

    private var modeText: String {
        if let device = store.monitor.connectedDevice {
            if device.isServiceMode {
                return store.serviceModeReadOnly
                    ? "Service Mode · Read-Only" : "Service Mode · Write Unlocked"
            }
            return "Mounted · Sync Mode"
        }
        if let attached = store.monitor.attachedDevice {
            if attached.isDFU { return "DFU / Recovery" }
            if attached.isServiceMode {
                return store.serviceModeReadOnly
                    ? "Service Mode · Read-Only (not mounted)"
                    : "Service Mode · Write Unlocked (not mounted)"
            }
            return "USB Connected (Not Mounted)"
        }
        return "No Device"
    }

    private var bootloaderText: String {
        guard let device = store.monitor.connectedDevice else { return "—" }
        let v = device.bootloaderVersion
        return (v.major == 0 && v.minor == 0 && v.patch == 0)
            ? "Not reported" : v.description
    }

    private var firmwareText: String {
        guard let device = store.monitor.connectedDevice else { return "—" }
        let v = device.version
        return (v.major == 0 && v.minor == 0 && v.patch == 0)
            ? "Not reported" : v.description
    }

    private var boardRowText: String {
        guard let device = store.monitor.connectedDevice else { return "—" }
        return device.boardID == 0 ? "Not reported" : boardText(device.boardID)
    }

    private var bundledStatusText: String {
        guard hasLoadedBundled else { return "Looking…" }
        if bundledArtifacts?.denpodURL != nil || bundledArtifacts?.partURL != nil {
            return "Bundled firmware ready"
        }
        return "No bundled firmware"
    }

    // MARK: - primary action

    @ViewBuilder
    private var primaryAction: some View {
        if isMountedSyncMode {
            syncModePrimary
        } else if store.isServiceMode {
            serviceModePrimary
        } else {
            manualPrimary
        }

        if let updateResult {
            Text(updateResult)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(updateResultIsError ? DenPodTheme.roomEmpty : store.accent.color)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    private var syncModePrimary: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Update Firmware") {
                    Task { await installFirmwareViaSyncMode() }
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(!canUseSyncModeUpdate || isWorking || isReadingDevice)
                .help(canUseSyncModeUpdate
                      ? "Stage the verified update on the DenPod and eject. It installs itself on reboot."
                      : "Needs a mounted DenPod in Sync Mode and an update package.")

                if isWorking {
                    ProgressView().controlSize(.small)
                }
            }

            if !canUseSyncModeUpdate {
                UpdatesChrome.helperText("Needs a mounted DenPod in Sync Mode and the bundled update package.")
            } else {
                UpdatesChrome.helperText("First time on an older build? Bootstrap once in Service Mode — after that, updates install from here.")
            }
        }
    }

    private var serviceModePrimary: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Unlock & Install Firmware") {
                    Task { await installFirmwareServiceMode() }
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(serviceModeDisk == nil || !canUseServiceImage || isWorking || isReadingDevice)
                .help(serviceModeHelp)

                if isWorking {
                    ProgressView().controlSize(.small)
                }
            }

            UpdatesChrome.helperText(serviceModeHelpText)
        }
    }

    private var manualPrimary: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Write Firmware to SD Card / Disk…") {
                    showingFirmwareDiskSheet = true
                }
                .buttonStyle(.glass)
                .disabled(isWorking || isReadingDevice)
                .help("Choose an external disk and write the firmware image to it.")

                if isWorking {
                    ProgressView().controlSize(.small)
                }
            }

            UpdatesChrome.helperText("For an iFlash/SD card in a reader. The Mac's startup disk is never offered.")
        }
    }

    // MARK: - check for updates

    private var checkForUpdatesRow: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Check for Updates") {
                    Task { await checkForUpdates() }
                }
                .buttonStyle(.glass)
                .disabled((store.monitor.connectedDevice == nil && store.monitor.attachedDevice == nil)
                          || isCheckingForUpdates || isWorking || isReadingDevice)
                .help(checkForUpdatesHelp)

                if isCheckingForUpdates || isReadingDevice {
                    ProgressView()
                        .controlSize(.small)
                    Text(isReadingDevice && !isCheckingForUpdates ? "Reading the device…" : "Checking…")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }

            if let checkFeedback {
                Text(checkFeedback)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(checkFeedbackIsError ? DenPodTheme.roomEmpty : store.accent.color)
                    .fixedSize(horizontal: false, vertical: true)
            } else if store.availableUpdate == nil {
                UpdatesChrome.helperText(checkForUpdatesHelp)
            }
        }
    }

    private var checkForUpdatesHelp: String {
        if store.monitor.connectedDevice == nil && store.monitor.attachedDevice == nil {
            return "Connect a DenPod to check for updates."
        }
        return "Compares this device with the current release. Nothing is downloaded or written."
    }

    private func checkForUpdates() async {
        isCheckingForUpdates = true
        defer { isCheckingForUpdates = false }
        await store.checkForUpdates()
        if let decision = store.availableUpdate,
           case .refused = decision {
            checkFeedback = store.statusMessage
            checkFeedbackIsError = true
        } else {
            checkFeedback = store.statusMessage
            checkFeedbackIsError = false
        }
    }

    // MARK: - advanced disclosure

    private var advancedDisclosure: some View {
        DisclosureGroup("Advanced — custom image & bundled build") {
            VStack(alignment: .leading, spacing: 14) {
                bundledRows
                UpdatesChrome.divider()
                customImageRow
                manualWriteRow
                flowCatalogSection
            }
            .padding(.top, 10)
        }
        .font(DenPodTheme.metaFont)
        .foregroundStyle(DenPodTheme.muted)
    }

    @ViewBuilder
    private var bundledRows: some View {
        if let bundled = bundledArtifacts {
            VStack(alignment: .leading, spacing: 8) {
                if let commit = bundled.gitCommit, !commit.isEmpty {
                    UpdatesChrome.infoRow("Build", String(commit.prefix(12)))
                }
                if let builtAt = bundled.builtAtUTC, !builtAt.isEmpty {
                    UpdatesChrome.infoRow("Built", builtAt)
                }
                bundledShortRow("Firmware package",
                                url: bundled.denpodURL,
                                name: BundledReleaseArtifacts.denpodFileName,
                                artifacts: bundled.artifacts)
                bundledShortRow("Firmware part",
                                url: bundled.partURL,
                                name: BundledReleaseArtifacts.partFileName,
                                artifacts: bundled.artifacts)
                bundledShortRow("Bootloader",
                                url: bundled.bootloaderURL,
                                name: BundledReleaseArtifacts.bootloaderFileName,
                                artifacts: bundled.artifacts)
            }
        } else if hasLoadedBundled {
            UpdatesChrome.helperText("No bundled build was found with this app.")
        } else {
            UpdatesChrome.helperText("Looking for the images bundled with this build…")
        }
    }

    private func bundledShortRow(
        _ label: String, url: URL?, name: String,
        artifacts: [String: BundledReleaseArtifacts.ArtifactInfo]
    ) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            UpdatesChrome.infoRow(label, url?.lastPathComponent ?? "Not bundled")
            if url != nil, let info = artifacts[name] {
                Text("\(bytesText(info.bytes)) · SHA-256 \(info.sha256.prefix(12))…")
                    .font(.system(size: 11.5, design: .monospaced))
                    .foregroundStyle(DenPodTheme.muted)
                    .textSelection(.enabled)
                    .padding(.leading, 112)
            }
        }
    }

    private var customImageRow: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button(firmwareImage == nil
                       ? "Choose Firmware Image…"
                       : "Choose Another Firmware…") {
                    chooseFirmwareImage()
                }
                .buttonStyle(.glass)
                .disabled(isWorking || isReadingDevice)
                .help("Choose a .denpod package, a packed firmware part, or an ELF to pack.")

                if let firmwareImage {
                    Text(firmwareImage.lastPathComponent)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                        .truncationMode(.middle)
                }
            }

            UpdatesChrome.helperText("A .denpod package installs in Sync Mode above. A packed part writes to a disk — a .denpod never does.")
        }
    }

    private var manualWriteRow: some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Button("Write Firmware to SD Card / Disk…") {
                showingFirmwareDiskSheet = true
            }
            .buttonStyle(.glass)
            .disabled(isWorking || isReadingDevice)
            .help("Choose an external disk and write the firmware image to it.")

            if let firmwareTargetDisk {
                Text("Last target: \(firmwareTargetDisk)")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        }
    }

    @ViewBuilder
    private var flowCatalogSection: some View {
        if let decision = store.availableUpdate {
            VStack(alignment: .leading, spacing: 10) {
                if case let .refused(refusal) = decision {
                    refusedText(refusal)
                }
                if let flow = decision.flow, flow != .none {
                    Text("This release: \(flowTitle(flow))")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                    VStack(alignment: .leading, spacing: 6) {
                        ForEach(Array(decision.steps.enumerated()), id: \.offset) { index, step in
                            HStack(alignment: .firstTextBaseline, spacing: 10) {
                                Text("\(index + 1).")
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                                    .frame(width: 18, alignment: .trailing)
                                Text(stepText(step))
                                    .font(DenPodTheme.infoFont)
                                    .foregroundStyle(DenPodTheme.ink)
                            }
                        }
                    }
                    conditionsView(decision.conditions)
                }
                flowCatalog(decision)
            }
        } else {
            UpdatesChrome.helperText("Run “Check for Updates” to see which update flow this release would use.")
        }
    }

    private func refusedText(_ refusal: UpdateRefusal) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("This release cannot be applied")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
            switch refusal {
            case let .wrongBoard(manifest, device):
                Text("The release is for board \(boardText(manifest)); the connected device reports \(boardText(device)).")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomEmpty)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private func flowCatalog(_ decision: UpdateDecision) -> some View {
        VStack(alignment: .leading, spacing: 10) {
            Text("Flows")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            ForEach(Self.flowCatalog) { description in
                let isActive = decision.flow == description.flow
                VStack(alignment: .leading, spacing: 4) {
                    HStack(alignment: .firstTextBaseline) {
                        Text(description.title)
                            .font(DenPodTheme.nameFont)
                        Spacer(minLength: 12)
                        if isActive {
                            Text("This release")
                                .font(DenPodTheme.metaFont)
                                .foregroundStyle(DenPodTheme.ink)
                        }
                    }
                    Text(description.steps.map(stepText).joined(separator: " → "))
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
                .padding(.vertical, 7)
                .padding(.leading, 12)
                .denPodSelectionMark(isSelected: isActive,
                                     accent: store.accent.color)
            }
        }
    }

    @ViewBuilder
    private func conditionsView(_ conditions: [UpdateCondition]) -> some View {
        if conditions.isEmpty {
            UpdatesChrome.helperText("No bootloader condition: this flow changes no bootloader.")
        } else {
            ForEach(Array(conditions.enumerated()), id: \.offset) { _, condition in
                switch condition {
                case let .bootloaderAcceptsPreviousFirmware(bootloader, previousFirmware):
                    Text("Bootloader \(bootloader.numberText) must accept firmware \(previousFirmware.numberText), the version on the device now.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        }
    }

    private struct FlowDescription: Identifiable, Sendable {
        let flow: UpdateFlow
        let title: String
        let steps: [UpdateStep]
        var id: UpdateFlow { flow }
    }

    private static let flowCatalog: [FlowDescription] = [
        FlowDescription(flow: .firmwareOnly, title: "Firmware only",
                        steps: [.installFirmware, .restart]),
        FlowDescription(flow: .bootloaderOnly, title: "Bootloader only",
                        steps: [.dfuBootloader]),
        FlowDescription(flow: .both, title: "Both",
                        steps: [.dfuBootloader, .installFirmware, .restart]),
    ]

    private func stepText(_ step: UpdateStep) -> String {
        switch step {
        case .dfuBootloader: return "DFU: flash the bootloader"
        case .installFirmware: return "Install the firmware"
        case .restart: return "Restart into the new firmware"
        }
    }

    private func flowTitle(_ flow: UpdateFlow) -> String {
        switch flow {
        case .none: return "None"
        case .firmwareOnly: return "Firmware only"
        case .bootloaderOnly: return "Bootloader only"
        case .both: return "Both"
        }
    }

    // MARK: - mode helpers

    private var isMountedSyncMode: Bool {
        guard let device = store.monitor.connectedDevice else { return false }
        return !device.isServiceMode
    }

    private var syncModeDenpodURL: URL? {
        if let firmwareImage,
           firmwareImage.pathExtension.lowercased() == "denpod" {
            return firmwareImage
        }
        return bundledArtifacts?.denpodURL
    }

    private var canUseSyncModeUpdate: Bool {
        isMountedSyncMode && syncModeDenpodURL != nil
    }

    private var serviceModeDisk: String? {
        if let device = store.monitor.connectedDevice,
           device.isServiceMode,
           let disk = device.bsdDisk,
           !FirmwareDisks.isSystemDisk(disk) {
            return disk
        }
        if let attached = store.monitor.attachedDevice,
           attached.isServiceMode, !attached.isDFU,
           let disk = attached.bsdDisks
               .map(DeviceSignature.rootDisk)
               .first(where: { RepairTargetResolver.isWholeDiskIdentifier($0)
                   && !FirmwareDisks.isSystemDisk($0) }) {
            return disk
        }
        return nil
    }

    private var canUseServiceImage: Bool {
        guard let firmwareImage else { return false }
        return firmwareImage.pathExtension.lowercased() != "denpod"
    }

    private var serviceModeHelp: String {
        if serviceModeDisk == nil {
            return "No Service Mode disk is identified yet."
        }
        if firmwareImage == nil {
            return "Choose a firmware part or ELF in Advanced below."
        }
        if !canUseServiceImage {
            return "A .denpod package installs in Sync Mode. Choose the bundled firmware part instead."
        }
        return "Unlock on the DenPod, then write the firmware part and relock."
    }

    private var serviceModeHelpText: String {
        if serviceModeDisk == nil {
            return "Connect the DenPod in Service Mode so its disk is identified."
        }
        if !canUseServiceImage {
            return "A .denpod package can't be written raw — the bundled firmware part is offered in Advanced."
        }
        return "Hold Centre on the DenPod when asked to confirm the unlock."
    }

    private func refreshBundledArtifacts() async {
        let discovered = await Task.detached(priority: .utility) {
            BundledReleaseArtifacts.discover()
        }.value
        bundledArtifacts = discovered
        hasLoadedBundled = true
        guard firmwareImage == nil else { return }
        let inSyncMode = store.monitor.connectedDevice.map { !$0.isServiceMode } ?? false
        firmwareImage = inSyncMode
            ? (discovered.denpodURL ?? discovered.partURL ?? FirmwarePacker.defaultImage())
            : (discovered.partURL ?? FirmwarePacker.defaultImage())
    }

    private func chooseFirmwareImage() {
        let panel = NSOpenPanel()
        panel.title = "Choose the firmware image"
        panel.prompt = "Choose"
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        panel.allowedContentTypes = UpdatesChrome.imageContentTypes(
            forExtensions: ["denpod", "elf", "part", "img"])
        guard panel.runModal() == .OK, let url = panel.url else { return }
        firmwareImage = url
        firmwarePackage = nil
        updateResult = nil
        updateResultIsError = false
    }

    private func setResult(_ text: String, isError: Bool) {
        updateResult = text
        updateResultIsError = isError
    }

    // MARK: - Sync Mode staging

    private func installFirmwareViaSyncMode() async {
        guard !isWorking else { return }
        guard let device = store.monitor.connectedDevice,
              !device.isServiceMode else {
            setResult("Sync Mode update needs a mounted DenPod in Sync Mode (not Service Mode).", isError: true)
            return
        }
        guard let packageURL = syncModeDenpodURL else {
            setResult("No update package is available. Choose one in Advanced, or use a build that bundles one.", isError: true)
            return
        }

        isWorking = true
        defer { isWorking = false }
        setResult("Verifying the update package…", isError: false)

        let inspected: FirmwareUpdatePackage
        do {
            inspected = try await Task.detached(priority: .userInitiated) {
                try FirmwareUpdatePackage.inspect(at: packageURL)
            }.value
        } catch {
            setResult("Update refused: \(error.localizedDescription)", isError: true)
            return
        }
        _ = inspected

        // A bundled package verifies against the bundled manifest, so feed
        // drift never blocks the image this build ships.
        let isBundled = packageURL == bundledArtifacts?.denpodURL
        var verifyRefusal: String?
        if let manifest = FirmwareVerification.preferredManifest(
            bundled: store.bundledManifest,
            active: store.activeManifest,
            isBundledFile: isBundled) {
            verifyRefusal = await Task.detached(priority: .userInitiated) {
                FirmwareUpdatePackage.verify(at: packageURL, against: manifest)
            }.value
        }
        if let verifyRefusal {
            setResult(verifyRefusal, isError: true)
            return
        }

        let staged: StagedUpdate
        do {
            staged = try await Task.detached(priority: .userInitiated) {
                try FirmwareUpdatePackage.stage(from: packageURL,
                                                toVolume: device.mountURL)
            }.value
        } catch {
            setResult("Update refused: \(error.localizedDescription)", isError: true)
            return
        }
        _ = staged

        // Preserve the device's current report while the update is staged;
        // the manifest must not claim the new firmware before it runs.
        store.writeDeviceJSONToConnectedDevice()

        let ejected = await ejectDevice(device: device)
        if ejected {
            setResult("Update staged. The DenPod is ejecting and will install the new firmware on reboot — keep the cable connected until it restarts.", isError: false)
        } else {
            setResult("Update staged, but the DenPod could not be ejected automatically. Eject it cleanly (Finder or Disk Utility), then reconnect — it installs on reboot.", isError: false)
        }
    }

    private func ejectDevice(device: ConnectedDevice) async -> Bool {
        if let disk = device.bsdDisk, !FirmwareDisks.isSystemDisk(disk) {
            let eject = await DenPodHelperRunner.run(["eject", disk])
            if eject.ok { return true }
        }
        return await MainActor.run { () -> Bool in
            do {
                try NSWorkspace.shared.unmountAndEjectDevice(at: device.mountURL)
                return true
            } catch {
                return false
            }
        }
    }

    // MARK: - Service Mode / raw disk writes

    private func installFirmwareServiceMode() async {
        guard !isWorking else { return }
        guard let disk = serviceModeDisk else {
            setResult("No Service Mode disk is identified yet.", isError: true)
            return
        }
        guard let image = firmwareImage else {
            setResult("Choose a firmware part or ELF in Advanced below.", isError: true)
            return
        }
        if image.pathExtension.lowercased() == "denpod" {
            setResult("A .denpod package installs in Sync Mode, never by raw sectors. The bundled firmware part is offered in Advanced instead.", isError: true)
            if let part = bundledArtifacts?.partURL {
                firmwareImage = part
            }
            return
        }

        isWorking = true
        defer { isWorking = false }

        let package: FirmwarePackage
        do {
            package = try await FirmwarePacker.prepare(image)
            firmwarePackage = package
        } catch {
            setResult("The firmware image could not be prepared: \(error.localizedDescription)", isError: true)
            return
        }
        await writeFirmware(package, to: disk)
    }

    private func writeFirmwareToChosenDisk(_ disk: String) async {
        guard !isWorking else { return }

        // Refuse a .denpod for a raw disk write BEFORE anything is unmounted,
        // and offer the bundled .part in its place.
        if let image = firmwareImage,
           image.pathExtension.lowercased() == "denpod" {
            setResult("A .denpod package can't be written raw to a disk. It installs in Sync Mode above — or use the bundled firmware part instead.", isError: true)
            if let part = bundledArtifacts?.partURL {
                firmwareImage = part
                firmwarePackage = nil
            }
            return
        }

        isWorking = true
        defer { isWorking = false }

        let package: FirmwarePackage
        if let existing = firmwarePackage {
            package = existing
        } else if let image = firmwareImage {
            do {
                package = try await FirmwarePacker.prepare(image)
                firmwarePackage = package
            } catch {
                setResult("The firmware image could not be prepared: \(error.localizedDescription)", isError: true)
                return
            }
        } else {
            setResult("Choose a firmware image in Advanced before writing to a disk.", isError: true)
            return
        }

        await writeFirmware(package, to: disk)
    }

    /// The shared raw-write path: verify, unlock (verified, never blind),
    /// claim, write, relock. Callers have already refused `.denpod`.
    private func writeFirmware(_ package: FirmwarePackage, to disk: String) async {
        guard !FirmwareDisks.isSystemDisk(disk) else {
            setResult("Refusing to write the macOS startup disk.", isError: true)
            return
        }
        guard package.url.pathExtension.lowercased() != "denpod",
              package.source.pathExtension.lowercased() != "denpod" else {
            setResult("A .denpod package can't be written raw to a disk. Use the bundled firmware part instead.", isError: true)
            if let part = bundledArtifacts?.partURL {
                firmwareImage = part
                firmwarePackage = nil
            }
            return
        }

        let wholeDiskKnown = await Task.detached(priority: .userInitiated) {
            isWholeDiskLayout(for: disk)
        }.value
        let facts = rawDiskFacts(forDisk: disk,
                                 attached: store.monitor.attachedDevice,
                                 wholeDiskLayoutKnown: wholeDiskKnown)
        if let refusal = RawDiskSafety.refusalMessage(for: facts) {
            setResult(refusal, isError: true)
            return
        }

        let isBundled = package.source == bundledArtifacts?.partURL
        var verifyRefusal: String?
        if let manifest = FirmwareVerification.preferredManifest(
            bundled: store.bundledManifest,
            active: store.activeManifest,
            isBundledFile: isBundled) {
            verifyRefusal = await Task.detached(priority: .userInitiated) {
                FirmwareVerification.verifyFirmwarePart(at: package.url, against: manifest)
            }.value
        }
        if let verifyRefusal {
            setResult(verifyRefusal, isError: true)
            return
        }

        // A read-only Service Mode disk refuses the raw write at the device:
        // request the unlock and verify the outcome BEFORE touching the
        // disk. `.awaitingHardwareConfirm` means stop — never write blindly
        // into a read-only disk.
        let needsUnlock = store.isServiceMode && store.serviceModeReadOnly
            && disk == serviceModeDisk
        if needsUnlock {
            setResult("Hold Centre on the DenPod to confirm the write unlock…", isError: false)
            let outcome = await store.requestServiceWriteUnlock()
            guard outcome == .unlocked || !store.serviceModeReadOnly else {
                setResult("Write unlock is still waiting for Centre on the DenPod. Nothing was written — press Unlock & Install again and hold Centre while it asks.", isError: true)
                return
            }
            try? await Task.sleep(nanoseconds: 300_000_000)
        }

        // Claim the whole disk first: writing raw sectors under a mounted
        // volume is the failure this step exists to prevent.
        let unmount = await DenPodHelperRunner.run(["unmount", disk])
        guard unmount.ok else {
            if needsUnlock { await store.relockServiceMode() }
            setResult("The disk could not be claimed before the write: \(unmount.displayText)", isError: true)
            return
        }

        setResult("Writing firmware…", isError: false)
        let outcome = await DenPodHelperRunner.run([
            "install-firmware",
            disk,
            package.url.path,
            String(FirmwarePacker.seekSectors),
        ])

        if needsUnlock {
            await store.relockServiceMode()
        }
        guard outcome.ok else {
            setResult("The firmware was not written: \(outcome.displayText)", isError: true)
            return
        }

        firmwareTargetDisk = disk
        firmwarePackage = nil
        if package.url != package.source {
            try? FileManager.default.removeItem(at: package.url)
        }
        store.writeDeviceJSONToConnectedDevice()
        setResult("Firmware installed. The DenPod restarts into the new firmware — keep the cable connected until it does.", isError: false)
    }
}
