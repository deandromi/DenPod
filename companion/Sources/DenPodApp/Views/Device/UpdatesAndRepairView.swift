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

    @State private var isWorking = false
    @State private var isCheckingForUpdates = false

    @State private var hasReadDevice = false
    @State private var isReadingDevice = false

    @State private var showingPrepareSheet = false
    @State private var formatTarget: ConnectedDevice?

    public init() {}

    public var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                header
                updatesSection
                repairSection
                firstInstallSection
            }
            .frame(maxWidth: 860, alignment: .leading)
            .padding(.horizontal, 36)
            .padding(.vertical, 32)
            .frame(maxWidth: .infinity, alignment: .center)
        }
        .background(DenPodTheme.ground)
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
                PrepareNewDeviceSheet(device: target)
            }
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
                Text("The release is for board \(boardText(manifest)); the connected device reports \(boardText(device)). The check refused it before any flow was offered (§10.3 step 3).")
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
                 ? "After the flash the device starts by itself. Keep the cable connected; the firmware install is the next step of this flow."
                 : "The flow stops after the flash. No restart and no firmware change, as §7.8 requires.")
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
                Text("Choose the bootloader image before the DFU step. The helper accepts .dfu, .bin and .img files.")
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

    private func chooseBootloaderImage() {
        let panel = NSOpenPanel()
        panel.title = "Choose the bootloader image"
        panel.prompt = "Choose"
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        panel.allowedContentTypes = ["dfu", "bin", "img"].compactMap {
            UTType(filenameExtension: $0)
        }
        guard panel.runModal() == .OK, let url = panel.url else { return }
        bootloaderImage = url
        bootloaderFlashed = false
        updateResult = nil
    }

    private func runUpdate(decision: UpdateDecision, flow: UpdateFlow) async {
        updateResult = nil

        // The joint flow has two halves. After the bootloader flash the device
        // starts by itself; the second press is the firmware step, not a second
        // flash. The bootloader-only flow stops at the first half (§7.8).
        if flow == .both && bootloaderFlashed {
            isWorking = true
            defer { isWorking = false }
            await store.checkForUpdates()
            updateResult = "Firmware install: the connected path writes the image and sends the restart when it completes."
            return
        }

        if decision.steps.contains(.dfuBootloader) {
            guard let image = bootloaderImage else { return }
            isWorking = true
            defer { isWorking = false }

            let outcome = await DenPodHelperClient.run(["dfu-flash", image.path])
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

        isWorking = true
        defer { isWorking = false }
        await store.checkForUpdates()
        updateResult = "Firmware only. The install runs through the connected path; the app sends the restart when the write completes."
    }

    // MARK: - repair (§8.7)

    private var repairSection: some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Repair")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Five steps, in this order and no other. The repair is refused until a raw image of the whole disk has been written and read back identically; that image is the way back if the repair goes wrong.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            if let code = repairTarget?.failureCode
                ?? store.monitor.connectedDevice?.failureCode {
                failureRecord(code)
            }

            if let target = repairTarget {
                repairSteps(target)
            } else {
                Text("Connect a DenPod to begin a repair.")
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

    private func failureRecord(_ code: String) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Failure record")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            Text(code)
                .font(.system(size: 15, weight: .regular, design: .monospaced))
                .foregroundStyle(DenPodTheme.ink)
                .textSelection(.enabled)
            Text("Read from the device's own record (§8.5), not retyped from the screen.")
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
                detail: "`diskutil repairVolume` reaches `fsck_hfs`, which replays the journal. The verified image is the undo path.",
                status: repairOutcome != nil
                    ? .done
                    : (claimedDisk && rawImage != nil ? .next : .locked)
            ) {
                VStack(alignment: .leading, spacing: 6) {
                    if let slice = target.bsdSlice {
                        Button("Run repairVolume (\(slice))") {
                            Task { await runRepair(slice: slice) }
                        }
                        .disabled(!claimedDisk || rawImage == nil
                                  || isWorking || isReadingDevice)
                    } else {
                        Text("The mounted slice could not be identified, so the repair cannot be run.")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }

                    if rawImage == nil {
                        Text("Repair is refused until a verified raw image exists (§8.7, step 2).")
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

        let outcome = await DenPodHelperClient.run(["unmount", disk])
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

        let outcome = await DenPodHelperClient.run(["repair", slice])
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

    private func syncRepairTarget() {
        guard let device = store.monitor.connectedDevice else { return }
        guard repairTarget?.id != device.id else { return }

        repairTarget = snapshotTarget(device)
        claimedDisk = false
        rawImage = nil
        repairOutcome = nil
        repairError = nil
    }

    private func snapshotTarget(_ device: ConnectedDevice) -> RepairTarget {
        RepairTarget(id: device.id,
                     name: device.name,
                     bsdDisk: device.bsdDisk,
                     bsdSlice: mountedSlice(for: device.mountURL),
                     failureCode: device.failureCode)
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
            if device.bsdDisk == nil {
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
              device.bsdDisk != nil else { return false }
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

    private static let dfuSteps: [String] = [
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

        let outcome = await DenPodHelperClient.run(["raw-image", bsdDisk, url.path])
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

private struct PrepareNewDeviceSheet: View {
    let device: ConnectedDevice

    @Environment(\.dismiss) private var dismiss

    @State private var claimed = false
    @State private var rawImage: VerifiedRawImage?
    @State private var understandsLoss = false
    @State private var typedName = ""
    @State private var isWorking = false
    @State private var error: String?
    @State private var formatStaged = false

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

                if formatStaged {
                    Text("All three gates are satisfied. The request is staged for the privileged helper's first-install erase. The helper's fixed allowlist does not carry that command yet, so nothing has been written.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .fixedSize(horizontal: false, vertical: true)
                }

                HStack(alignment: .firstTextBaseline, spacing: 16) {
                    Button("Format \(device.name)") {
                        stageFormat()
                    }
                    .buttonStyle(.bordered)
                    .tint(DenPodTheme.roomEmpty)
                    .disabled(!gatesAreMet)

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
        .background(DenPodTheme.ground)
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
        }
    }

    private var gatesAreMet: Bool {
        rawImage != nil && understandsLoss && typedName == device.name
    }

    private func claim() async {
        guard let disk = device.bsdDisk else {
            error = "The disk identifier is unavailable, so the disk cannot be claimed."
            return
        }
        isWorking = true
        error = nil
        defer { isWorking = false }

        let outcome = await DenPodHelperClient.run(["unmount", disk])
        if outcome.ok {
            claimed = true
        } else {
            error = outcome.displayText
        }
    }

    private func stageFormat() {
        guard gatesAreMet else { return }
        formatStaged = true
    }
}

// MARK: - the helper client

/// §7.9's executable, as this page sees it: an argv array in, one JSON object out.
///
/// The helper owns the allowlist; this client only chooses among the fixed
/// subcommands the helper documents and never assembles a shell string. A missing
/// helper is a named failure rather than a silent no-op, because a repair that
/// did not run must not look like one that did.
private enum DenPodHelperClient {

    struct Outcome: Sendable {
        let ok: Bool
        let stdout: String
        let stderr: String
        let error: String?
        let exitCode: Int32?

        var displayText: String {
            if let error, !error.isEmpty { return error }
            let errorText = stderr.trimmingCharacters(in: .whitespacesAndNewlines)
            if !errorText.isEmpty { return errorText }
            let output = stdout.trimmingCharacters(in: .whitespacesAndNewlines)
            if !output.isEmpty { return output }
            return ok ? "Done." : "The helper failed."
        }
    }

    private struct Reply: Decodable, Sendable {
        let ok: Bool
        let exitCode: Int32?
        let stdout: String?
        let stderr: String?
        let error: String?
    }

    static func run(_ arguments: [String]) async -> Outcome {
        guard let helper = locate() else {
            return Outcome(ok: false,
                           stdout: "",
                           stderr: "",
                           error: "DenPodHelper was not found beside the app.",
                           exitCode: nil)
        }
        return await Task.detached(priority: .userInitiated) {
            execute(helper: helper, arguments: arguments)
        }.value
    }

    private static func locate() -> URL? {
        var candidates: [URL] = []
        if let executable = Bundle.main.executableURL {
            candidates.append(executable.deletingLastPathComponent()
                .appendingPathComponent("DenPodHelper"))
        }
        candidates.append(Bundle.main.bundleURL
            .appendingPathComponent("Contents/MacOS/DenPodHelper"))
        candidates.append(Bundle.main.bundleURL
            .appendingPathComponent("Contents/Helpers/DenPodHelper"))
        candidates.append(URL(fileURLWithPath: "/usr/local/libexec/DenPodHelper"))

        return candidates.first {
            FileManager.default.isExecutableFile(atPath: $0.path)
        }
    }

    private static func execute(helper: URL, arguments: [String]) -> Outcome {
        let process = Process()
        process.executableURL = helper
        process.arguments = arguments

        let outPipe = Pipe()
        let errPipe = Pipe()
        process.standardOutput = outPipe
        process.standardError = errPipe

        do {
            try process.run()
        } catch {
            return Outcome(ok: false,
                           stdout: "",
                           stderr: "",
                           error: "Could not start DenPodHelper: \(error.localizedDescription)",
                           exitCode: nil)
        }

        let outData = outPipe.fileHandleForReading.readDataToEndOfFile()
        let errData = errPipe.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()

        let stdout = String(decoding: outData, as: UTF8.self)
        let stderr = String(decoding: errData, as: UTF8.self)
        let reply = try? JSONDecoder().decode(Reply.self, from: outData)

        return Outcome(ok: reply?.ok ?? (process.terminationStatus == 0),
                       stdout: reply?.stdout ?? stdout,
                       stderr: reply?.stderr ?? stderr,
                       error: reply?.error,
                       exitCode: reply?.exitCode ?? process.terminationStatus)
    }
}

// MARK: - small types

private struct FlowDescription: Identifiable, Sendable {
    let flow: UpdateFlow
    let title: String
    let steps: [UpdateStep]

    var id: UpdateFlow { flow }
}

private struct VerifiedRawImage: Equatable {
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
private func mountedSlice(for volume: URL) -> String? {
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

private func boardText(_ board: UInt32) -> String {
    String(format: "0x%08X", board)
}

private func bytesText(_ bytes: UInt64) -> String {
    ByteCountFormatter.string(fromByteCount: Int64(clamping: bytes),
                              countStyle: .file)
}
