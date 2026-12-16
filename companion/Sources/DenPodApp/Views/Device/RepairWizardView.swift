// DenPod companion — the guided automatic Repair & Recovery wizard.
//
// Draws `RepairWizardController` (State/RepairWizard.swift): claim the
// disk, check the HFS+ journal read-only, optionally create a verified
// raw backup first, unlock Service Mode write access when it is held
// read-only, repair, relock and safely eject — in that order. The
// morphing medallion is the one centrepiece; every headline below is a
// drawing of the controller's phase, never a second copy of its logic.

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

struct RepairWizardView: View {
    @Environment(\.dismiss) private var dismiss

    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    private let monitor: DeviceMonitor
    private let store: CompanionStore

    @State private var controller: RepairWizardController
    @State private var showingDiskPicker = false
    @State private var baseline: [String: ContentHash]?
    @State private var repairSerial: String?
    @State private var fileReport: RepairFileReport?
    @State private var checkingFiles = false

    /// The phase-to-medallion mapping, kept as a pure function so the
    /// suites can pin every case without drawing the view.
    static func morphVisualState(for phase: RepairWizardPhase) -> RepairMorphVisualState {
        switch phase {
        case .preStart: return .ready
        case .claiming, .probing: return .scanning
        case .backingUp: return .backingUp
        case .awaitingUnlock: return .awaitingUnlock
        case .repairing, .ejecting: return .repairing
        case let .succeeded(result): return result.ejected ? .succeeded : .failed
        case .failed: return .failed
        }
    }

    init(monitor: DeviceMonitor, store: CompanionStore) {
        self.monitor = monitor
        self.store = store
        _controller = State(initialValue: RepairWizardController(
            targetResolver: { [weak monitor] in
                // Capture the monitor's facts on the main actor, then run
                // the resolver (and its diskutil plist read) off it.
                let connected = await MainActor.run { monitor?.connectedDevice }
                let attached = await MainActor.run { monitor?.attachedDevice }
                return await Task.detached(priority: .utility) {
                    RepairTargetResolver.resolve(
                        connected: connected,
                        attached: attached,
                        mountedSliceProvider: { mountedSlice(for: $0) },
                        plistProvider: {
                            RepairWizardController.safeDiskutilListPlist(wholeDisk: $0)
                        })
                }.value
            },
            diskSizeProvider: { [weak monitor] disk in
                if let connected = await MainActor.run(body: { monitor?.connectedDevice }),
                   connected.bsdDisk == disk, connected.totalBytes > 0 {
                    return connected.totalBytes
                }
                return await Task.detached(priority: .utility) {
                    FirmwareDisks.externalWholeDisks()
                        .first(where: { $0.bsdDisk == disk })?.bytes
                }.value
            },
            serviceModeStateProvider: { [weak store] in
                (isServiceMode: store?.isServiceMode ?? false,
                 isReadOnly: store?.serviceModeReadOnly ?? false)
            },
            unlockRequester: { [weak store] in
                await store?.requestServiceWriteUnlock() ?? .failed("Store unavailable")
            },
            relockRequester: { [weak store] in
                await store?.relockServiceMode()
            }))
    }

    private var morphVisualState: RepairMorphVisualState {
        Self.morphVisualState(for: controller.phase)
    }

    private var backupProgress: Double? {
        if case .backingUp(let fraction, _, _) = controller.phase {
            return fraction
        }
        return nil
    }

    /// The facts whose change re-resolves the repair target: the mounted
    /// device, and the USB-attached device behind it.
    private var presenceKey: String {
        [
            monitor.connectedDevice?.id ?? "",
            monitor.attachedDevice?.name ?? "",
            String(monitor.attachedDevice?.isMounted ?? false),
            monitor.attachedDevice?.bsdDisks.joined(separator: ",") ?? "",
            String(monitor.attachedDevice?.isServiceMode ?? false),
            monitor.attachedDevice?.serial ?? "",
            String(monitor.attachedDevice?.isDFU ?? false),
        ].joined(separator: "|")
    }

    var body: some View {
        VStack(spacing: 0) {
            HStack(alignment: .top, spacing: 24) {
                header
                Spacer(minLength: 0)
                RepairMorphingStatusIcon(state: morphVisualState, progress: backupProgress,
                                         accent: store.accent.color, size: 96)
                    .animation(reduceMotion ? nil : .easeInOut(duration: 0.25), value: morphVisualState)
            }
            .padding(.horizontal, 32)
            .padding(.top, 28)
            recoverySteps.padding(.horizontal, 32).padding(.vertical, 16)
            Divider()
            ScrollView {
                VStack(alignment: .leading, spacing: 20) {
                    statusRow
                    heroContent
                }
                .padding(.horizontal, 32)
                .padding(.vertical, 20)
            }
            Divider()
            footer.padding(.horizontal, 32).padding(.vertical, 18)
        }
        .frame(minWidth: 620, idealWidth: 700, minHeight: 500, idealHeight: 630)
        .background(DenPodTheme.canvas)
        .interactiveDismissDisabled(!controller.canDismiss)
        .task {
            await controller.refreshTarget()
        }
        .onChange(of: presenceKey) { _, _ in
            guard controller.phase == .preStart else { return }
            Task { await controller.refreshTarget() }
        }
        .onDisappear {
            controller.endSession()
        }
        .sheet(isPresented: $showingDiskPicker) {
            ExternalDiskPickerSheet(
                title: "Select External Disk",
                message: "Use this only when the DenPod has not mapped over USB automatically. The chosen whole disk becomes the repair target. The macOS startup disk is never offered.",
                confirmTitle: "Use This Disk") { disk in
                showingDiskPicker = false
                Task { await controller.selectManualDisk(disk) }
            }
        }
    }

    // MARK: - header and status pills

    private var header: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("DenPod")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            Text("Repair your iPod")
                .font(DenPodTheme.displayFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Check the music volume first. If it needs repair, DenPod follows your backup choice before making changes.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    private var recoverySteps: some View {
        let step: Int
        switch controller.phase {
        case .preStart, .claiming, .probing: step = 0
        case .backingUp: step = 1
        case .awaitingUnlock, .repairing: step = 2
        case .ejecting, .succeeded: step = 3
        case .failed: step = -1
        }
        return HStack(spacing: 8) {
            ForEach(Array(["Check", "Backup", "Repair", "Eject"].enumerated()), id: \.offset) { index, name in
                if index > 0 { Rectangle().fill(DenPodTheme.hairline).frame(height: 1) }
                Text(name)
                    .font(DenPodTheme.metaFont)
                    .fontWeight(index == step ? .bold : .regular)
                    .foregroundStyle(index == step ? DenPodTheme.ink : DenPodTheme.muted)
                    .padding(.vertical, 5)
                    .padding(.horizontal, 8)
                    .background(index == step ? store.accent.color.opacity(0.14) : Color.clear, in: Capsule())
                    .accessibilityAddTraits(index == step ? .isSelected : [])
            }
        }
    }

    private var statusRow: some View {
        HStack(spacing: 8) {
            targetPill
            modePill
            Spacer(minLength: 0)
        }
    }

    private var targetPill: some View {
        Group {
            if let target = controller.target, let disk = target.bsdDisk {
                if let slice = target.bsdSlice {
                    UpdatesChrome.pill("/dev/\(disk) · \(slice)",
                                       color: DenPodTheme.roomSync)
                } else {
                    UpdatesChrome.pill("/dev/\(disk)", color: store.accent.color)
                }
            } else {
                UpdatesChrome.pill("No repair target yet", color: DenPodTheme.muted)
            }
        }
    }

    private var modePill: some View {
        let (text, color) = phasePillContent
        return UpdatesChrome.pill(text, color: color)
    }

    private var isE08Recovery: Bool {
        if controller.target?.failureCode == "E-08" { return true }
        if store.monitor.connectedDevice?.failureCode == "E-08" { return true }
        return store.monitor.connectedDevice == nil
            && store.monitor.attachedDevice != nil
            && store.monitor.attachedDevice?.isDFU != true
    }

    private var phasePillContent: (text: String, color: Color) {
        switch controller.phase {
        case .preStart:
            if isE08Recovery {
                return ("E-08 Recovery", DenPodTheme.roomError)
            }
            if store.isServiceMode {
                return store.serviceModeReadOnly
                    ? ("Service Mode · Read-Only", DenPodTheme.roomError)
                    : ("Service Mode · Unlocked", DenPodTheme.roomSync)
            }
            if store.monitor.connectedDevice != nil
                || store.monitor.attachedDevice != nil {
                return ("Sync Mode", store.accent.color)
            }
            return ("No device", DenPodTheme.muted)
        case .claiming:
            return ("Claiming disk…", store.accent.color)
        case .probing:
            return ("Checking journal…", store.accent.color)
        case .backingUp:
            return ("Creating verified backup…", store.accent.color)
        case .awaitingUnlock:
            return ("Awaiting Centre hold…", store.accent.color)
        case .repairing:
            return ("Repairing volume…", DenPodTheme.roomSync)
        case .ejecting:
            return ("Safely ejecting…", DenPodTheme.roomSync)
        case let .succeeded(result):
            if !result.ejected { return ("Eject required", DenPodTheme.roomEmpty) }
            return (result.ranRepair ? "Repair completed" : "Check completed", DenPodTheme.roomSync)
        case .failed:
            return ("Repair failed", DenPodTheme.roomEmpty)
        }
    }

    // MARK: - hero card

    @ViewBuilder
    private var heroContent: some View {
        switch controller.phase {
        case .preStart:
            preStartContent
        case .claiming:
            claimingContent
        case .probing:
            probingContent
        case .backingUp(let fraction, let bytesWritten, let totalBytes):
            backingUpContent(fraction: fraction, bytesWritten: bytesWritten,
                             totalBytes: totalBytes)
        case .awaitingUnlock(let attempt):
            awaitingUnlockContent(attempt: attempt)
        case .repairing:
            repairingContent
        case .ejecting:
            ejectingContent
        case .succeeded(let result):
            succeededContent(result)
        case .failed(let failure):
            failedContent(failure)
        }
    }

    @ViewBuilder
    private var preStartContent: some View {
        VStack(alignment: .leading, spacing: 16) {
            heroHeadline("Before you begin")
                .frame(maxWidth: .infinity)

            VStack(alignment: .leading, spacing: 8) {
                UpdatesChrome.infoRow("Device",
                                      controller.target?.name ?? "No device connected")
                UpdatesChrome.infoRow("Target", targetText)
            }

            Button("Select External Disk…") {
                showingDiskPicker = true
            }
            .buttonStyle(.glass)
            .help("Choose a whole disk manually when the DenPod has not mapped over USB automatically.")

            backupChoiceSection
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    private var targetText: String {
        guard let target = controller.target, let disk = target.bsdDisk else {
            return "HFS+ slice not identified"
        }
        if let slice = target.bsdSlice {
            return "/dev/\(disk) · \(slice)"
        }
        return "/dev/\(disk)"
    }

    private var backupChoiceSection: some View {
        VStack(alignment: .leading, spacing: 8) {
            backupOption(
                title: "Continue without a backup",
                detail: "Check the music volume and repair it if necessary. You won’t have a disk image to restore.",
                isSelected: controller.backupChoice == .skip) {
                controller.backupChoice = .skip
            }

            backupOption(
                title: "Create verified raw backup first",
                detail: "Save a verified copy before repair. Your Mac needs enough free space for the entire iPod.",
                isSelected: controller.backupChoice == .create) {
                controller.backupChoice = .create
            }

            if controller.backupChoice == .create {
                backupDestinationSection
            }
        }
    }

    private func backupOption(title: String, detail: String, isSelected: Bool,
                              action: @escaping () -> Void) -> some View {
        Button(action: action) {
            VStack(alignment: .leading, spacing: 4) {
                Text(title)
                    .font(DenPodTheme.infoFont.weight(.semibold))
                Text(detail)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .padding(12)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(DenPodTheme.canvas, in: RoundedRectangle(cornerRadius: 12))
            .overlay {
                RoundedRectangle(cornerRadius: 12)
                    .stroke(isSelected ? store.accent.color
                                       : DenPodTheme.hairline.opacity(0.6),
                            lineWidth: isSelected ? 1.5 : 1)
            }
            .denPodSelectionMark(isSelected: isSelected, accent: store.accent.color)
        }
        .buttonStyle(.plain)
    }

    @ViewBuilder
    private var backupDestinationSection: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .center, spacing: 12) {
                Text(controller.backupDestinationURL?.path ?? "No destination chosen")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)
                    .truncationMode(.middle)

                Spacer(minLength: 12)

                Button("Choose Backup Location…") {
                    chooseBackupLocation()
                }
                .buttonStyle(.glass)
                .help("Choose where to save the verified raw backup image.")
            }

            if let caption = backupSizeCaption {
                Text(caption)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(controller.insufficientFreeSpace
                                     ? DenPodTheme.roomEmpty
                                     : DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if controller.verifiedBackup != nil {
                Text("Verified backup already captured for this session — will be reused.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomSync)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private var backupSizeCaption: String? {
        let disk = controller.targetDiskBytes.map { "Disk size: ~\(bytesText($0))" }
        let free = controller.destinationFreeBytes
            .map { "Free on destination: \(bytesText($0))" }
        switch (disk, free) {
        case let (disk?, free?):
            return "\(disk) · \(free)"
        case let (disk?, nil):
            return disk
        case let (nil, free?):
            return free
        case (nil, nil):
            return nil
        }
    }

    private func chooseBackupLocation() {
        let panel = NSSavePanel()
        panel.title = "Choose Backup Location"
        panel.prompt = "Save Backup"
        panel.canCreateDirectories = true
        let safeName = (controller.target?.name ?? "DenPod")
            .replacingOccurrences(of: "/", with: "-")
            .replacingOccurrences(of: ":", with: "-")
        panel.nameFieldStringValue = "\(safeName)-raw.img"
        if let type = UTType(filenameExtension: "img") {
            panel.allowedContentTypes = [type]
        }
        guard panel.runModal() == .OK, let url = panel.url else { return }
        controller.selectBackupDestination(url)
    }

    private var claimingContent: some View {
        VStack(alignment: .center, spacing: 16) {
            heroHeadline("Claiming disk…")
            heroCopy("Unmounting the whole disk so macOS cannot interfere while repairing.")
        }
        .frame(maxWidth: .infinity)
    }

    private var probingContent: some View {
        VStack(alignment: .center, spacing: 16) {
            heroHeadline("Checking journal (read-only)…")
            heroCopy("Running a fast read-only check on the HFS+ journal.")
        }
        .frame(maxWidth: .infinity)
    }

    private func backingUpContent(fraction: Double?, bytesWritten: UInt64,
                                  totalBytes: UInt64?) -> some View {
        VStack(alignment: .center, spacing: 16) {
            heroHeadline("Creating verified raw backup…")
            heroCopy(backingUpProgressText(fraction: fraction,
                                           bytesWritten: bytesWritten,
                                           totalBytes: totalBytes))
            heroCopy("Do not unplug the cable.")
        }
        .frame(maxWidth: .infinity)
    }

    private func backingUpProgressText(fraction: Double?, bytesWritten: UInt64,
                                       totalBytes: UInt64?) -> String {
        var line = bytesText(bytesWritten)
        if let totalBytes {
            line += " of \(bytesText(totalBytes))"
        }
        if let fraction {
            line = "\(Int((fraction * 100).rounded()))% · \(line)"
        }
        return line
    }

    private func awaitingUnlockContent(attempt: Int) -> some View {
        VStack(alignment: .center, spacing: 16) {
            heroHeadline("Confirm write access on your DenPod")
            keycap("Centre (Select)")
            heroCopy("Press and hold Centre on your DenPod to unlock Service Mode write access. Repair continues automatically once unlocked (attempt \(attempt)).")
        }
        .frame(maxWidth: .infinity)
    }

    private var repairingContent: some View {
        VStack(alignment: .center, spacing: 16) {
            heroHeadline("Repairing volume…")
            heroCopy("Replaying the HFS+ journal and checking the volume via macOS Disk Utility. On large iPod drives over USB this can take several minutes — keep the cable connected.")
        }
        .frame(maxWidth: .infinity)
    }

    private var ejectingContent: some View {
        VStack(alignment: .center, spacing: 16) {
            heroHeadline("Safely ejecting…")
            heroCopy("Relocking Service Mode (if unlocked) and detaching cleanly so the repaired journal stays clean.")
        }
        .frame(maxWidth: .infinity)
    }

    private func succeededContent(_ result: RepairWizardSuccess) -> some View {
        VStack(alignment: .center, spacing: 16) {
            heroHeadline(!result.ejected ? "Eject the disk before disconnecting" : result.journalWasClean && !result.ranRepair
                         ? "Journal is already clean"
                         : "Repair completed")
            heroCopy(succeededSummary(result))
            if !result.lostAndFound.isEmpty {
                Text(result.lostAndFound.joined(separator: "\n")).textSelection(.enabled)
            }
            if result.ejected {
                verificationContent
            }
            heroCopy(result.ejected
                     ? "The disk was safely ejected — reconnect when ready."
                     : "Repair finished, though safe eject did not complete; eject manually before unplugging.")

            if let backup = result.backup {
                VStack(alignment: .leading, spacing: 8) {
                    UpdatesChrome.infoRow("Verified backup", bytesText(backup.bytes))
                }
                .frame(maxWidth: .infinity, alignment: .leading)
            }

            UpdatesChrome.technicalDetails("Full repair transcript") {
                if let backup = result.backup {
                    UpdatesChrome.monoLine("SHA-256 \(String(backup.sha256.prefix(16)))…")
                }
                if !result.transcript.isEmpty {
                    UpdatesChrome.monoLine(result.transcript)
                }
            }
        }
        .frame(maxWidth: .infinity)
    }

    @ViewBuilder private var verificationContent: some View {
        if let report = fileReport {
            heroCopy("Read \(report.readable) audio and lyrics files.")
            if let count = report.unchanged {
                heroCopy("\(count) unchanged · \(report.changed.count) changed · \(report.missing.count) confirmed missing")
            } else {
                heroCopy("No earlier scan was available to compare file contents.")
            }
            if !report.complete {
                heroCopy("Some paths could not be read. Keep your backup and check the volume before syncing.")
            }
            if !report.changed.isEmpty || !report.missing.isEmpty {
                UpdatesChrome.technicalDetails("Files to review") {
                    ForEach(report.changed, id: \.self) { UpdatesChrome.monoLine("Changed  " + $0) }
                    ForEach(report.missing, id: \.self) { UpdatesChrome.monoLine("Missing  " + $0) }
                }
            }
        } else if let serial = repairSerial, !serial.isEmpty {
            if let device = monitor.connectedDevice,
               attachedDevice(forDisk: device.bsdDisk, in: monitor.attachedDevice)?.serial == serial {
                Button(checkingFiles ? "Checking files…" : "Verify audio and lyrics") {
                    checkingFiles = true
                    Task {
                        defer { checkingFiles = false }
                        let snapshot = await monitor.readDeviceSnapshot(from: device)
                        let prior = baseline
                        let report = await Task.detached(priority: .utility) {
                            RepairFileReport(before: prior, after: snapshot)
                        }.value
                        guard device.id == monitor.connectedDevice?.id,
                              attachedDevice(forDisk: device.bsdDisk, in: monitor.attachedDevice)?.serial == serial else { return }
                        fileReport = report
                    }
                }.disabled(checkingFiles)
            } else {
                heroCopy("Reconnect the same iPod to check audio and lyrics files.")
            }
        } else {
            heroCopy("File contents are unverified. No USB serial was available to identify this iPod after reconnecting.")
        }
    }

    private func succeededSummary(_ result: RepairWizardSuccess) -> String {
        guard result.journalWasClean && !result.ranRepair else {
            return result.lostAndFound.isEmpty
                ? "The music volume passed the repair check."
                : "The repair log mentions lost+found. Review the details below for recovered files."
        }
        return "No dirty journal was found — nothing needed repairing."
    }

    private func failedContent(_ failure: RepairWizardFailure) -> some View {
        VStack(alignment: .center, spacing: 16) {
            heroHeadline("Repair stopped at \(failure.stage)")
            heroCopy(failure.message, color: DenPodTheme.ink)
            heroCopy("Keep your iPod connected while you review the result.")
            if failure.backup != nil {
                heroCopy("Your verified backup from this session is kept and will be reused if you try again.")
            }
            UpdatesChrome.technicalDetails("Technical details") {
                if !failure.detail.isEmpty {
                    UpdatesChrome.monoLine(failure.detail)
                }
            }
        }
        .frame(maxWidth: .infinity)
    }

    private func heroHeadline(_ text: String) -> some View {
        Text(text)
            .font(DenPodTheme.headingFont)
            .foregroundStyle(DenPodTheme.ink)
            .multilineTextAlignment(.center)
            .fixedSize(horizontal: false, vertical: true)
    }

    private func heroCopy(_ text: String, color: Color = DenPodTheme.muted) -> some View {
        Text(text)
            .font(DenPodTheme.infoFont)
            .foregroundStyle(color)
            .multilineTextAlignment(.center)
            .fixedSize(horizontal: false, vertical: true)
    }

    private func keycap(_ text: String) -> some View {
        Text(text)
            .font(DenPodTheme.metaFont.weight(.semibold))
            .foregroundStyle(DenPodTheme.ink)
            .padding(.horizontal, 12)
            .padding(.vertical, 6)
            .background(DenPodTheme.canvas, in: Capsule())
            .overlay {
                Capsule().stroke(DenPodTheme.hairline.opacity(0.8), lineWidth: 1)
            }
    }

    // MARK: - footer

    private var footer: some View {
        Group {
            switch controller.phase {
            case .preStart:
                preStartFooter
            case .succeeded:
                succeededFooter
            case .failed:
                failedFooter
            case .claiming, .probing, .backingUp, .awaitingUnlock,
                 .repairing, .ejecting:
                activeFooter
            }
        }
    }

    private var preStartFooter: some View {
        VStack(alignment: .leading, spacing: 8) {
            if let reason = controller.startBlockedReason {
                Text(reason)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            HStack(alignment: .center, spacing: 12) {
                Button("Cancel") {
                    controller.endSession()
                    dismiss()
                }
                .buttonStyle(.glass)
                .keyboardShortcut(.cancelAction)

                Spacer()

                Button(controller.backupChoice == .create
                       && controller.verifiedBackup == nil
                       ? "Back Up & Repair"
                       : "Start Automatic Repair") {
                    if let target = controller.target, let disk = target.bsdDisk {
                        repairSerial = target.usbSerial
                        baseline = repairSerial == nil ? nil : store.repairBaseline(for: disk)
                        fileReport = nil
                    }
                    controller.startRepair()
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(!controller.canStart)
                .keyboardShortcut(.defaultAction)
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    private var activeFooter: some View {
        HStack(alignment: .center, spacing: 12) {
            Button("Cancel") {
                controller.endSession()
                dismiss()
            }
            .buttonStyle(.glass)
            .keyboardShortcut(.cancelAction)
            .disabled(!controller.canDismiss)

            Spacer()

            Text(controller.canDismiss
                 ? "Running automatically…"
                 : "Keep the cable connected until this step finishes.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
        }
    }

    private var succeededFooter: some View {
        HStack(alignment: .center, spacing: 12) {
            Spacer()
            Button("Done") {
                controller.endSession()
                dismiss()
            }
            .buttonStyle(.glassProminent)
            .tint(store.accent.color)
            .keyboardShortcut(.defaultAction)
        }
    }

    private var failedFooter: some View {
        HStack(alignment: .center, spacing: 12) {
            Button("Close") {
                controller.endSession()
                dismiss()
            }
            .buttonStyle(.glass)
            .keyboardShortcut(.cancelAction)

            Spacer()

            Button("Try Again") {
                controller.retry()
            }
            .buttonStyle(.glassProminent)
            .tint(store.accent.color)
            .keyboardShortcut(.defaultAction)
        }
    }
}
