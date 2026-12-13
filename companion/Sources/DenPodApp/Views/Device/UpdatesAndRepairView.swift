// DenPod companion — §7.8's updates, §8.7's repair, and §8.8's one format.
//
// Three things share this page because they are the only places the companion is
// allowed to touch the device's software or its disk:
//
//   * **Updates** are §7.8's three flows. The decision is computed by the
//     companion's own `UpdateManifest.decision(for:)` and arrives here as
//     `UpdateDecision`; this file draws it and never re-derives it. All three
//     flows are shown together, because a person comparing "firmware only" with
//     "both" should see why the joint flow asks for DFU. When the decision
//     carries `UpdateCondition.bootloaderAcceptsPreviousFirmware`, the two
//     versions are printed as the sentence §7.8 requires, not hidden in a log.
//   * **Repair** is §8.7's five steps, in that order and no other. Step 2 is the
//     gate: the repair button is disabled until a raw image of the whole disk has
//     been written and read back identically. That is what makes a bad repair
//     undo-able instead of permanent, so the gate is drawn, not just enforced.
//   * **First-install format** is §8.8's single exception. It is reachable only
//     through its own sheet, only for a device that reports no library, and only
//     after a verified raw image, a checkbox and the exact device name. The
//     button's enablement is the whole promise; a format that can be reached
//     without those three is a bug in this file.
//
// The privileged commands go through §7.9's helper executable, which owns the
// fixed allowlist. This file never builds a shell string: it passes an argv array
// to `DenPodHelper` and reads the one JSON object the helper prints. The app has
// no root, so a helper that has not been installed as a privileged tool reports
// its refusal here rather than pretending the command ran.
//
// §5's museum rules own the content: pure `#FFFFFF`, ink `#14120E`, muted
// `#6E6559`, 1 px block hairlines, no cards, shadows, gradients or glass. The
// accent appears once per screen at most — the active flow's selection mark.

import AppKit
import CryptoKit
import Darwin
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

public struct UpdatesAndRepairView: View {
    @Environment(CompanionStore.self) private var store

    // The repair keeps its own snapshot of the device. Step 1 unmounts the
    // volume, which makes `monitor.connectedDevice` nil by design; the repair
    // must still know which disk it claimed and which slice it is repairing.
    @State private var repairTarget: RepairTarget?
    @State private var claimedDisk = false
    @State private var rawImage: VerifiedRawImage?
    @State private var repairOutcome: RepairOutcome?
    @State private var repairError: String?

    @State private var bootloaderImage: URL?
    @State private var bootloaderFlashed = false
    @State private var updateResult: String?

    // §7.8's firmware step. The image is chosen or detected once; the packed
    // `.part` is kept so the same bytes go to a second target without a second
    // pack, and the target disk is remembered only after a write succeeded.
    @State private var firmwareImage: URL?
    @State private var firmwarePackage: FirmwarePackage?
    @State private var firmwareTargetDisk: String?
    @State private var showingFirmwareDiskSheet = false

    @State private var isWorking = false
    @State private var isCheckingForUpdates = false

    @State private var hasReadDevice = false
    @State private var isReadingDevice = false

    @State private var showingPrepareSheet = false
    @State private var formatTarget: ConnectedDevice?

    @State private var showingInstallWizard = false

    @State private var bundledArtifacts: BundledReleaseArtifacts?
    @State private var journalCheckText: String?
    @State private var showingRepairDiskSheet = false

    public init() {}

    public var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                header
                installWizardEntry
                bundledSection
                updatesSection
                repairSection
                firstInstallSection
            }
            .frame(maxWidth: 860, alignment: .leading)
            .padding(.horizontal, 36)
            .padding(.vertical, 32)
            .frame(maxWidth: .infinity, alignment: .center)
        }
        .background(DenPodTheme.canvas)
        .task(id: store.monitor.connectedDevice?.id ?? store.monitor.attachedDevice?.name) {
            await readDevice()
        }
        .onChange(of: store.availableUpdate) { _, _ in
            bootloaderFlashed = false
            updateResult = nil
        }
        .onChange(of: store.isSyncing) { _, isSyncing in
            if isSyncing {
                hasReadDevice = false
            } else {
                Task { await readDevice() }
            }
        }
        .sheet(isPresented: $showingPrepareSheet) {
            if let target = formatTarget {
                let attached = attachedDevice(forDisk: target.bsdDisk,
                                              in: store.monitor.attachedDevice)
                PrepareNewDeviceSheet(
                    device: target,
                    manifestBoardID: store.activeManifest?.boardID,
                    manifestVersion: store.activeManifest?.firmware.version.numberText,
                    manifestBootloader: store.activeManifest?.bootloader.version.numberText,
                    attachedUSBProductName: attached?.name,
                    attachedUSBVendorID: attached?.vendorID,
                    attachedUSBProductID: attached?.productID)
            }
        }
        .sheet(isPresented: $showingInstallWizard) {
            InstallWizardView()
        }
        .sheet(isPresented: $showingFirmwareDiskSheet) {
            FirmwareDiskPickerSheet { disk in
                showingFirmwareDiskSheet = false
                Task { await writeFirmwareToChosenDisk(disk) }
            }
        }
        .sheet(isPresented: $showingRepairDiskSheet) {
            RepairDiskPickerSheet { disk in
                showingRepairDiskSheet = false
                selectRepairDisk(disk)
            }
        }
        .onChange(of: repairPresenceKey) { _, _ in
            refreshBundledArtifacts()
            syncRepairTarget()
        }
        .onAppear {
            refreshBundledArtifacts()
        }
    }

    /// The page needs two things the window does not do for it: the monitor has
    /// to be running, and the store's snapshot has to be read before the
    /// first-install gate can believe "empty". A volume that has not been read is
    /// not evidence, so the gate stays closed until this returns.
    private func readDevice() async {
        store.monitor.startMonitoring()
        let id = store.monitor.connectedDevice?.id
        isReadingDevice = true
        await store.refreshFromDevice()
        guard !Task.isCancelled,
              store.monitor.connectedDevice?.id == id else { return }
        syncRepairTarget()
        hasReadDevice = store.monitor.connectedDevice != nil && !store.isSyncing
        isReadingDevice = false
    }

    // MARK: - header

    private var header: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Device")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            Text("Updates & Repair")
                .font(DenPodTheme.displayFont)
                .foregroundStyle(DenPodTheme.ink)

            Text(headerSubtitle)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            if let status = store.statusMessage, !status.isEmpty {
                Text(status)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.bottom, 20)
        .denPodBlockHairline()
    }

    /// The one guided path: detect → journal check → format → DFU → flash →
    /// verify → eject, over the same gates and helper commands as the sections
    /// below. The step order and gates live in `InstallWizardModel`
    /// (State/InstallWizard.swift); this button only presents it.
    private var installWizardEntry: some View {
        VStack(alignment: .leading, spacing: 8) {
            Button("Install DenPod on a device…") {
                showingInstallWizard = true
            }
            .disabled(isWorking || isReadingDevice)

            Text("One guided pass: detect the device, check its journal read-only, prepare it, confirm DFU, flash the verified firmware part, verify, and eject. A dirty journal stops the wizard; it never repairs or formats past a failed check.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.bottom, 20)
        .denPodBlockHairline()
    }

    private var headerSubtitle: String {
        if let device = store.monitor.connectedDevice {
            return "\(device.name) · board \(boardText(device.boardID))"
        }
        if let attached = store.monitor.attachedDevice {
            return "\(attached.name) · USB connected (volume not mounted)"
        }
        return "No device connected. Connect a DenPod with a cable."
    }

    // MARK: - updates (§7.8)

    private var updatesSection: some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Updates")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            if let device = store.monitor.connectedDevice {
                deviceVersions(device)
            } else if let attached = store.monitor.attachedDevice {
                VStack(alignment: .leading, spacing: 6) {
                    infoLine("Device", attached.name)
                    if let bsdDisk = attached.bsdDisks.first {
                        infoLine("Disk", "/dev/\(bsdDisk)")
                    }
                    infoLine("Volume", "Not mounted")
                }
            } else {
                Text("Connect a DenPod to check for updates.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            HStack(spacing: 12) {
                Button("Check for Updates") {
                    Task { await checkForUpdates() }
                }
                .disabled((store.monitor.connectedDevice == nil && store.monitor.attachedDevice == nil)
                          || isCheckingForUpdates || isWorking || isReadingDevice)

                if isCheckingForUpdates {
                    ProgressView()
                        .controlSize(.small)
                }

                if isReadingDevice {
                    ProgressView()
                        .controlSize(.small)
                    Text("Reading the device…")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }

            if canUseSyncModeUpdate {
                VStack(alignment: .leading, spacing: 6) {
                    Button("Update Firmware via Sync Mode (No Admin Required)") {
                        Task { await installFirmwareViaSyncMode() }
                    }
                    .disabled(isWorking || isReadingDevice)

                    Text("Stages the verified dual-slot .denpod package at .denpod/update.denpod on the mounted volume, then ejects the DenPod. On reboot the DenPod verifies the Ed25519 signatures and payload hash itself, flashes its inactive A/B slot, and starts the new firmware automatically — no administrator password and no raw-disk access.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }

            if let decision = store.availableUpdate {
                updateDecision(decision)
            } else {
                Text("The startup check compares the device's board and versions with the release the app has. It never downloads or writes anything by itself.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.bottom, 24)
        .denPodBlockHairline()
    }

    /// The facts whose change re-resolves the repair target and refreshes
    /// the bundled-images panel: the mounted device, and the USB-attached
    /// device (name, mounted state, disks, Service Mode) behind it. An
    /// unmounted E-08 DenPod changes this key the moment it enumerates, so
    /// its repair target appears without a manual refresh.
    private var repairPresenceKey: String {
        [
            store.monitor.connectedDevice?.id ?? "",
            store.monitor.attachedDevice?.name ?? "",
            String(store.monitor.attachedDevice?.isMounted ?? false),
            store.monitor.attachedDevice?.bsdDisks.joined(separator: ",") ?? "",
            String(store.monitor.attachedDevice?.isServiceMode ?? false),
        ].joined(separator: "|")
    }

    private var bundledSection: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text("Bundled in this Companion Build")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            if let bundled = bundledArtifacts {
                if let commit = bundled.gitCommit, !commit.isEmpty {
                    infoLine("Build commit", String(commit.prefix(12)))
                }
                if let builtAt = bundled.builtAtUTC, !builtAt.isEmpty {
                    infoLine("Built", builtAt)
                }
                bundledLine("Firmware update (.denpod)",
                            url: bundled.denpodURL,
                            name: BundledReleaseArtifacts.denpodFileName,
                            artifacts: bundled.artifacts)
                bundledLine("Firmware part (.part)",
                            url: bundled.partURL,
                            name: BundledReleaseArtifacts.partFileName,
                            artifacts: bundled.artifacts)
                bundledLine("Firmware binary (.bin)",
                            url: bundled.firmwareBinURL,
                            name: BundledReleaseArtifacts.firmwareBinFileName,
                            artifacts: bundled.artifacts)
                bundledLine("Bootloader (.ipod)",
                            url: bundled.bootloaderURL,
                            name: BundledReleaseArtifacts.bootloaderFileName,
                            artifacts: bundled.artifacts)
                bundledLine("Update manifest",
                            url: bundled.updateManifestURL,
                            name: BundledReleaseArtifacts.bundledManifestFileName,
                            artifacts: bundled.artifacts)
            } else {
                Text("Looking for the images bundled with this build…")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        }
        .padding(.bottom, 24)
        .denPodBlockHairline()
    }

    private func bundledLine(_ label: String, url: URL?, name: String,
                             artifacts: [String: BundledReleaseArtifacts.ArtifactInfo]) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            infoLine(label, url?.lastPathComponent ?? "Not bundled")
            if let url {
                Text(url.path)
                    .font(.system(size: 11.5, design: .monospaced))
                    .foregroundStyle(DenPodTheme.muted)
                    .textSelection(.enabled)
                    .lineLimit(1)
                    .truncationMode(.middle)
                if let info = artifacts[name] {
                    Text("SHA-256 \(info.sha256.prefix(16))… · \(bytesText(info.bytes))")
                        .font(.system(size: 11.5, design: .monospaced))
                        .foregroundStyle(DenPodTheme.muted)
                        .textSelection(.enabled)
                }
            }
        }
    }

    /// Re-discover the bundled images and pre-select them: the `.denpod`
    /// package in Sync Mode (where it installs with no admin), otherwise the
    /// `.part` (or the workspace ELF), and the bundled `.ipod` bootloader.
    /// A person's own earlier choice is never overwritten.
    private func refreshBundledArtifacts() {
        bundledArtifacts = BundledReleaseArtifacts.discover()
        guard let bundled = bundledArtifacts else { return }
        if firmwareImage == nil {
            let inSyncMode = store.monitor.connectedDevice.map { !$0.isServiceMode } ?? false
            firmwareImage = inSyncMode
                ? (bundled.denpodURL ?? bundled.partURL ?? FirmwarePacker.defaultImage())
                : (bundled.partURL ?? FirmwarePacker.defaultImage())
        }
        if bootloaderImage == nil {
            bootloaderImage = bundled.bootloaderURL
        }
    }

    /// True when a mounted DenPod in Sync Mode (not Service Mode) can take a
    /// staged `.denpod` update over the cable.
    private var isMountedSyncModeDevice: Bool {
        guard let device = store.monitor.connectedDevice else { return false }
        return !device.isServiceMode
    }

    /// The `.denpod` package a Sync Mode update would stage: the person's
    /// selection when it is one, else the bundled package.
    private var syncModeDenpodURL: URL? {
        if let firmwareImage,
           firmwareImage.pathExtension.lowercased() == "denpod" {
            return firmwareImage
        }
        return bundledArtifacts?.denpodURL
    }

    private var canUseSyncModeUpdate: Bool {
        isMountedSyncModeDevice
            && store.monitor.connectedDevice?.bsdDisk != nil
            && syncModeDenpodURL != nil
    }

    private func deviceVersions(_ device: ConnectedDevice) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            infoLine("Board", boardText(device.boardID))
            infoLine("Bootloader", device.bootloaderVersion.description)
            infoLine("Firmware", device.version.description)
        }
    }

    @ViewBuilder
    private func updateDecision(_ decision: UpdateDecision) -> some View {
        if case let .refused(refusal) = decision {
            refusedView(refusal)
        }

        flowCatalog(decision)

        if let flow = decision.flow, flow != .none {
            activeFlow(decision: decision, flow: flow)
        }
    }

    private func refusedView(_ refusal: UpdateRefusal) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("This release cannot be applied")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
            switch refusal {
            case let .wrongBoard(manifest, device):
                Text("The release is for board \(boardText(manifest)); the connected device reports \(boardText(device)). The safety check rejected the mismatch.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    /// All three of §7.8's flows, always together once a decision exists. The one
    /// this release would run carries the selection mark; the others stay visible
    /// so the person can see what DFU is for before agreeing to it.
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

    private func activeFlow(decision: UpdateDecision, flow: UpdateFlow) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("This release: \(flowTitle(flow))")
                .font(DenPodTheme.headingFont)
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

            if decision.steps.contains(.dfuBootloader) {
                dfuGuide(flow: flow)
            }

            runControls(decision: decision, flow: flow)

            if let updateResult {
                Text(updateResult)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.top, 8)
    }

    @ViewBuilder
    private func conditionsView(_ conditions: [UpdateCondition]) -> some View {
        if conditions.isEmpty {
            Text("No bootloader condition: this flow changes no bootloader.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
        } else {
            ForEach(Array(conditions.enumerated()), id: \.offset) { _, condition in
                conditionText(condition)
            }
        }
    }

    @ViewBuilder
    private func conditionText(_ condition: UpdateCondition) -> some View {
        switch condition {
        case let .bootloaderAcceptsPreviousFirmware(bootloader, previousFirmware):
            Text("Condition: bootloader \(bootloader.numberText) must accept firmware \(previousFirmware.numberText), the version on the device now. Between the flash and the install the device runs that firmware under the new bootloader.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    private func dfuGuide(flow: UpdateFlow) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("DFU")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            Text("The bootloader is flashed over DFU. Follow these steps in order.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)

            VStack(alignment: .leading, spacing: 5) {
                ForEach(Array(Self.dfuSteps.enumerated()), id: \.offset) { index, step in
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

            Text(flow == .both
                 ? "After the flash the device starts by itself. Keep the cable connected for the firmware install step."
                 : "This flow stops after the bootloader flash. No automatic restart or firmware write occurs.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.top, 4)
    }

    private func runControls(decision: UpdateDecision, flow: UpdateFlow) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            if decision.steps.contains(.dfuBootloader) {
                HStack(alignment: .firstTextBaseline, spacing: 12) {
                    Button(bootloaderImage == nil
                           ? "Choose Bootloader Image…"
                           : "Choose Another Image…") {
                        chooseBootloaderImage()
                    }
                    .disabled(isWorking || isReadingDevice || bootloaderFlashed)
                    if let bootloaderImage {
                        Text(bootloaderImage.lastPathComponent)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .lineLimit(1)
                            .truncationMode(.middle)
                    }
                }
            }

            if decision.steps.contains(.installFirmware) {
                firmwareSelection
            }

            HStack(spacing: 12) {
                Button(runButtonTitle(decision: decision, flow: flow)) {
                    Task { await runUpdate(decision: decision, flow: flow) }
                }
                .disabled(isWorking || isReadingDevice
                          || (decision.steps.contains(.dfuBootloader)
                              && bootloaderImage == nil)
                          || (flow == .bootloaderOnly && bootloaderFlashed))

                if isWorking {
                    ProgressView()
                        .controlSize(.small)
                }
            }

            if decision.steps.contains(.dfuBootloader) && bootloaderImage == nil {
                Text("Choose the bootloader image before the DFU step. The helper accepts .ipod (via mks5lboot), .dfu, .bin and .img files.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private func runButtonTitle(decision: UpdateDecision, flow: UpdateFlow) -> String {
        if bootloaderFlashed {
            switch flow {
            case .bootloaderOnly: return "Bootloader Flashed"
            case .both: return "Install Firmware"
            default: break
            }
        }
        if decision.steps.contains(.dfuBootloader) && bootloaderImage == nil {
            return "Choose Bootloader Image…"
        }
        switch flow {
        case .firmwareOnly: return "Install Firmware"
        case .bootloaderOnly: return "Flash Bootloader"
        case .both: return "Flash Bootloader, then Install Firmware"
        case .none: return "Check for Updates"
        }
    }

    private func checkForUpdates() async {
        isCheckingForUpdates = true
        defer { isCheckingForUpdates = false }
        await store.checkForUpdates()
    }

    /// Open-panel types for `extensions`. An extension with no declared
    /// UTI (`.ipod`, `.denpod`) maps to nil, which would silently make it
    /// unpickable; the generic data type keeps it selectable and the
    /// helper's own extension validation remains the refusal.
    private static func imageContentTypes(forExtensions extensions: [String]) -> [UTType] {
        var types = extensions.compactMap { UTType(filenameExtension: $0) }
        if types.count < extensions.count {
            types.append(.data)
        }
        return types
    }

    private func chooseBootloaderImage() {
        let panel = NSOpenPanel()
        panel.title = "Choose the bootloader image"
        panel.prompt = "Choose"
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        panel.allowedContentTypes = Self.imageContentTypes(
            forExtensions: ["ipod", "dfu", "bin", "img"])
        guard panel.runModal() == .OK, let url = panel.url else { return }
        bootloaderImage = url
        bootloaderFlashed = false
        updateResult = nil
    }

    // MARK: - the firmware image and its target (§7.8, §9.6)

    /// The image the flow will write: the person's choice, or the build the
    /// workspace already had when the page appeared.
    private var effectiveFirmwareImage: URL? {
        firmwareImage
    }

    private var firmwareSelection: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button(firmwareImage == nil
                       ? "Choose Firmware Image…"
                       : "Choose Another Firmware…") {
                    chooseFirmwareImage()
                }
                .disabled(isWorking || isReadingDevice)

                if let image = effectiveFirmwareImage {
                    Text(image.lastPathComponent)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                        .truncationMode(.middle)
                    Text(image.deletingLastPathComponent().path)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                        .truncationMode(.middle)
                        .textSelection(.enabled)
                } else {
                    Text("No firmware image found. Build `build/firmware/firmware.elf` or choose a packed `.part`.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Write to SD Card / Disk…") {
                    showingFirmwareDiskSheet = true
                }
                .disabled(isWorking || isReadingDevice)

                if let firmwareTargetDisk {
                    Text("Last target: /dev/\(firmwareTargetDisk)")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }

            Text("A `.elf` is packed by tools/image/den_fw_pack.py with `--part-origin records` and the development key. A `.part` or `.img` must already begin with the `DENPBOOT` record header (records- or partition-origin). A `.denpod` dual-slot package installs over Sync Mode by staging (see above). The raw write targets the boot-record sector (0x4000) and never the macOS startup disk.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.top, 4)
    }

    private func chooseFirmwareImage() {
        let panel = NSOpenPanel()
        panel.title = "Choose the firmware image"
        panel.prompt = "Choose"
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        panel.allowedContentTypes = Self.imageContentTypes(
            forExtensions: ["denpod", "elf", "part", "img"])
        guard panel.runModal() == .OK, let url = panel.url else { return }
        firmwareImage = url
        firmwarePackage = nil
        updateResult = nil
    }

    /// The whole firmware half of §7.8, in one place: prepare the image (pack an
    /// ELF, or verify a `.part`), pick the disk, claim it, write the sectors.
    ///
    /// When no disk can be written — the usual case is a DenPod in USB sync
    /// mode, where the boot partition is hidden behind the single LUN the
    /// device presents — the packed image is kept and the disk sheet opens, so
    /// the same bytes go to the iFlash card in one more click rather than being
    /// packed again by hand.
    private func installFirmware() async {
        guard !isWorking else { return }
        guard let image = effectiveFirmwareImage else {
            updateResult = "Choose a firmware image first. A `.elf` is packed; a `.part` or `.img` is written as it is."
            return
        }

        // A `.denpod` package installs over Sync Mode by staging, not by raw
        // sectors: route it there whenever the mounted Sync Mode device (or
        // its bundled package) is the one selected.
        if image.pathExtension.lowercased() == "denpod" {
            if isMountedSyncModeDevice {
                await installFirmwareViaSyncMode()
            } else {
                updateResult = "A .denpod update package is installed over USB Sync Mode: connect the DenPod mounted (not in Service Mode), then run the Sync Mode update. In Service Mode, choose the .part image instead."
            }
            return
        }

        isWorking = true
        defer { isWorking = false }

        let package: FirmwarePackage
        do {
            package = try await FirmwarePacker.prepare(image)
        } catch {
            updateResult = "The firmware image could not be prepared: \(error.localizedDescription)"
            return
        }
        firmwarePackage = package

        if let disk = firmwareTargetDisk ?? writableDeviceDisk() {
            await writeFirmware(package, to: disk)
            return
        }

        showingFirmwareDiskSheet = true
        let prepared = "The image is packed and verified: \(bytesText(package.bytes)) from "
            + "\(package.source.lastPathComponent), SHA-256 \(package.sha256)."

        if let attached = store.monitor.attachedDevice, !attached.isMounted {
            updateResult = "\(attached.name) is in USB Sync Mode. Its boot partition is hidden by the disk the device presents, so the firmware cannot be written over this cable. "
                + prepared
                + " Choose “Write to SD Card / Disk…” and select the iFlash card."
        } else if store.monitor.connectedDevice != nil {
            updateResult = "The connected device is reachable only as a shrouded sync-mode LUN (or reported no whole disk), so the firmware cannot be written over this cable at physical offsets. "
                + prepared
                + " Enter Service Mode (hold Play+Centre at boot), or choose “Write to SD Card / Disk…” and select the card."
        } else {
            updateResult = "No writable disk is attached. "
                + prepared
                + " Insert the iFlash card, then choose “Write to SD Card / Disk…”."
        }
    }

    /// Option A: install a dual-slot `.denpod` package in Sync Mode, with no
    /// administrator password and no raw-disk access. The package is fully
    /// inspected (envelope, both slot manifests, payload SHA-256), compared
    /// with the active release manifest when there is one, staged atomically
    /// at `.denpod/update.denpod`, and the DenPod is ejected — after which it
    /// verifies the Ed25519 signatures itself, flashes its inactive A/B
    /// slot and reboots into the new firmware.
    private func installFirmwareViaSyncMode() async {
        guard !isWorking else { return }
        guard let device = store.monitor.connectedDevice,
              !device.isServiceMode,
              let disk = device.bsdDisk,
              !FirmwareDisks.isSystemDisk(disk) else {
            updateResult = "Sync Mode update needs a mounted DenPod in Sync Mode (not Service Mode) with a readable disk identifier."
            return
        }
        guard let packageURL = syncModeDenpodURL else {
            updateResult = "No .denpod update package is available. Choose one, or use a build that bundles one."
            return
        }

        isWorking = true
        defer { isWorking = false }
        updateResult = "Verifying the update package…"

        let inspected: FirmwareUpdatePackage
        do {
            inspected = try await Task.detached(priority: .userInitiated) {
                try FirmwareUpdatePackage.inspect(at: packageURL)
            }.value
        } catch {
            updateResult = "Sync Mode update refused: \(error.localizedDescription)"
            return
        }

        if let manifest = store.activeManifest,
           let refusal = FirmwareUpdatePackage.verify(at: packageURL, against: manifest) {
            updateResult = refusal
            return
        }

        let staged: StagedUpdate
        do {
            staged = try await Task.detached(priority: .userInitiated) {
                try FirmwareUpdatePackage.stage(from: packageURL,
                                                toVolume: device.mountURL)
            }.value
        } catch {
            updateResult = "Sync Mode update refused: \(error.localizedDescription)"
            return
        }

        updateResult = "Update staged at .denpod/update.denpod "
            + "(\(bytesText(staged.totalBytes)), payload SHA-256 "
            + staged.payloadSHA256.hex.prefix(12)
            + "… from \(packageURL.lastPathComponent), board "
            + boardText(inspected.header.boardID)
            + "). Ejecting the DenPod…"

        let eject = await DenPodHelperRunner.run(["eject", disk])
        if eject.ok {
            updateResult = "Update staged and DenPod ejected. On reboot the DenPod will verify the Ed25519 signatures and payload hash, flash its inactive A/B slot, and start the new firmware automatically. Keep the cable connected until it reboots."
        } else {
            updateResult = "Update staged at .denpod/update.denpod "
                + "(\(bytesText(staged.totalBytes))), but the eject failed: "
                + eject.displayText
                + " Eject the DenPod cleanly (Disk Utility or Finder), then reconnect power/the cable — on reboot it will verify the signatures, flash its inactive slot and start the new firmware."
        }
    }

    /// A mounted DenPod in Service Mode is a whole-disk raw write target;
    /// a DenPod (or iPod) in USB sync mode is the shrouded-LUN case and is
    /// never one — its LUN offsets are not the physical disk's.
    private func writableDeviceDisk() -> String? {
        if let device = store.monitor.connectedDevice,
           let disk = device.bsdDisk,
           !FirmwareDisks.isSystemDisk(disk) {
            let facts = rawDiskFacts(forDisk: disk,
                                     attached: store.monitor.attachedDevice,
                                     wholeDiskLayoutKnown: device.isServiceMode)
            if RawDiskSafety.assess(facts) == .shroudedSyncLUN { return nil }
            return disk
        }
        // An unmounted DenPod in Service Mode is still a whole-disk raw
        // write target (its volume need not be mounted to flash it); a DFU
        // device has no disk at all and is never one.
        if let attached = store.monitor.attachedDevice,
           !attached.isDFU, attached.isServiceMode,
           let disk = attached.bsdDisks
               .map(DeviceSignature.rootDisk)
               .first(where: { RepairTargetResolver.isWholeDiskIdentifier($0)
                   && !FirmwareDisks.isSystemDisk($0) }) {
            let facts = RawDiskFacts(usbProductName: attached.name,
                                     usbVendorID: attached.vendorID,
                                     usbProductID: attached.productID,
                                     wholeDiskLayoutKnown: true)
            if RawDiskSafety.assess(facts) == .shroudedSyncLUN { return nil }
            return disk
        }
        return nil
    }

    private func writeFirmwareToChosenDisk(_ disk: String) async {
        guard !isWorking else { return }
        isWorking = true
        defer { isWorking = false }

        let package: FirmwarePackage
        if let existing = firmwarePackage {
            package = existing
        } else if let image = effectiveFirmwareImage {
            do {
                package = try await FirmwarePacker.prepare(image)
                firmwarePackage = package
            } catch {
                updateResult = "The firmware image could not be prepared: \(error.localizedDescription)"
                return
            }
        } else {
            updateResult = "Choose a firmware image before writing to a disk."
            return
        }

        await writeFirmware(package, to: disk)
    }

    private func writeFirmware(_ package: FirmwarePackage, to disk: String) async {
        guard !FirmwareDisks.isSystemDisk(disk) else {
            updateResult = "Refusing to write the macOS startup disk (/dev/\(disk))."
            return
        }

        // The picker only offers whole disks; a sync-mode LUN behind the
        // same identifier is still refused here, before any sector moves.
        let facts = rawDiskFacts(forDisk: disk,
                                 attached: store.monitor.attachedDevice,
                                 wholeDiskLayoutKnown: true)
        if RawDiskSafety.assess(facts) == .shroudedSyncLUN {
            updateResult = RawDiskSafety.shroudedLUNRefusalMessage
            return
        }

        if let manifest = store.activeManifest,
           let refusal = Self.verifyFirmwarePart(at: package.url, against: manifest) {
            updateResult = refusal
            return
        }

        // Claim the whole disk first: writing raw sectors under a mounted
        // volume is the failure this step exists to prevent.
        let unmount = await DenPodHelperRunner.run(["unmount", disk])
        guard unmount.ok else {
            updateResult = "The disk /dev/\(disk) could not be claimed before the write: \(unmount.displayText)"
            return
        }

        // A read-only Service Mode disk refuses the raw write at the device:
        // request the write unlock (the person holds Centre to confirm),
        // give macOS a moment to observe the UNIT ATTENTION, write, and
        // relock — the device returns to read-only either way.
        let needsUnlock = store.isServiceMode && store.serviceModeReadOnly
        if needsUnlock {
            updateResult = "Requesting Service Mode write unlock — hold Centre on the DenPod to confirm…"
            await store.requestServiceWriteUnlock()
            try? await Task.sleep(nanoseconds: 600_000_000)
            updateResult = "Writing firmware to /dev/\(disk)…"
        }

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
            updateResult = "The firmware was not written to /dev/\(disk): \(outcome.displayText)"
            return
        }

        firmwareTargetDisk = disk
        firmwarePackage = nil
        // A packed temporary is ours to remove; a `.part` the person chose is
        // theirs and stays where it is.
        if package.url != package.source {
            try? FileManager.default.removeItem(at: package.url)
        }
        // The disk was unmounted for the write; if the volume has already
        // remounted, its device.json is refreshed now with the manifest's
        // board, and the next sync writes it in any case.
        store.writeDeviceJSONToConnectedDevice()
        updateResult = "Firmware written to /dev/\(disk) at sector "
            + "\(FirmwarePacker.seekSectors): \(bytesText(package.bytes)) from "
            + "\(package.source.lastPathComponent), SHA-256 \(package.sha256). "
            + "The image carries the development key, and the device restarts "
            + "into it."
    }


    private func runUpdate(decision: UpdateDecision, flow: UpdateFlow) async {
        updateResult = nil

        // The joint flow has two halves. After the bootloader flash the device
        // starts by itself; the second press is the firmware step, not a second
        // flash. The bootloader-only flow stops at the first half (§7.8).
        if flow == .both && bootloaderFlashed {
            await installFirmware()
            return
        }

        if decision.steps.contains(.dfuBootloader) {
            guard let image = bootloaderImage else { return }
            if let refusal = verifyUpdateArtifact(at: image, role: .bootloader) {
                updateResult = refusal
                return
            }
            isWorking = true
            defer { isWorking = false }

            let outcome = await DenPodHelperRunner.run(["dfu-flash", image.path])
            if outcome.ok {
                bootloaderFlashed = true
                switch flow {
                case .bootloaderOnly:
                    updateResult = "Bootloader flashed. No restart and no firmware change; the device stays in this state until a firmware update is installed."
                case .both:
                    updateResult = "Bootloader flashed. The device starts by itself; keep the cable connected. The firmware install is the next step of this flow."
                default:
                    updateResult = "Bootloader flashed."
                }
            } else {
                updateResult = outcome.displayText
            }
            return
        }

        if decision.steps.contains(.installFirmware) {
            await installFirmware()
            return
        }

        isWorking = true
        defer { isWorking = false }
        await store.checkForUpdates()
        updateResult = "Firmware only. The install runs through the connected path; the app sends the restart when the write completes."
    }

    // MARK: - repair

    private var repairSection: some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Repair & Service Mode")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Five ordered steps protect the volume: claim the disk, capture and hash a full raw backup, unlock write access on the iPod, run the repair, and relock.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            serviceModeCard

            if let code = repairTarget?.failureCode
                ?? store.monitor.connectedDevice?.failureCode {
                failureRecord(code)
            }

            e08JournalReplayCard

            if let target = repairTarget {
                repairSteps(target)
            } else {
                Text("Connect a DenPod to begin a repair — or use “Select External Disk…” above when the device has not mapped over USB.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            if let repairError {
                Text(repairError)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.bottom, 24)
        .denPodBlockHairline()
    }

    /// E-08 guidance: a DenPod stopped on a dirty/invalid HFS+ journal may
    /// not mount at all, and journal replay over USB is the way back — read
    /// the journal first, replay it behind the mandatory verified-backup
    /// gate, then eject cleanly so the replayed journal stays replayed.
    private var e08JournalReplayCard: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("E-08 Journal Replay (Over USB)")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("If the DenPod reports E-08, its HFS+ journal is dirty or invalid and macOS may not mount the volume. Replay the journal over USB instead: check it read-only first, take the verified raw backup (Step 2 — mandatory, repair stays locked without it), then run the repair. The helper unmounts the disk, runs `diskutil repairVolume`, and if that refuses the unmounted volume falls back to `fsck_hfs -fy` — a genuine journal replay, never a journal delete or erase. After a successful repair it unmounts cleanly again so `kHFSVolumeUnmountedBit` stays set, then verifies with `fsck_hfs -n -f`. Eject when done so the cleanly replayed volume detaches without re-dirtying the journal.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Check Journal (Read-Only)") {
                    Task { await checkJournal() }
                }
                .disabled(repairTarget?.bsdSlice == nil && repairTarget?.bsdDisk == nil
                          || isWorking || isReadingDevice)

                Button("Safely Eject DenPod") {
                    Task { await ejectRepairTarget() }
                }
                .disabled(repairTarget?.bsdDisk == nil || isWorking || isReadingDevice)

                Button("Select External Disk…") {
                    showingRepairDiskSheet = true
                }
                .disabled(isWorking)
            }

            if let journalCheckText {
                Text(journalCheckText)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .textSelection(.enabled)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.bottom, 8)
    }

    private var serviceModeCard: some View {
        let step1Done = store.isServiceMode || repairTarget != nil
        let step2Done = rawImage != nil
        let step3Done = store.isServiceMode && !store.serviceModeReadOnly
        let step4Done = repairOutcome != nil
        let step5Done = repairOutcome != nil && (!store.isServiceMode || store.serviceModeReadOnly)

        let steps: [(String, Bool)] = [
            ("1. Service Mode", step1Done),
            ("2. Verify Backup", step2Done),
            ("3. Unlock iPod", step3Done),
            ("4. Write & Verify", step4Done),
            ("5. Relock", step5Done)
        ]

        return VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 10) {
                Image(systemName: store.isServiceMode
                      ? (store.serviceModeReadOnly ? "lock.shield.fill" : "lock.open.fill")
                      : "shield")
                    .foregroundStyle(store.isServiceMode
                                     ? (store.serviceModeReadOnly ? DenPodTheme.roomError : DenPodTheme.roomSync)
                                     : DenPodTheme.muted)

                VStack(alignment: .leading, spacing: 2) {
                    Text(serviceModeHeading)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                    if let code = store.serviceRefusalCode {
                        Text(String(format: "Device refusal code: 0x%04X", code))
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                    if let statusError = store.serviceModeStatusError {
                        Text("Status unknown: \(statusError)")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.roomError)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }

                Spacer()

                if store.isServiceMode {
                    Button("Refresh Service Status") {
                        Task { @MainActor in
                            await store.refreshServiceModeStatus()
                        }
                    }
                    .buttonStyle(.glass)
                    .help("Query the device over USB. This elevates once, on your action — it is not polled in the background.")

                    if store.serviceModeReadOnly {
                        Button("Request Write Unlock") {
                            Task { @MainActor in
                                await store.requestServiceWriteUnlock()
                            }
                        }
                        .buttonStyle(.glassProminent)
                        .tint(store.accent.color)
                    } else {
                        Button("Relock Read-Only") {
                            Task { @MainActor in
                                await store.relockServiceMode()
                            }
                        }
                        .buttonStyle(.glass)
                    }
                }
            }

            HStack(spacing: 8) {
                ForEach(Array(steps.enumerated()), id: \.offset) { _, item in
                    HStack(spacing: 5) {
                        Image(systemName: item.1 ? "checkmark.circle.fill" : "circle")
                            .font(.caption)
                            .foregroundStyle(item.1 ? store.accent.color : DenPodTheme.muted)
                        Text(item.0)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(item.1 ? DenPodTheme.ink : DenPodTheme.muted)
                            .lineLimit(1)
                    }
                    .frame(maxWidth: .infinity, alignment: .leading)
                }
            }
        }
        .padding(16)
        .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 14))
        .overlay {
            RoundedRectangle(cornerRadius: 14)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
    }

    private var serviceModeHeading: String {
        guard store.isServiceMode else {
            return "Service Mode not active"
        }
        if store.serviceModeReadOnly {
            return store.serviceModeAwaitingConfirm
                ? "Read-Only — Hold Centre on the DenPod to confirm Write Unlock"
                : "DenPod Service Mode (Read-Only Protection Active)"
        }
        return "DenPod Service Mode (Write Access Unlocked)"
    }

    private func failureRecord(_ code: String) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Failure record")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            Text(code)
                .font(.system(size: 15, weight: .regular, design: .monospaced))
                .foregroundStyle(DenPodTheme.ink)
                .textSelection(.enabled)
            Text("Read directly from the device's saved status record.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
        }
        .padding(.vertical, 4)
    }

    private func repairSteps(_ target: RepairTarget) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            RepairStepRow(
                number: 1,
                title: "Claim the disk",
                detail: "Unmount the whole disk and take it away from anything macOS might do on its own. An automatic repair behind the app's back is the failure this step exists to prevent.",
                status: claimedDisk ? .done : .next
            ) {
                HStack(alignment: .firstTextBaseline, spacing: 12) {
                    Button(claimedDisk
                           ? "Disk claimed"
                           : "Unmount \(target.bsdDisk.map { "/dev/\($0)" } ?? "the disk")") {
                        Task { await claimDisk() }
                    }
                    .disabled(claimedDisk || target.bsdDisk == nil
                              || isWorking || isReadingDevice)

                    if claimedDisk {
                        Text("Claimed.")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                }
            }

            RepairStepRow(
                number: 2,
                title: "Take a verified raw image",
                detail: "A raw image of the whole disk, read back and hashed. This is the mandatory gate: repair is refused without it.",
                status: rawImage != nil ? .done : (claimedDisk ? .next : .locked)
            ) {
                if claimedDisk {
                    RawImageCaptureControl(bsdDisk: target.bsdDisk,
                                           deviceName: target.name,
                                           image: $rawImage)
                } else {
                    Text("Claim the disk first.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }

            RepairStepRow(
                number: 3,
                title: "Run the repair",
                detail: "`diskutil repairVolume` reaches `fsck_hfs`, which replays the journal; if it refuses the unmounted volume the helper falls back to `fsck_hfs -fy`, then unmounts cleanly (so `kHFSVolumeUnmountedBit` stays set) and verifies with `fsck_hfs -n -f`. The verified image is the undo path.",
                status: repairOutcome != nil
                    ? .done
                    : (claimedDisk && rawImage != nil ? .next : .locked)
            ) {
                VStack(alignment: .leading, spacing: 6) {
                    if let slice = target.bsdSlice {
                        Button("Run repairVolume (\(slice))") {
                            Task { await runRepair(slice: slice) }
                        }
                        .buttonStyle(.glassProminent)
                        .tint(store.accent.color)
                        .disabled(!claimedDisk || rawImage == nil
                                  || isWorking || isReadingDevice)
                    } else {
                        Text("The mounted slice could not be identified, so the repair cannot be run.")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }

                    if rawImage == nil {
                        Text("Repair stays locked until a verified raw backup image exists.")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.ink)
                    }
                }
            }

            RepairStepRow(
                number: 4,
                title: "Show the outcome in full",
                detail: "The complete tool output, including anything moved to `lost+found`.",
                status: repairOutcome != nil ? .done : .locked
            ) {
                if let repairOutcome {
                    repairOutcomeView(repairOutcome)
                } else {
                    Text("Waiting for the repair.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }

            RepairStepRow(
                number: 5,
                title: "Draw the conclusion",
                detail: "What is intact, what was lost, and whether the device can be trusted again.",
                status: repairOutcome != nil ? .done : .locked
            ) {
                if let repairOutcome {
                    repairConclusionView(repairOutcome)
                } else {
                    Text("Waiting for the repair.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }
        }
    }

    private func repairOutcomeView(_ outcome: RepairOutcome) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline) {
                Text(outcome.succeeded ? "Repair completed" : "Repair did not complete")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                Spacer(minLength: 12)
                Text("exit \(outcome.exitCode)")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            Text(outcome.output.isEmpty ? "No output was returned." : outcome.output)
                .font(.system(size: 11.5, design: .monospaced))
                .foregroundStyle(DenPodTheme.ink)
                .textSelection(.enabled)
                .fixedSize(horizontal: false, vertical: true)
                .padding(.vertical, 8)
                .denPodBlockHairline()

            if outcome.lostAndFound.isEmpty {
                Text("Nothing was moved to lost+found.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                Text("Moved to lost+found")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                ForEach(outcome.lostAndFound, id: \.self) { line in
                    Text(line)
                        .font(.system(size: 11.5, design: .monospaced))
                        .foregroundStyle(DenPodTheme.ink)
                        .textSelection(.enabled)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        }
    }

    private func repairConclusionView(_ outcome: RepairOutcome) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(conclusionText(outcome))
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            if let rawImage {
                Text("Verified image: \(rawImage.path)")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .textSelection(.enabled)
                    .fixedSize(horizontal: false, vertical: true)
                Text("SHA-256: \(rawImage.hash)")
                    .font(.system(size: 11.5, design: .monospaced))
                    .foregroundStyle(DenPodTheme.muted)
                    .textSelection(.enabled)
            }
        }
    }

    private func conclusionText(_ outcome: RepairOutcome) -> String {
        if outcome.succeeded {
            if outcome.lostAndFound.isEmpty {
                return "The repair completed. Nothing was moved to lost+found; the volume is intact and can be trusted again. The verified image remains the fallback."
            }
            return "The repair completed. \(outcome.lostAndFound.count) item(s) were moved to lost+found and are recoverable there; the rest of the volume is intact. The verified image remains the fallback."
        }
        return "The repair did not complete (exit \(outcome.exitCode)). The app did not erase anything; the verified image is still the fallback. Do not write to the disk until the failure is understood."
    }

    private func claimDisk() async {
        guard let disk = repairTarget?.bsdDisk else {
            repairError = "The disk identifier is unavailable, so the disk cannot be claimed."
            return
        }
        isWorking = true
        repairError = nil
        defer { isWorking = false }

        let outcome = await DenPodHelperRunner.run(["unmount", disk])
        if outcome.ok {
            claimedDisk = true
        } else {
            repairError = outcome.displayText
        }
    }

    private func runRepair(slice: String) async {
        guard rawImage != nil else {
            repairError = "Repair is refused until a verified raw image exists."
            return
        }
        isWorking = true
        repairError = nil
        defer { isWorking = false }

        let outcome = await DenPodHelperRunner.run(["repair", slice])
        let combined = [outcome.stdout, outcome.stderr]
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
            .joined(separator: "\n")
        let lost = combined
            .split(separator: "\n")
            .map(String.init)
            .filter { $0.localizedCaseInsensitiveContains("lost+found") }

        repairOutcome = RepairOutcome(
            succeeded: outcome.ok,
            exitCode: outcome.exitCode ?? -1,
            output: combined.isEmpty ? outcome.displayText : combined,
            lostAndFound: lost,
            finishedAt: Date())
    }

    /// Re-resolve the repair target from the monitor's facts. Mounted and
    /// unmounted (E-08) devices both resolve; the target is sticky while a
    /// repair is in progress, because Step 1 unmounts the volume and the
    /// re-resolution that follows must not wipe the claimed/backup state.
    private func syncRepairTarget() {
        let resolved = RepairTargetResolver.resolve(
            connected: store.monitor.connectedDevice,
            attached: store.monitor.attachedDevice,
            mountedSliceProvider: { mountedSlice(for: $0) },
            plistProvider: { Self.diskutilListPlist(wholeDisk: $0) })
        guard let resolved, let disk = resolved.bsdDisk else { return }

        if let current = repairTarget, current.bsdDisk == disk {
            if claimedDisk { return }
            // Same disk, not yet claimed: keep the freshest slice spelling
            // (a mount can settle after the target first resolved).
            repairTarget = RepairTarget(
                id: resolved.id, name: resolved.name,
                bsdDisk: resolved.bsdDisk, bsdSlice: resolved.bsdSlice,
                failureCode: resolved.failureCode ?? current.failureCode)
            return
        }

        repairTarget = RepairTarget(
            id: resolved.id, name: resolved.name,
            bsdDisk: resolved.bsdDisk, bsdSlice: resolved.bsdSlice,
            failureCode: resolved.failureCode)
        claimedDisk = false
        rawImage = nil
        repairOutcome = nil
        repairError = nil
        journalCheckText = nil
    }

    /// `diskutil list -plist /dev/<disk>` stdout, or empty data when the
    /// listing cannot be read (the resolver's fallbacks then apply).
    private static func diskutilListPlist(wholeDisk: String) -> Data {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/sbin/diskutil")
        process.arguments = ["list", "-plist", "/dev/\(wholeDisk)"]
        let stdout = Pipe()
        process.standardOutput = stdout
        process.standardError = Pipe()
        do {
            try process.run()
        } catch {
            return Data()
        }
        let data = stdout.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        return process.terminationStatus == 0 ? data : Data()
    }

    /// Read-only journal check (`DenPodHelper verify`): changes nothing,
    /// elevates for nothing, and names a dirty journal as itself.
    private func checkJournal() async {
        guard let slice = repairTarget?.bsdSlice ?? repairTarget?.bsdDisk else {
            journalCheckText = "No repair target is identified yet, so the journal cannot be checked."
            return
        }
        isWorking = true
        defer { isWorking = false }

        let outcome = await DenPodHelperRunner.run(["verify", slice])
        journalCheckText = outcome.ok
            ? "Journal check passed for /dev/\(slice): \(outcome.displayText)"
            : outcome.displayText
    }

    /// Cleanly detach the repair target (`DenPodHelper eject`), so a
    /// replayed journal is not re-dirtied by pulling the cable.
    private func ejectRepairTarget() async {
        guard let disk = repairTarget?.bsdDisk else {
            journalCheckText = "No repair target is identified yet, so there is nothing to eject."
            return
        }
        isWorking = true
        defer { isWorking = false }

        let outcome = await DenPodHelperRunner.run(["eject", disk])
        if outcome.ok {
            claimedDisk = false
            journalCheckText = "Ejected /dev/\(disk). It is now safe to disconnect the cable."
        } else {
            journalCheckText = "The DenPod could not be ejected: \(outcome.displayText)"
        }
    }

    /// The external-disk fallback: name a whole disk directly (never
    /// `disk0` — the candidate list excludes it) when USB attach has not
    /// mapped the device automatically.
    private func selectRepairDisk(_ disk: String) {
        repairTarget = RepairTarget(id: disk, name: disk,
                                    bsdDisk: disk, bsdSlice: disk,
                                    failureCode: nil)
        claimedDisk = false
        rawImage = nil
        repairOutcome = nil
        repairError = nil
        journalCheckText = nil
    }

    // MARK: - first-install format (§8.8)

    private var firstInstallSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("First-Install Format")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("There is exactly one place the app may format or erase: preparing a device that has never been set up. It is reachable only through its own sheet, and the sheet's three gates are the whole permission.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            Button("Prepare New Device…") {
                formatTarget = store.monitor.connectedDevice
                showingPrepareSheet = true
            }
            .disabled(!canPrepareNewDevice)

            firstInstallAvailability
        }
        .padding(.top, 24)
        .padding(.bottom, 12)
    }

    @ViewBuilder
    private var firstInstallAvailability: some View {
        if let device = store.monitor.connectedDevice {
            if device.bsdDisk.map({
                RawDiskSafety.assess(rawDiskFacts(
                    forDisk: $0, attached: store.monitor.attachedDevice,
                    wholeDiskLayoutKnown: device.isServiceMode)) == .shroudedSyncLUN
            }) == true {
                Text(RawDiskSafety.shroudedLUNRefusalMessage)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            } else if device.bsdDisk == nil {
                Text("Unavailable: the disk identifier could not be read, so no raw image can be taken.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            } else if !hasReadDevice || isReadingDevice {
                Text("Reading the device's library before the gate can open…")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else if store.deviceSnapshot.entries.isEmpty {
                Text("Available: \(device.name) reports no library entries.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                Text("Unavailable: \(device.name) holds \(store.deviceSnapshot.entries.count) item(s). A device with music is never formatted here.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }
        } else {
            Text("Unavailable: connect a device that has never been set up.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
        }
    }

    private var canPrepareNewDevice: Bool {
        guard hasReadDevice,
              let device = store.monitor.connectedDevice,
              let disk = device.bsdDisk else { return false }
        let facts = rawDiskFacts(forDisk: disk,
                                 attached: store.monitor.attachedDevice,
                                 wholeDiskLayoutKnown: device.isServiceMode)
        if RawDiskSafety.assess(facts) == .shroudedSyncLUN { return false }
        return store.deviceSnapshot.entries.isEmpty
    }

    // MARK: - static descriptions

    private static let flowCatalog: [FlowDescription] = [
        FlowDescription(flow: .firmwareOnly,
                        title: "Firmware only",
                        steps: [.installFirmware, .restart]),
        FlowDescription(flow: .bootloaderOnly,
                        title: "Bootloader only",
                        steps: [.dfuBootloader]),
        FlowDescription(flow: .both,
                        title: "Both",
                        steps: [.dfuBootloader, .installFirmware, .restart]),
    ]

    // Internal, not private: InstallWizardView shows this same guide at its
    // DFU step rather than carrying a second copy of the instructions.
    static let dfuSteps: [String] = [
        "Connect the device with the cable.",
        "Quit anything that might claim it: Finder, Music, Apple Configurator.",
        "Put the device into DFU. Its screen stays dark; that is correct.",
        "Wait until this window sees the DFU device.",
        "Keep the cable connected until the bootloader flash finishes. Do not unplug.",
    ]

    private func stepText(_ step: UpdateStep) -> String {
        switch step {
        case .dfuBootloader: return "DFU: flash the bootloader"
        case .installFirmware: return "Install the firmware through the connected path"
        case .restart: return "Send the restart"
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

    internal static func verifyFirmwarePart(at partURL: URL,
                                            against manifest: UpdateManifest) -> String? {
        // A DENPUPD1 dual-slot package verifies as a package: envelope,
        // both slot manifests and the payload digest, then the release
        // comparison (skipped for a placeholder manifest, inside `verify`).
        do {
            let sniff = try FileHandle(forReadingFrom: partURL)
            defer { try? sniff.close() }
            try sniff.seek(toOffset: 0)
            if let first = try sniff.read(upToCount: 8),
               Array(first) == Array("DENPUPD1".utf8) {
                return FirmwareUpdatePackage.verify(at: partURL, against: manifest)
            }
        } catch {
            return "The firmware image could not be verified: \(error.localizedDescription)"
        }

        let expectedHash = manifest.imageSHA256(for: .firmware)
        let expectedLength = manifest.imageLength(for: .firmware)
        if expectedHash.hex == String(repeating: "0", count: 64) || expectedLength == 0 {
            return nil
        }

        do {
            let handle = try FileHandle(forReadingFrom: partURL)
            defer { try? handle.close() }

            let totalSize = try handle.seekToEnd()

            // Records-origin (`DENPBOOT` at 0) or partition-origin
            // (`DENPBOOT` at sector 0x4000, the prefix skipped): the helper
            // writes either without touching the MBR/Apple area, and this
            // check reads the manifest where the image actually carries it.
            let partitionBase: UInt64 = 0x4000 * UInt64(BootManifestRecord.sectorBytes)
            func magicAt(_ offset: UInt64) throws -> [UInt8] {
                try handle.seek(toOffset: offset)
                guard let data = try handle.read(upToCount: 8) else { return [] }
                return [UInt8](data)
            }
            let base: UInt64
            if totalSize >= 8, try magicAt(0) == Array("DENPBOOT".utf8) {
                base = 0
            } else if totalSize >= partitionBase + 8,
                      (try? magicAt(partitionBase)) == Array("DENPBOOT".utf8) {
                base = partitionBase
            } else {
                return "Refused firmware image: the file does not begin with the DENPBOOT record header (offset 0 or sector 0x4000)."
            }

            try handle.seek(toOffset: base + 512)
            guard let sector1 = try handle.read(upToCount: BootManifestRecord.sectorBytes),
                  sector1.count == BootManifestRecord.sectorBytes else {
                return "The firmware .part is too short to hold a boot manifest record."
            }

            let record = try BootManifestRecord.decode([UInt8](sector1))
            // §7.8/§10.3: a firmware for another board is refused, not
            // attempted. The update decision already refuses a wrong-board
            // release, but this is the last check before sectors are written and
            // it holds the record the bytes actually carry, so it compares them
            // again rather than trusting that the two came from one source.
            guard record.boardID == manifest.boardID else {
                return "Refused firmware image: boot manifest is for board \(record.boardID), the release is for board \(manifest.boardID)."
            }
            guard record.slot == manifest.firmware.slot else {
                return "Refused firmware image: boot manifest is for slot \(record.slot.rawValue), the release is for slot \(manifest.firmware.slot.rawValue)."
            }
            guard record.imageLength == expectedLength else {
                return "Refused firmware image: record length \(record.imageLength) bytes, expected \(expectedLength) bytes."
            }

            let payloadOffset: UInt64 = base + 256 * UInt64(BootManifestRecord.sectorBytes)
            let requiredEnd = payloadOffset + UInt64(expectedLength)
            guard totalSize >= requiredEnd else {
                return "Refused firmware image: .part is truncated (\(totalSize) bytes, need \(requiredEnd) bytes)."
            }

            try handle.seek(toOffset: payloadOffset)
            var remaining = Int(expectedLength)
            var hasher = SHA256()
            while remaining > 0 {
                let toRead = min(64 * 1024, remaining)
                guard let chunk = try handle.read(upToCount: toRead), !chunk.isEmpty else {
                    return "Refused firmware image: unexpected end of payload while hashing."
                }
                hasher.update(data: chunk)
                remaining -= chunk.count
            }

            let actualHex = hasher.finalize().map { String(format: "%02x", $0) }.joined()
            if actualHex != record.imageSHA256.hex {
                return "Refused firmware image: payload SHA-256 \(actualHex.prefix(12))… disagrees with boot manifest \(record.imageSHA256.hex.prefix(12))…."
            }
            if actualHex != expectedHash.hex {
                return "Refused firmware image: payload SHA-256 \(actualHex.prefix(12))… does not match release \(expectedHash.hex.prefix(12))…."
            }
            return nil
        } catch {
            return "The firmware image could not be verified: \(error.localizedDescription)"
        }
    }

    private func verifyUpdateArtifact(at url: URL,
                                      fallbackURL: URL? = nil,
                                      role: UpdateImageRole) -> String? {
        guard let manifest = store.activeManifest else { return nil }
        let expectedHash = manifest.imageSHA256(for: role)
        let expectedLength = manifest.imageLength(for: role)
        if expectedHash.hex == String(repeating: "0", count: 64) || expectedLength == 0 {
            return nil
        }

        let primary: UpdateDownload
        do {
            primary = try manifest.checkDownload(at: url, for: role)
        } catch {
            return "The \(role.rawValue) image could not be verified: \(error.localizedDescription)"
        }

        switch primary {
        case .verified:
            return nil
        case let .refused(refusal):
            if let fallbackURL, fallbackURL != url,
               case .verified? = try? manifest.checkDownload(at: fallbackURL, for: role) {
                return nil
            }
            switch refusal {
            case let .length(_, expected, actual):
                return "Refused \(role.rawValue) image: expected \(expected) bytes, found \(actual) bytes."
            case let .digest(_, expected, actual):
                return "Refused \(role.rawValue) image: SHA-256 \(actual.hex.prefix(12))… does not match release \(expected.hex.prefix(12))…."
            }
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
}

// MARK: - the five-step row

private struct RepairStepRow<Content: View>: View {
    let number: Int
    let title: String
    let detail: String
    let status: RepairStepStatus
    let content: Content

    init(number: Int, title: String, detail: String, status: RepairStepStatus,
         @ViewBuilder content: () -> Content) {
        self.number = number
        self.title = title
        self.detail = detail
        self.status = status
        self.content = content()
    }

    var body: some View {
        HStack(alignment: .top, spacing: 18) {
            Text(String(format: "%02d", number))
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 24, alignment: .leading)

            VStack(alignment: .leading, spacing: 8) {
                HStack(alignment: .firstTextBaseline) {
                    Text(title)
                        .font(DenPodTheme.nameFont)
                        .foregroundStyle(DenPodTheme.ink)
                    Spacer(minLength: 12)
                    Text(status.label)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(status == .done
                                         ? DenPodTheme.ink
                                         : DenPodTheme.muted)
                }

                Text(detail)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)

                content
            }
        }
        .padding(.vertical, 12)
    }
}

private enum RepairStepStatus {
    case done
    case next
    case locked

    var label: String {
        switch self {
        case .done: return "Done"
        case .next: return "Next"
        case .locked: return "Locked"
        }
    }
}

// MARK: - the raw image gate

/// Step 2 of §8.7, and gate (a) of §8.8. The control writes the image through the
/// helper, then reads the file back twice and requires the two digests to agree.
/// Only then does it publish a `VerifiedRawImage`; a file that cannot be read back
/// is not a fallback, and a fallback that has not been read is not verified.
private struct RawImageCaptureControl: View {
    let bsdDisk: String?
    let deviceName: String
    @Binding var image: VerifiedRawImage?

    @State private var isWorking = false
    @State private var error: String?

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button(image == nil
                       ? "Take Verified Raw Image…"
                       : "Take Another Image…") {
                    Task { await capture() }
                }
                .disabled(bsdDisk == nil || isWorking)

                if isWorking {
                    ProgressView()
                        .controlSize(.small)
                }
            }

            if let image {
                Text("Verified \(bytesText(image.bytes)) · \(image.verifiedAt.formatted(date: .abbreviated, time: .shortened))")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Text(image.path)
                    .font(.system(size: 11.5, design: .monospaced))
                    .foregroundStyle(DenPodTheme.ink)
                    .textSelection(.enabled)
                    .fixedSize(horizontal: false, vertical: true)
                Text("SHA-256 \(image.hash)")
                    .font(.system(size: 11.5, design: .monospaced))
                    .foregroundStyle(DenPodTheme.muted)
                    .textSelection(.enabled)
            }

            if let error {
                Text(error)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private func capture() async {
        guard let bsdDisk else {
            error = "The disk identifier is unavailable, so a raw image cannot be taken."
            return
        }

        let panel = NSSavePanel()
        panel.title = "Save a verified raw image"
        panel.prompt = "Save Image"
        panel.canCreateDirectories = true
        panel.nameFieldStringValue = "\(safeName(deviceName))-raw.img"
        if let type = UTType(filenameExtension: "img") {
            panel.allowedContentTypes = [type]
        }
        guard panel.runModal() == .OK, let url = panel.url else { return }

        isWorking = true
        error = nil
        defer { isWorking = false }

        let outcome = await DenPodHelperRunner.run(["raw-image", bsdDisk, url.path])
        guard outcome.ok else {
            error = outcome.displayText
            return
        }

        do {
            let first = try ContentHash.of(fileAt: url)
            let second = try ContentHash.of(fileAt: url)
            guard first == second else {
                error = "The image did not read back identically."
                return
            }
            let values = try url.resourceValues(forKeys: [.fileSizeKey])
            guard let size = values.fileSize, size > 0 else {
                error = "The image is empty."
                return
            }
            image = VerifiedRawImage(path: url.path,
                                     hash: first.hex,
                                     bytes: UInt64(size),
                                     verifiedAt: Date())
        } catch {
            self.error = "The image could not be read back: \(error.localizedDescription)"
        }
    }

    private func safeName(_ name: String) -> String {
        name.replacingOccurrences(of: "/", with: "-")
            .replacingOccurrences(of: ":", with: "-")
    }
}

// MARK: - the first-install sheet

// Internal, not private: InstallWizardView embeds this sheet at its prepare
// step, reusing its claim/image/loss/name gates instead of restating them.
struct PrepareNewDeviceSheet: View {
    let device: ConnectedDevice

    /// The verified release's facts, when one is active, so the
    /// `device.json` written after the format carries the real board
    /// (`0x36470001`, never `0`) and versions. Nil is honest: the device's
    /// own reported facts are used instead.
    var manifestBoardID: UInt32? = nil
    var manifestVersion: String? = nil
    var manifestBootloader: String? = nil

    /// The USB identity of the attached device behind this disk, when the
    /// caller could match one to it. The shrouded-LUN guard (`RawDiskSafety`)
    /// refuses the format when this is a sync-mode DenPod/iPod.
    var attachedUSBProductName: String? = nil
    var attachedUSBVendorID: UInt16? = nil
    var attachedUSBProductID: UInt16? = nil

    /// Called once, with the verified raw image, when the format above has
    /// run. Nil on the Updates page's own presentation; the wizard uses it to
    /// record the prepare facts its model gates on.
    var onPrepared: ((VerifiedRawImage) -> Void)? = nil

    @Environment(\.dismiss) private var dismiss

    @State private var claimed = false
    @State private var rawImage: VerifiedRawImage?
    @State private var understandsLoss = false
    @State private var typedName = ""
    @State private var isWorking = false
    @State private var error: String?
    @State private var formatResult: String?

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                header

                Text("\(device.name) · board \(boardText(device.boardID))")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)

                Text("This erases the whole disk and prepares it for a first installation. Every item on it will be gone. There is no undo except the raw image below.")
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
                        .foregroundStyle(DenPodTheme.ink)
                        .fixedSize(horizontal: false, vertical: true)
                }

                if let formatResult {
                    Text(formatResult)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .fixedSize(horizontal: false, vertical: true)
                }

                HStack(alignment: .firstTextBaseline, spacing: 16) {
                    Button("Format \(device.name)") {
                        Task { await runFormat() }
                    }
                    .buttonStyle(.bordered)
                    .tint(DenPodTheme.roomEmpty)
                    .disabled(!gatesAreMet || isWorking)

                    Button("Cancel") {
                        dismiss()
                    }
                    .keyboardShortcut(.cancelAction)
                }
                .padding(.top, 4)
            }
            .padding(32)
            .frame(maxWidth: 640, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
    }

    private var header: some View {
        HStack(alignment: .firstTextBaseline) {
            VStack(alignment: .leading, spacing: 4) {
                Text("First Install")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Text("Prepare New Device…")
                    .font(DenPodTheme.displayFont)
                    .foregroundStyle(DenPodTheme.ink)
            }
            Spacer()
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
                Button(claimed
                       ? "Disk claimed"
                       : "Unmount \(device.bsdDisk.map { "/dev/\($0)" } ?? "the disk")") {
                    Task { await claim() }
                }
                .disabled(claimed || device.bsdDisk == nil || isWorking)

                if isWorking {
                    ProgressView()
                        .controlSize(.small)
                }
            }
        }
    }

    private var imageStep: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("2. Take a verified raw image")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)
            Text("Required with no exception. The image is read back and hashed before it counts.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
            RawImageCaptureControl(bsdDisk: device.bsdDisk,
                                   deviceName: device.name,
                                   image: $rawImage)
                .disabled(!claimed)
            if !claimed {
                Text("Claim the disk first.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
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
        VStack(alignment: .leading, spacing: 6) {
            Text("4. Type the device's name")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)
            Text("Type “\(device.name)” exactly. A checkbox is not enough for something that cannot be undone.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
            TextField(device.name, text: $typedName)
                .textFieldStyle(.plain)
                .font(DenPodTheme.infoFont)
                .padding(.vertical, 6)
                .frame(maxWidth: 320)
                .denPodBlockHairline()

            if !typedName.isEmpty && !VolumeNameValidator.isValid(typedName) {
                Text("That cannot be a volume name: 1–31 printable characters, "
                     + "no leading or trailing space (an apostrophe is fine).")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
            } else if !VolumeNameValidator.isValid(device.name) {
                Text("This device's name cannot be written as a volume name, "
                     + "so the format is refused before the helper is asked.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
            }
        }
    }

    private var gatesAreMet: Bool {
        rawImage != nil && understandsLoss && typedName == device.name
            && VolumeNameValidator.isValid(device.name)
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
        if RawDiskSafety.assess(facts) == .shroudedSyncLUN {
            error = RawDiskSafety.shroudedLUNRefusalMessage
            return
        }

        isWorking = true
        error = nil
        formatResult = nil
        defer { isWorking = false }

        let outcome = await DenPodHelperRunner.run([
            "prepare-new-device",
            disk,
            device.name,
            verified.hash,
            verified.path,
        ])
        if outcome.ok {
            formatResult = "Device formatted and partitioned for DenPod (\(outcome.displayText)). Verified raw image SHA-256: \(verified.hash)."
            onPrepared?(verified)
            await writeBootstrapFilesAfterFormat()
        } else {
            error = outcome.displayText
        }
    }

    /// Once the new volume remounts, give it an empty `/denpod-index` and a
    /// real `.denpod/device.json`, so the first boot does not stop at E-09.
    /// Polls briefly because `partitionDisk` remounts asynchronously; if the
    /// volume has not appeared, says so rather than claiming the files.
    private func writeBootstrapFilesAfterFormat() async {
        let mountURL = URL(fileURLWithPath: "/Volumes/\(device.name)",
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
                        deviceName: device.name,
                        version: version,
                        bootloader: bootloader,
                        boardID: boardID)
                    formatResult = (formatResult ?? "")
                        + " An empty /denpod-index and .denpod/device.json have been written."
                } catch {
                    formatResult = (formatResult ?? "")
                        + " The volume mounted, but its bootstrap files could not be written: "
                        + error.localizedDescription
                }
                return
            }
            try? await Task.sleep(nanoseconds: 250_000_000)
        }
        formatResult = (formatResult ?? "")
            + " The volume has not remounted yet; its empty index and device.json "
            + "will be written on the next sync."
    }
}

// MARK: - small types

private struct FlowDescription: Identifiable, Sendable {
    let flow: UpdateFlow
    let title: String
    let steps: [UpdateStep]

    var id: UpdateFlow { flow }
}

// Internal so the prepare callback above can name this type across files.
struct VerifiedRawImage: Equatable {
    let path: String
    let hash: String
    let bytes: UInt64
    let verifiedAt: Date
}

private struct RepairTarget: Equatable {
    let id: String
    let name: String
    let bsdDisk: String?
    let bsdSlice: String?
    let failureCode: String?
}

private struct RepairOutcome: Equatable {
    let succeeded: Bool
    let exitCode: Int32
    let output: String
    let lostAndFound: [String]
    let finishedAt: Date
}

// MARK: - filesystem facts

/// The mounted slice (`disk7s2`), which is what `diskutil repairVolume` takes.
/// `ConnectedDevice.bsdDisk` is the whole disk (`disk7`), deliberately, because
/// the update and raw-image paths work on the whole device. The repair needs the
/// volume, so it asks `statfs` for the device path behind the mount.
/// The USB-attached device behind `disk`, when the attached device's media
/// children include it — the identity a shrouded-LUN assessment is made
/// from. Nil when no attached device claims the disk (a card reader).
// Internal: InstallWizardView makes the same assessment for its flash step.
func attachedDevice(forDisk disk: String?, in attached: AttachedDevice?) -> AttachedDevice? {
    guard let disk, let attached else { return nil }
    return attached.bsdDisks.map(DeviceSignature.rootDisk).contains(disk)
        ? attached : nil
}

/// `RawDiskFacts` for a whole-disk raw write to `disk`: the attached USB
/// identity behind it, if any, plus the caller's layout knowledge.
func rawDiskFacts(forDisk disk: String,
                  attached: AttachedDevice?,
                  wholeDiskLayoutKnown: Bool) -> RawDiskFacts {
    let match = attachedDevice(forDisk: disk, in: attached)
    return RawDiskFacts(usbProductName: match?.name,
                        usbVendorID: match?.vendorID,
                        usbProductID: match?.productID,
                        wholeDiskLayoutKnown: wholeDiskLayoutKnown)
}

// Internal: the install wizard's journal check needs the same mounted slice.
func mountedSlice(for volume: URL) -> String? {
    var info = statfs()
    guard statfs(volume.path, &info) == 0 else { return nil }

    let capacity = MemoryLayout.size(ofValue: info.f_mntfromname)
    let devicePath = withUnsafePointer(to: &info.f_mntfromname) { pointer in
        pointer.withMemoryRebound(to: CChar.self, capacity: capacity) {
            String(cString: $0)
        }
    }
    guard devicePath.hasPrefix("/dev/") else { return nil }

    let slice = String(devicePath.dropFirst("/dev/".count))
    return slice.hasPrefix("disk") ? slice : nil
}

// Internal: shared spellings for the install wizard, not re-derived there.
func boardText(_ board: UInt32) -> String {
    String(format: "0x%08X", board)
}

func bytesText(_ bytes: UInt64) -> String {
    ByteCountFormatter.string(fromByteCount: Int64(clamping: bytes),
                              countStyle: .file)
}

// MARK: - the firmware image (§7.8, §9.6)

/// A boot-partition image ready to write, and the facts the window reports.
///
/// `url` is what `DenPodHelper install-firmware` reads. For an ELF it is a
/// temporary the companion packed; for a `.part`/`.img` the person chose it is
/// that file. `source` names what the person actually picked, so the sentence
/// after the write is about their file and not a random temporary.
// Internal: the install wizard's flash step packs and writes through the same
// FirmwarePacker below, so there is one packing implementation (§3.1.2).
struct FirmwarePackage: Sendable {
    let url: URL
    let source: URL
    let bytes: UInt64
    let sha256: String
}

private enum FirmwarePackerError: Error, LocalizedError, Sendable {
    case unsupported(String)
    case workspaceNotFound
    case scriptNotFound(String)
    case pythonNotFound
    case packFailed(String)
    case emptyImage
    case notARecordsImage(String)

    var errorDescription: String? {
        switch self {
        case .unsupported(let ext):
            return "“\(ext.isEmpty ? "no extension" : ext)” is not a firmware image (.denpod, .elf, .part or .img)"
        case .workspaceNotFound:
            return "the DenPod workspace (tools/image/den_fw_pack.py) was not found; choose a packed .part instead"
        case .scriptNotFound(let path):
            return "tools/image/den_fw_pack.py was not found at \(path)"
        case .pythonNotFound:
            return "/usr/bin/python3 is not installed"
        case .packFailed(let detail):
            return "den_fw_pack.py refused the ELF: \(detail)"
        case .emptyImage:
            return "the packed image is empty"
        case .notARecordsImage(let detail):
            return "the image does not begin with the DENPBOOT record header: \(detail)"
        }
    }
}

/// §7.8's firmware step, as the arithmetic: pack the ELF into §9.6's records,
/// or verify that a chosen image already is one.
///
/// The pack is `tools/image/den_fw_pack.py --elf … --out-part … --part-origin
/// records --dev`: `records` means sector 0 of the file is the record area, so
/// the writer seeks to `0x4000` itself, and `--dev` is the development signing
/// key §10.4 documents as public on purpose. A release flow differs only in the
/// key, which is the owner's decision and not this window's.
enum FirmwarePacker {

    /// §9.6's `DEN_RECORDS_SECTOR`, and the seek the helper writes at.
    static let seekSectors: UInt64 = 0x4000

    /// The workspace's own build, or an explicit path in the environment.
    /// Searched relative to the process's directory and to the app bundle, so a
    /// developer run from the repository and a bundled run both find it.
    static func defaultImage() -> URL? {
        let fileManager = FileManager.default
        let environment = ProcessInfo.processInfo.environment
        if let path = environment["DENPOD_FIRMWARE_ELF"], !path.isEmpty {
            let url = URL(fileURLWithPath: path)
            if fileManager.fileExists(atPath: url.path) { return url }
        }
        guard let root = workspaceRoot() else { return nil }
        let elf = root.appendingPathComponent("build/firmware/firmware.elf")
        return fileManager.fileExists(atPath: elf.path) ? elf : nil
    }

    static func workspaceRoot() -> URL? {
        let fileManager = FileManager.default
        var starts: [URL] = [
            URL(fileURLWithPath: fileManager.currentDirectoryPath,
                isDirectory: true),
        ]
        let environment = ProcessInfo.processInfo.environment
        if let path = environment["DENPOD_WORKSPACE"], !path.isEmpty {
            starts.insert(URL(fileURLWithPath: path, isDirectory: true), at: 0)
        }
        if let resources = Bundle.main.resourceURL { starts.append(resources) }
        starts.append(Bundle.main.bundleURL.deletingLastPathComponent())

        for start in starts {
            var url = start
            for _ in 0..<10 {
                if fileManager.fileExists(
                    atPath: url.appendingPathComponent(
                        "tools/image/den_fw_pack.py").path) {
                    return url
                }
                let parent = url.deletingLastPathComponent()
                if parent.path == url.path { break }
                url = parent
            }
        }
        return nil
    }

    /// Prepare the image off the actor: packing runs `objcopy` and signs, and a
    /// window that freezes while a subprocess runs is the one thing a connected
    /// state must not do.
    static func prepare(_ image: URL) async throws -> FirmwarePackage {
        try await Task.detached(priority: .userInitiated) {
            try prepareSynchronously(image)
        }.value
    }

    private static func prepareSynchronously(_ image: URL) throws -> FirmwarePackage {
        switch image.pathExtension.lowercased() {
        case "elf":
            return try pack(elf: image)
        case "part", "img":
            return try verify(image)
        case "denpod":
            return try verifyDenpod(image)
        default:
            throw FirmwarePackerError.unsupported(image.pathExtension)
        }
    }

    private static func pack(elf: URL) throws -> FirmwarePackage {
        guard let root = workspaceRoot() else {
            throw FirmwarePackerError.workspaceNotFound
        }
        let script = root.appendingPathComponent("tools/image/den_fw_pack.py")
        guard FileManager.default.fileExists(atPath: script.path) else {
            throw FirmwarePackerError.scriptNotFound(script.path)
        }
        let python = URL(fileURLWithPath: "/usr/bin/python3")
        guard FileManager.default.isExecutableFile(atPath: python.path) else {
            throw FirmwarePackerError.pythonNotFound
        }

        let output = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPod-Firmware-\(UUID().uuidString).part")

        let process = Process()
        process.executableURL = python
        process.arguments = [
            script.path,
            "--elf", elf.path,
            "--out-part", output.path,
            "--part-origin", "records",
            "--dev",
        ]
        let stdoutPipe = Pipe()
        let stderrPipe = Pipe()
        process.standardOutput = stdoutPipe
        process.standardError = stderrPipe

        do {
            try process.run()
        } catch {
            throw FirmwarePackerError.packFailed(error.localizedDescription)
        }
        let stdout = String(
            decoding: stdoutPipe.fileHandleForReading.readDataToEndOfFile(),
            as: UTF8.self)
        let stderr = String(
            decoding: stderrPipe.fileHandleForReading.readDataToEndOfFile(),
            as: UTF8.self)
        process.waitUntilExit()

        guard process.terminationStatus == 0 else {
            let detail = [stderr, stdout]
                .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
                .first { !$0.isEmpty }
                ?? "exit \(process.terminationStatus)"
            throw FirmwarePackerError.packFailed(detail)
        }

        let size = try fileSize(output)
        guard size > 0 else { throw FirmwarePackerError.emptyImage }
        let magic = try firstBytes(output, count: 8)
        guard magic == Array("DENPBOOT".utf8) else {
            throw FirmwarePackerError.notARecordsImage(
                "the packed file does not start at the record area")
        }
        let hash = try ContentHash.of(fileAt: output)
        return FirmwarePackage(url: output, source: elf, bytes: size,
                               sha256: hash.hex)
    }

    /// A `.part`/`.img` in either origin: records (`DENPBOOT` at offset 0)
    /// or partition (`DENPBOOT` at sector 0x4000 — the helper skips the
    /// prefix, so the MBR/Apple area is never written).
    private static func verify(_ image: URL) throws -> FirmwarePackage {
        let size = try fileSize(image)
        guard size > 0 else { throw FirmwarePackerError.emptyImage }
        let magic = try firstBytes(image, count: 8)
        let partitionBase = 0x4000 * BootManifestRecord.sectorBytes
        let atRecordArea: [UInt8] = size >= UInt64(partitionBase + 8)
            ? (try? bytesAt(image, offset: partitionBase, count: 8)) ?? []
            : []
        guard magic == Array("DENPBOOT".utf8)
                || atRecordArea == Array("DENPBOOT".utf8) else {
            throw FirmwarePackerError.notARecordsImage(
                "the file does not begin with the DENPBOOT record header "
                + "at offset 0 or at sector 0x4000; pack the ELF or choose "
                + "a .part/.img this tool wrote")
        }
        let hash = try ContentHash.of(fileAt: image)
        return FirmwarePackage(url: image, source: image, bytes: size,
                               sha256: hash.hex)
    }

    /// A dual-slot `.denpod` package, proved by `FirmwareUpdatePackage`
    /// before it is staged (Sync Mode) or compared with a release manifest.
    private static func verifyDenpod(_ image: URL) throws -> FirmwarePackage {
        let package = try FirmwareUpdatePackage.inspect(at: image)
        let hash = try ContentHash.of(fileAt: image)
        return FirmwarePackage(url: image, source: image,
                               bytes: package.totalBytes, sha256: hash.hex)
    }

    private static func bytesAt(_ url: URL, offset: Int, count: Int) throws -> [UInt8] {
        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        try handle.seek(toOffset: UInt64(offset))
        let data = try handle.read(upToCount: count) ?? Data()
        return Array(data)
    }

    private static func fileSize(_ url: URL) throws -> UInt64 {
        let values = try url.resourceValues(forKeys: [.fileSizeKey])
        return UInt64(values.fileSize ?? 0)
    }

    private static func firstBytes(_ url: URL, count: Int) throws -> [UInt8] {
        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        let data = try handle.read(upToCount: count) ?? Data()
        return Array(data)
    }
}

/// The whole disks the firmware write may target.
///
/// Only `/dev/disk<digits>` whole disks are considered, `disk0` is never in the
/// list, and `diskutil info -plist` must answer that the disk is not internal
/// (or is removable/ejectable). A disk whose facts cannot be read is left out:
/// the safe answer to "may I write this?" when nothing is known is no.
enum FirmwareDisks {

    struct Candidate: Identifiable, Equatable, Sendable {
        let bsdDisk: String
        let name: String
        let bytes: UInt64

        var id: String { bsdDisk }

        var sizeText: String {
            ByteCountFormatter.string(fromByteCount: Int64(clamping: bytes),
                                      countStyle: .file)
        }
    }

    static func isSystemDisk(_ disk: String) -> Bool {
        guard disk.hasPrefix("disk") else { return false }
        let digits = disk.dropFirst(4)
        guard !digits.isEmpty,
              digits.allSatisfy({ $0 >= "0" && $0 <= "9" }) else { return false }
        return digits.drop(while: { $0 == "0" }).isEmpty
    }

    static func externalWholeDisks() -> [Candidate] {
        guard let names = try? FileManager.default
            .contentsOfDirectory(atPath: "/dev") else { return [] }

        let disks = Set(names.filter { name in
            guard name.hasPrefix("disk") else { return false }
            let digits = name.dropFirst(4)
            return !digits.isEmpty
                && digits.allSatisfy { $0 >= "0" && $0 <= "9" }
        })

        var candidates: [Candidate] = []
        for disk in disks.sorted(by: { number(of: $0) < number(of: $1) }) {
            guard !isSystemDisk(disk) else { continue }
            guard let info = diskInfo(disk) else { continue }

            let internalDisk = (info["Internal"] as? NSNumber)?.boolValue ?? true
            let removable = (info["RemovableMedia"] as? NSNumber)?.boolValue ?? false
            let ejectable = (info["Ejectable"] as? NSNumber)?.boolValue ?? false
            guard !internalDisk || removable || ejectable else { continue }

            let name = info["MediaName"] as? String
                ?? info["VolumeName"] as? String
                ?? disk
            let size = (info["Size"] as? NSNumber)?.uint64Value ?? 0
            candidates.append(Candidate(bsdDisk: disk, name: name, bytes: size))
        }
        return candidates
    }

    private static func number(of disk: String) -> Int {
        Int(disk.dropFirst(4)) ?? Int.max
    }

    private static func diskInfo(_ disk: String) -> [String: Any]? {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/sbin/diskutil")
        process.arguments = ["info", "-plist", disk]
        let stdout = Pipe()
        process.standardOutput = stdout
        process.standardError = Pipe()

        do {
            try process.run()
        } catch {
            return nil
        }
        let data = stdout.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        guard process.terminationStatus == 0 else { return nil }

        return (try? PropertyListSerialization.propertyList(
            from: data, options: [], format: nil)) as? [String: Any]
    }
}

/// The one-click path for a device whose boot partition the cable cannot reach.
/// The sheet names the disk it will write, refuses to confirm without one, and
/// never offers `disk0`.
private struct FirmwareDiskPickerSheet: View {
    let onWrite: (String) -> Void

    @Environment(\.dismiss) private var dismiss

    @State private var candidates: [FirmwareDisks.Candidate] = []
    @State private var selected: String?
    @State private var hasScanned = false

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            VStack(alignment: .leading, spacing: 6) {
                Text("Firmware")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Text("Write to SD Card / Disk")
                    .font(DenPodTheme.displayFont)
                    .foregroundStyle(DenPodTheme.ink)
            }
            .padding(.bottom, 8)
            .denPodBlockHairline()

            Text("This writes the packed boot-partition image to the raw device at sector 0x4000. It overwrites the firmware record area and cannot be undone. The macOS startup disk is never offered.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            if candidates.isEmpty {
                Text(hasScanned
                     ? "No external disk is attached. Insert the iFlash card (or the SD card reader) and press Refresh."
                     : "Looking for external disks…")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            } else {
                VStack(alignment: .leading, spacing: 0) {
                    ForEach(candidates) { candidate in
                        Button {
                            selected = candidate.bsdDisk
                        } label: {
                            HStack(alignment: .firstTextBaseline, spacing: 16) {
                                VStack(alignment: .leading, spacing: 3) {
                                    Text("/dev/\(candidate.bsdDisk)")
                                        .font(DenPodTheme.nameFont)
                                        .foregroundStyle(DenPodTheme.ink)
                                    Text(candidate.name)
                                        .font(DenPodTheme.metaFont)
                                        .foregroundStyle(DenPodTheme.muted)
                                }
                                Spacer(minLength: 12)
                                Text(candidate.sizeText)
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                            }
                            .padding(.vertical, 8)
                            .padding(.leading, 12)
                            .contentShape(Rectangle())
                        }
                        .buttonStyle(.plain)
                        .denPodSelectionMark(isSelected: selected == candidate.bsdDisk,
                                             accent: DenPodTheme.ink)
                    }
                }
            }

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Refresh") {
                    Task { await scan() }
                }
                Spacer()
                Button("Cancel") {
                    dismiss()
                }
                .keyboardShortcut(.cancelAction)
                Button("Write Firmware") {
                    guard let selected else { return }
                    onWrite(selected)
                }
                .disabled(selected == nil)
                .keyboardShortcut(.defaultAction)
            }
        }
        .padding(28)
        .frame(width: 560, alignment: .leading)
        .background(DenPodTheme.canvas)
        .task { await scan() }
    }

    private func scan() async {
        candidates = await Task.detached(priority: .userInitiated) {
            FirmwareDisks.externalWholeDisks()
        }.value
        if let selected,
           !candidates.contains(where: { $0.bsdDisk == selected }) {
            self.selected = nil
        }
        hasScanned = true
    }
}

/// The repair fallback for a device USB attach has not mapped: name a whole
/// external disk directly as the repair target. The candidate list is the
/// firmware picker's own (`FirmwareDisks.externalWholeDisks()`), which never
/// offers `disk0`.
private struct RepairDiskPickerSheet: View {
    let onSelect: (String) -> Void

    @Environment(\.dismiss) private var dismiss

    @State private var candidates: [FirmwareDisks.Candidate] = []
    @State private var selected: String?
    @State private var hasScanned = false

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            VStack(alignment: .leading, spacing: 6) {
                Text("Repair")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Text("Select External Disk")
                    .font(DenPodTheme.displayFont)
                    .foregroundStyle(DenPodTheme.ink)
            }
            .padding(.bottom, 8)
            .denPodBlockHairline()

            Text("Use this only when the DenPod has not mapped over USB automatically. The chosen whole disk becomes the repair target (its whole-disk spelling, for a Sync Mode superfloppy). The macOS startup disk is never offered.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            if candidates.isEmpty {
                Text(hasScanned
                     ? "No external disk is attached. Insert the iFlash card (or the SD card reader) and press Refresh."
                     : "Looking for external disks…")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            } else {
                VStack(alignment: .leading, spacing: 0) {
                    ForEach(candidates) { candidate in
                        Button {
                            selected = candidate.bsdDisk
                        } label: {
                            HStack(alignment: .firstTextBaseline, spacing: 16) {
                                VStack(alignment: .leading, spacing: 3) {
                                    Text("/dev/\(candidate.bsdDisk)")
                                        .font(DenPodTheme.nameFont)
                                        .foregroundStyle(DenPodTheme.ink)
                                    Text(candidate.name)
                                        .font(DenPodTheme.metaFont)
                                        .foregroundStyle(DenPodTheme.muted)
                                }
                                Spacer(minLength: 12)
                                Text(candidate.sizeText)
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                            }
                            .padding(.vertical, 8)
                            .padding(.leading, 12)
                            .contentShape(Rectangle())
                        }
                        .buttonStyle(.plain)
                        .denPodSelectionMark(isSelected: selected == candidate.bsdDisk,
                                              accent: DenPodTheme.ink)
                    }
                }
            }

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Refresh") {
                    Task { await scan() }
                }
                Spacer()
                Button("Cancel") {
                    dismiss()
                }
                .keyboardShortcut(.cancelAction)
                Button("Use This Disk") {
                    guard let selected else { return }
                    onSelect(selected)
                }
                .disabled(selected == nil)
                .keyboardShortcut(.defaultAction)
            }
        }
        .padding(28)
        .frame(width: 560, alignment: .leading)
        .background(DenPodTheme.canvas)
        .task { await scan() }
    }

    private func scan() async {
        candidates = await Task.detached(priority: .userInitiated) {
            FirmwareDisks.externalWholeDisks()
        }.value
        if let selected,
           !candidates.contains(where: { $0.bsdDisk == selected }) {
            self.selected = nil
        }
        hasScanned = true
    }
}
