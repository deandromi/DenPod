// DenPod companion — the animated First Install splash and guided wizard.
//
// Walks a new user warmly from Welcome → Setup → Prepare (partition, format,
// optional raw backup, firmware + bootstrap, safe eject with no slow journal
// check) → DFU (Apple Device Manager paused, DFU loop scanner, automatic
// `--bl-inst` bootloader flash, never `--single`) → Complete.
//
// All logic and side effects stay in `FirstInstallWizardController` and
// `DFUUpdateWizardController`; this view renders their state with Liquid Glass
// chrome and DenPod museum typography.

import AppKit
import Foundation
import SwiftUI
import DenPodCompanion

public struct FirstInstallWizardView: View {
    @Environment(CompanionStore.self) private var store
    @Environment(\.dismiss) private var dismiss
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    @State private var controller: FirstInstallWizardController
    @State private var showingDiskPicker = false
    @State private var splashAppeared = false

    private let monitor: DeviceMonitor
    private let onFinish: () -> Void

    public init(monitor: DeviceMonitor,
                store: CompanionStore,
                onFinish: @escaping () -> Void = {}) {
        self.monitor = monitor
        self.onFinish = onFinish
        _controller = State(initialValue: FirstInstallWizardController(
            dfuController: DFUUpdateWizardController(
                monitorScanner: { [weak monitor] in
                    monitor?.scanNow()
                    return monitor?.attachedDevice
                }),
            targetResolver: FirstInstallWizardController.liveTargetResolver(monitor: monitor),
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

    /// Maps the automated prepare substeps into the persistent medallion's
    /// visual states so unit tests can pin every transition cleanly.
    static func prepareMorphState(
        for substep: FirstInstallPrepareSubstep?,
        failed: Bool
    ) -> FirstInstallMorphVisualState {
        if failed { return .failed }
        switch substep {
        case .none, .claiming:
            return .readyToFormat
        case .backingUp(let fraction, _, _):
            return .backingUp(fraction)
        case .awaitingServiceUnlock:
            return .awaitingUnlock
        case .partitioning:
            return .partitioning
        case .writingBootstrapAndFirmware:
            return .writingFirmware
        case .ejecting:
            return .ejecting
        case .ejected:
            return .ejected
        }
    }

    private var prepareVisualState: FirstInstallMorphVisualState {
        Self.prepareMorphState(
            for: controller.prepareSubstep,
            failed: controller.failure != nil)
    }

    private var dfuVisualState: DFUMorphVisualState {
        DFUUpdateWizardView.morphVisualState(for: controller.dfuController.phase)
    }

    private var presenceKey: String {
        [
            monitor.connectedDevice?.id ?? "",
            monitor.connectedDevice?.bsdDisk ?? "",
            monitor.attachedDevice?.name ?? "",
            monitor.attachedDevice?.serial ?? "",
            monitor.attachedDevice?.bsdDisks.joined(separator: ",") ?? "",
            String(monitor.attachedDevice?.isServiceMode ?? false),
            String(monitor.attachedDevice?.isDFU ?? false),
        ].joined(separator: "|")
    }

    public var body: some View {
        ZStack {
            FirstInstallSplashBackground(
                stage: controller.stage,
                accent: store.accent
            )

            ScrollView {
                VStack(alignment: .leading, spacing: 20) {
                    if controller.stage != .welcome {
                        stageStepper
                            .transition(.opacity.combined(with: .move(edge: .top)))
                    }

                    stageContent
                        .animation(
                            reduceMotion
                                ? .linear(duration: 0.01)
                                : .spring(response: 0.48, dampingFraction: 0.84),
                            value: controller.stage
                        )
                }
                .padding(32)
                .frame(minWidth: 600, idealWidth: 640, maxWidth: 680, alignment: .leading)
                .frame(minHeight: 540, alignment: .center)
            }
        }
        .frame(minWidth: 600, minHeight: 540)
        .interactiveDismissDisabled(!controller.canDismiss)
        .onAppear {
            monitor.startMonitoring()
            if reduceMotion {
                splashAppeared = true
            } else {
                withAnimation(.spring(response: 0.56, dampingFraction: 0.82)) {
                    splashAppeared = true
                }
            }
        }
        .onChange(of: presenceKey) { _, _ in
            guard controller.stage == .setup else { return }
            Task { await controller.refreshTarget() }
        }
        .onDisappear {
            controller.endSession()
        }
        .sheet(isPresented: $showingDiskPicker) {
            ExternalDiskPickerSheet(
                title: "Select External Disk",
                message: "Choose the whole disk for your iPod (or SD/iFlash card) if USB auto-detection did not list it. The macOS startup disk is never offered.",
                confirmTitle: "Use This Disk"
            ) { disk in
                showingDiskPicker = false
                Task { await controller.selectManualDisk(disk) }
            }
        }
    }

    // MARK: - top stepper

    private var stageStepper: some View {
        let milestones: [(title: String, stage: FirstInstallStage)] = [
            ("Setup", .setup),
            ("Format & Eject", .preparing),
            ("DFU Bootloader", .dfu),
            ("Ready", .complete),
        ]

        return HStack(spacing: 8) {
            ForEach(Array(milestones.enumerated()), id: \.offset) { index, item in
                let isCurrent = controller.stage == item.stage
                let isDone = controller.stage.rawValue > item.stage.rawValue

                HStack(spacing: 6) {
                    Circle()
                        .fill(isDone
                              ? DenPodTheme.roomSync
                              : (isCurrent ? store.accent.color : DenPodTheme.hairline))
                        .frame(width: 8, height: 8)
                        .scaleEffect(isCurrent ? 1.15 : 1.0)

                    Text(item.title)
                        .font(DenPodTheme.metaFont.weight(isCurrent ? .semibold : .regular))
                        .foregroundStyle(isCurrent || isDone ? DenPodTheme.ink : DenPodTheme.muted)
                        .lineLimit(1)
                }

                if index < milestones.count - 1 {
                    Rectangle()
                        .fill(isDone ? DenPodTheme.roomSync.opacity(0.6) : DenPodTheme.hairline.opacity(0.6))
                        .frame(height: 1)
                }
            }
        }
        .padding(.horizontal, 14)
        .padding(.vertical, 10)
        .background(DenPodTheme.surface.opacity(0.92), in: Capsule())
        .overlay {
            Capsule().stroke(DenPodTheme.hairline.opacity(0.55), lineWidth: 1)
        }
    }

    // MARK: - stage switcher

    @ViewBuilder
    private var stageContent: some View {
        switch controller.stage {
        case .welcome:
            welcomeSplash
                .transition(.opacity.combined(with: .scale(scale: 0.98)))
        case .setup:
            setupContent
                .transition(.asymmetric(
                    insertion: .move(edge: .trailing).combined(with: .opacity),
                    removal: .move(edge: .leading).combined(with: .opacity)))
        case .preparing:
            preparingContent
                .transition(.asymmetric(
                    insertion: .move(edge: .trailing).combined(with: .opacity),
                    removal: .move(edge: .leading).combined(with: .opacity)))
        case .dfu:
            dfuContent
                .transition(.asymmetric(
                    insertion: .move(edge: .trailing).combined(with: .opacity),
                    removal: .move(edge: .leading).combined(with: .opacity)))
        case .complete:
            completeContent
                .transition(.opacity.combined(with: .scale(scale: 0.97)))
        }
    }

    // MARK: - Stage 0: Welcome splash screen

    private var welcomeSplash: some View {
        VStack(alignment: .center, spacing: 22) {
            ZStack {
                Circle()
                    .fill(store.accent.color.opacity(0.10))
                    .frame(width: 158, height: 158)
                    .scaleEffect(splashAppeared ? 1.0 : 0.78)
                    .opacity(splashAppeared ? 1.0 : 0.0)

                VinylRoomView(
                    state: .connected,
                    accent: store.accent,
                    size: 124
                )
                .scaleEffect(splashAppeared ? 1.0 : 0.86)
                .opacity(splashAppeared ? 1.0 : 0.0)
            }
            .animation(
                reduceMotion ? nil : .spring(response: 0.58, dampingFraction: 0.76),
                value: splashAppeared
            )

            VStack(spacing: 8) {
                Text("Welcome to DenPod")
                    .font(DenPodTheme.displayFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .multilineTextAlignment(.center)

                Text("A quiet listening room for your iPod Classic. In one guided pass, DenPod prepares your disk, installs the firmware, safely ejects, and flashes the dual-boot bootloader.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .multilineTextAlignment(.center)
                    .frame(maxWidth: 460)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .offset(y: splashAppeared ? 0 : 12)
            .opacity(splashAppeared ? 1.0 : 0.0)
            .animation(
                reduceMotion ? nil : .spring(response: 0.54, dampingFraction: 0.82).delay(0.06),
                value: splashAppeared
            )

            HStack(spacing: 10) {
                welcomePill("internaldrive", "Format & Partition")
                welcomePill("eject.circle", "Safe Eject")
                welcomePill("cpu", "Guided DFU (--bl-inst)")
            }
            .offset(y: splashAppeared ? 0 : 14)
            .opacity(splashAppeared ? 1.0 : 0.0)
            .animation(
                reduceMotion ? nil : .spring(response: 0.54, dampingFraction: 0.82).delay(0.12),
                value: splashAppeared
            )

            VStack(spacing: 10) {
                Button("Get Started") {
                    Task {
                        await controller.beginSetup(
                            bundledManifest: store.bundledManifest,
                            activeManifest: store.activeManifest)
                    }
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .controlSize(.large)
                .keyboardShortcut(.defaultAction)

                Button("Skip for Now") {
                    finishAndDismiss()
                }
                .buttonStyle(.glass)
                .keyboardShortcut(.cancelAction)
                .help("You can re-open this wizard anytime from Updates & Repair.")
            }
            .padding(.top, 4)
            .offset(y: splashAppeared ? 0 : 16)
            .opacity(splashAppeared ? 1.0 : 0.0)
            .animation(
                reduceMotion ? nil : .spring(response: 0.54, dampingFraction: 0.82).delay(0.18),
                value: splashAppeared
            )

            UpdatesChrome.helperText("Always available later at the bottom of Updates & Repair.")
        }
        .padding(.vertical, 22)
        .padding(.horizontal, 24)
        .frame(maxWidth: .infinity)
        .background(DenPodTheme.surface.opacity(0.92), in: RoundedRectangle(cornerRadius: 20))
        .overlay {
            RoundedRectangle(cornerRadius: 20)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
    }

    private func welcomePill(_ symbol: String, _ text: String) -> some View {
        HStack(spacing: 6) {
            Image(systemName: symbol)
                .font(.system(size: 11, weight: .semibold))
                .foregroundStyle(store.accent.color)
            Text(text)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.ink)
                .lineLimit(1)
        }
        .padding(.horizontal, 11)
        .padding(.vertical, 6)
        .background(DenPodTheme.canvas.opacity(0.9), in: Capsule())
        .overlay {
            Capsule().stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
    }

    // MARK: - Stage 1: Setup & options

    private var setupContent: some View {
        VStack(alignment: .leading, spacing: 16) {
            VStack(alignment: .leading, spacing: 6) {
                Text("First Install · Step 1 of 3")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                Text("Prepare your iPod Classic")
                    .font(DenPodTheme.headingFont)
                    .foregroundStyle(DenPodTheme.ink)

                Text("Choose your device, decide whether to take a full verified raw backup first, and pick a volume name.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            deviceCard
            backupChoiceCard
            volumeAndLossCard

            if let failure = controller.failure {
                Text(failure.message)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomEmpty)
                    .fixedSize(horizontal: false, vertical: true)
            }

            HStack(alignment: .center, spacing: 12) {
                Button("Close") {
                    finishAndDismiss()
                }
                .buttonStyle(.glass)
                .keyboardShortcut(.cancelAction)

                Button("Already Partitioned? Skip to DFU") {
                    controller.skipToDFU()
                }
                .buttonStyle(.glass)
                .help("Go straight to the animated DFU bootloader step without formatting.")

                Spacer(minLength: 8)

                Button("Format & Partition iPod") {
                    controller.startPrepare(
                        bundledManifest: store.bundledManifest,
                        activeManifest: store.activeManifest)
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(!controller.canStartPrepare)
                .keyboardShortcut(.defaultAction)
            }
        }
    }

    private var deviceCard: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .center, spacing: 14) {
                FirstInstallMorphingIcon(
                    state: controller.target == nil ? .waitingForDevice : .readyToFormat,
                    accent: store.accent.color,
                    size: 56
                )

                VStack(alignment: .leading, spacing: 4) {
                    if let target = controller.target {
                        Text(target.deviceName)
                            .font(DenPodTheme.nameFont)
                            .foregroundStyle(DenPodTheme.ink)

                        let sizeNote = controller.targetDiskBytes.map { " · \(bytesText($0))" } ?? ""
                        let modeNote: String = {
                            if target.isDFU { return "DFU/Recovery mode (no disk)" }
                            if target.isShroudedSyncLUN { return "Sync Mode LUN (blocked)" }
                            if target.isServiceMode { return "Service Mode · /dev/\(target.bsdDisk)\(sizeNote)" }
                            return "/dev/\(target.bsdDisk)\(sizeNote)"
                        }()
                        Text(modeNote)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(target.isShroudedSyncLUN || target.isDFU
                                             ? DenPodTheme.roomEmpty : DenPodTheme.muted)
                    } else {
                        Text(controller.isResolvingTarget
                             ? "Looking for your iPod…"
                             : "Connect your iPod Classic via USB")
                            .font(DenPodTheme.nameFont)
                            .foregroundStyle(DenPodTheme.ink)
                        Text("Plug in a stock iPod Classic, Service Mode DenPod, or external iFlash/SD reader.")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }

                Spacer(minLength: 8)

                VStack(alignment: .trailing, spacing: 6) {
                    Button("Refresh") {
                        monitor.scanNow()
                        Task {
                            await store.refreshFromDevice()
                            await controller.refreshTarget()
                        }
                    }
                    .buttonStyle(.glass)

                    Button("Select External Disk…") {
                        showingDiskPicker = true
                    }
                    .buttonStyle(.glass)
                }
            }

            if let target = controller.target, target.isShroudedSyncLUN {
                Text(RawDiskSafety.shroudedLUNRefusalMessage)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomEmpty)
                    .fixedSize(horizontal: false, vertical: true)
            } else if let target = controller.target, target.isDFU {
                Text("This iPod is already in DFU mode. If its disk has already been partitioned, click “Already Partitioned? Skip to DFU” below.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomError)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(DenPodTheme.surface.opacity(0.94), in: RoundedRectangle(cornerRadius: 16))
        .overlay {
            RoundedRectangle(cornerRadius: 16)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
    }

    private var backupChoiceCard: some View {
        let wantsBackup: Bool = {
            if case .verifiedBackup = controller.backupChoice { return true }
            return false
        }()

        return VStack(alignment: .leading, spacing: 10) {
            Text("Raw Disk Backup (Optional)")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            HStack(spacing: 10) {
                backupOptionButton(
                    selected: !wantsBackup,
                    title: "Without Backup",
                    subtitle: "Partition immediately — fastest for a fresh or already empty iPod."
                ) {
                    controller.selectBackupChoice(.withoutBackup)
                }

                backupOptionButton(
                    selected: wantsBackup,
                    title: "Create Verified Backup",
                    subtitle: "Copy and SHA-256 verify the whole disk to .img before erasing."
                ) {
                    if let url = controller.backupDestinationURL {
                        controller.selectBackupChoice(.verifiedBackup(destinationURL: url))
                    } else {
                        controller.selectBackupChoice(.verifiedBackup(destinationURL: nil))
                        chooseBackupDestination()
                    }
                }
            }

            if wantsBackup {
                HStack(alignment: .firstTextBaseline, spacing: 12) {
                    if let destination = controller.backupDestinationURL {
                        Text(destination.lastPathComponent)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.ink)
                            .lineLimit(1)
                            .truncationMode(.middle)
                    } else {
                        Text("No destination file chosen yet.")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }

                    Spacer(minLength: 8)

                    Button(controller.backupDestinationURL == nil
                           ? "Choose Backup File…"
                           : "Change…") {
                        chooseBackupDestination()
                    }
                    .buttonStyle(.glass)
                }

                if controller.insufficientFreeSpace {
                    Text("Not enough free space at the chosen backup destination (whole disk + 64 MiB headroom needed).")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.roomEmpty)
                        .fixedSize(horizontal: false, vertical: true)
                } else if let verified = controller.verifiedBackup {
                    Text("Verified backup ready: \(bytesText(verified.bytes))")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.roomSync)
                } else if let free = controller.destinationFreeBytes {
                    Text("Destination free space: \(bytesText(free))")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }
        }
        .padding(16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(DenPodTheme.surface.opacity(0.94), in: RoundedRectangle(cornerRadius: 16))
        .overlay {
            RoundedRectangle(cornerRadius: 16)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
    }

    private func backupOptionButton(
        selected: Bool,
        title: String,
        subtitle: String,
        action: @escaping () -> Void
    ) -> some View {
        Button(action: action) {
            VStack(alignment: .leading, spacing: 4) {
                Text(title)
                    .font(DenPodTheme.infoFont.weight(.semibold))
                Text(subtitle)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .padding(12)
            .padding(.leading, 4)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(DenPodTheme.canvas.opacity(0.85), in: RoundedRectangle(cornerRadius: 12))
            .overlay {
                RoundedRectangle(cornerRadius: 12)
                    .stroke(selected ? store.accent.color : DenPodTheme.hairline.opacity(0.55),
                            lineWidth: selected ? 1.5 : 1)
            }
            .denPodSelectionMark(isSelected: selected, accent: store.accent.color)
        }
        .buttonStyle(.plain)
    }

    private var volumeAndLossCard: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Text("Volume Name")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .frame(width: 96, alignment: .leading)

                TextField("DenPod", text: $controller.volumeName)
                    .textFieldStyle(.roundedBorder)
                    .font(DenPodTheme.infoFont)
                    .frame(maxWidth: 260)
            }

            if !controller.isVolumeNameValid {
                Text("1–31 printable ASCII characters, no leading/trailing spaces, slashes, or shell punctuation.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomEmpty)
            }

            Toggle("I understand that formatting replaces all partitions (DENBOOT, DENSTATE, JHFS+) on the selected disk.",
                   isOn: $controller.understandsLoss)
                .toggleStyle(.checkbox)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
        }
        .padding(16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(DenPodTheme.surface.opacity(0.94), in: RoundedRectangle(cornerRadius: 16))
        .overlay {
            RoundedRectangle(cornerRadius: 16)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
    }

    private func chooseBackupDestination() {
        let panel = NSSavePanel()
        panel.title = "Save Verified Raw iPod Backup"
        panel.prompt = "Choose"
        let baseName = controller.target?.deviceName
            .replacingOccurrences(of: "/", with: "-")
            ?? "DenPod"
        panel.nameFieldStringValue = "\(baseName)-backup.img"
        panel.allowedContentTypes = UpdatesChrome.imageContentTypes(forExtensions: ["img"])
        guard panel.runModal() == .OK, let url = panel.url else { return }
        controller.setBackupDestination(url)
    }

    // MARK: - Stage 2: Animated Format, Partition, Firmware & Safe Eject

    private var preparingContent: some View {
        VStack(alignment: .leading, spacing: 16) {
            VStack(alignment: .center, spacing: 16) {
                FirstInstallMorphingIcon(
                    state: prepareVisualState,
                    accent: store.accent.color,
                    size: 96
                )
                .animation(.spring(response: 0.45, dampingFraction: 0.78),
                           value: prepareVisualState)

                preparingHeroText
                preparingChecklist
            }
            .padding(24)
            .frame(maxWidth: .infinity)
            .background(DenPodTheme.surface.opacity(0.94), in: RoundedRectangle(cornerRadius: 16))
            .overlay {
                RoundedRectangle(cornerRadius: 16)
                    .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
            }

            if !controller.transcriptLines.isEmpty {
                UpdatesChrome.technicalDetails("Technical details") {
                    UpdatesChrome.monoLine(controller.transcriptLines.joined(separator: "\n"))
                }
            }

            if let failure = controller.failure {
                HStack(spacing: 12) {
                    Button("Back") {
                        controller.backToSetup()
                    }
                    .buttonStyle(.glass)

                    Spacer()

                    Button("Try Again") {
                        controller.retry()
                    }
                    .buttonStyle(.glassProminent)
                    .tint(store.accent.color)
                    .keyboardShortcut(.defaultAction)

                    let _ = failure
                }
            } else {
                HStack {
                    UpdatesChrome.helperText("Keep the cable connected while partitions and firmware are written. No journal check runs.")
                    Spacer()
                }
            }
        }
    }

    @ViewBuilder
    private var preparingHeroText: some View {
        if let failure = controller.failure {
            VStack(spacing: 6) {
                Text("\(failure.stepTitle) failed")
                    .font(DenPodTheme.headingFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .multilineTextAlignment(.center)
                Text(failure.message)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .multilineTextAlignment(.center)
                    .fixedSize(horizontal: false, vertical: true)
            }
        } else {
            switch controller.prepareSubstep {
            case .none, .claiming:
                heroHeader("Claiming disk…", "Unmounting existing volumes cleanly before any write.")
            case .backingUp(_, let written, let total):
                let detail = total.map { "\(bytesText(written)) of \(bytesText($0))" }
                    ?? (written > 0 ? "\(bytesText(written)) copied" : "Reading whole disk and hashing SHA-256…")
                heroHeader("Creating verified raw backup…", detail)
            case .awaitingServiceUnlock(let attempt):
                VStack(spacing: 8) {
                    Text("Confirm write unlock on your DenPod")
                        .font(DenPodTheme.headingFont)
                        .foregroundStyle(DenPodTheme.ink)
                    keycap("Hold Select (Centre)")
                    Text("Hold Centre for 0.5 seconds on the iPod (attempt \(attempt)).")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            case .partitioning:
                heroHeader(
                    "Formatting & partitioning…",
                    "Creating MBR, DENBOOT (135M), DENSTATE (68M), and JHFS+ “\(controller.volumeName)” — skipping slow journal checks."
                )
            case .writingBootstrapAndFirmware:
                heroHeader(
                    "Installing firmware & first-boot files…",
                    "Writing verified DenPod firmware to DENBOOT and seeding /denpod-index."
                )
            case .ejecting:
                heroHeader(
                    "Safely ejecting iPod…",
                    "Detaching /dev/\(controller.target?.bsdDisk ?? "") cleanly before entering DFU mode."
                )
            case .ejected:
                heroHeader(
                    "Partitions ready & iPod ejected",
                    "Next: hold Menu + Select to install the bootloader in DFU mode."
                )
            }
        }
    }

    private func heroHeader(_ title: String, _ body: String) -> some View {
        VStack(spacing: 6) {
            Text(title)
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)
                .multilineTextAlignment(.center)
            Text(body)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .multilineTextAlignment(.center)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    private var preparingChecklist: some View {
        let order = prepareOrderIndex(for: controller.prepareSubstep)
        let wantsBackup: Bool = {
            if case .verifiedBackup = controller.backupChoice { return true }
            return false
        }()

        return VStack(alignment: .leading, spacing: 6) {
            prepareChecklistRow("Claim whole disk", stepIndex: 0, activeIndex: order)
            if wantsBackup {
                prepareChecklistRow("Create & verify raw .img backup", stepIndex: 1, activeIndex: order)
            }
            prepareChecklistRow("Partition & format (MBR · DENBOOT · DENSTATE · JHFS+)", stepIndex: 2, activeIndex: order)
            prepareChecklistRow("Install firmware part & bootstrap volume", stepIndex: 3, activeIndex: order)
            prepareChecklistRow("Safely eject disk", stepIndex: 4, activeIndex: order)
        }
        .padding(.top, 4)
        .frame(maxWidth: 440, alignment: .leading)
    }

    private func prepareOrderIndex(for substep: FirstInstallPrepareSubstep?) -> Int {
        switch substep {
        case .none, .claiming: return 0
        case .backingUp: return 1
        case .awaitingServiceUnlock, .partitioning: return 2
        case .writingBootstrapAndFirmware: return 3
        case .ejecting: return 4
        case .ejected: return 5
        }
    }

    private func prepareChecklistRow(_ title: String, stepIndex: Int, activeIndex: Int) -> some View {
        let failedHere = controller.failure != nil && stepIndex == activeIndex
        let done = stepIndex < activeIndex
        let active = stepIndex == activeIndex && controller.failure == nil

        return HStack(spacing: 10) {
            if failedHere {
                Image(systemName: "xmark.circle.fill")
                    .foregroundStyle(DenPodTheme.roomEmpty)
            } else if done {
                Image(systemName: "checkmark.circle.fill")
                    .foregroundStyle(DenPodTheme.roomSync)
            } else if active {
                ProgressView()
                    .controlSize(.small)
                    .frame(width: 14, height: 14)
            } else {
                Image(systemName: "circle")
                    .foregroundStyle(DenPodTheme.hairline)
            }

            Text(title)
                .font(DenPodTheme.metaFont.weight(active ? .semibold : .regular))
                .foregroundStyle(done || active ? DenPodTheme.ink : DenPodTheme.muted)
        }
    }

    // MARK: - Stage 3: Animated DFU Bootloader Installation (--bl-inst only)

    private var dfuContent: some View {
        let dfu = controller.dfuController
        let snapshot = dfu.applePauseSnapshot

        return VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 8) {
                if snapshot.isActive {
                    UpdatesChrome.pill(
                        snapshot.pausedCount > 0
                            ? "Apple Device Manager blocked (\(snapshot.pausedCount))"
                            : "Apple Device Manager blocked",
                        color: DenPodTheme.roomSync)
                } else {
                    UpdatesChrome.pill("Apple Device Manager idle", color: DenPodTheme.muted)
                }

                UpdatesChrome.pill(dfuPhasePillText(dfu.phase), color: dfuPhasePillColor(dfu.phase))
                UpdatesChrome.pill("Dual-boot (--bl-inst)", color: store.accent.color)
                Spacer(minLength: 0)
            }

            VStack(alignment: .center, spacing: 16) {
                DFUMorphingStatusIcon(
                    state: dfuVisualState,
                    accent: store.accent.color,
                    size: 96
                )
                .animation(.spring(response: 0.45, dampingFraction: 0.76),
                           value: dfuVisualState)

                dfuHeroContent(dfu.phase)
            }
            .padding(24)
            .frame(maxWidth: .infinity)
            .background(DenPodTheme.surface.opacity(0.94), in: RoundedRectangle(cornerRadius: 16))
            .overlay {
                RoundedRectangle(cornerRadius: 16)
                    .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
            }

            dfuImageRow

            UpdatesChrome.technicalDetails("Technical details") {
                if let manifestStatus = dfu.manifestStatus {
                    UpdatesChrome.monoLine(manifestStatus)
                }
                if !snapshot.pausedProcessNames.isEmpty {
                    UpdatesChrome.monoLine(
                        "Paused Apple helpers: \(snapshot.pausedProcessNames.joined(separator: ", "))")
                }
                if let diagnostic = dfu.lastScanDiagnostic, !diagnostic.isEmpty {
                    UpdatesChrome.monoLine(diagnostic)
                }
                switch dfu.phase {
                case .succeeded(let result) where !result.transcript.isEmpty:
                    UpdatesChrome.monoLine(result.transcript)
                case .failed(let failure) where !failure.detail.isEmpty:
                    UpdatesChrome.monoLine(failure.detail)
                case .scanning, .detected, .flashing, .succeeded, .failed:
                    EmptyView()
                }
            }

            dfuFooter
        }
    }

    @ViewBuilder
    private func dfuHeroContent(_ phase: DFUUpdateWizardPhase) -> some View {
        switch phase {
        case .scanning:
            if controller.dfuController.bootloaderImage == nil
                || controller.dfuController.manifestRefused {
                heroHeader(
                    "Choose a valid bootloader image",
                    controller.dfuController.manifestStatus
                        ?? "The DFU loop scanner starts automatically once a valid .ipod bootloader image is selected."
                )
            } else {
                VStack(spacing: 12) {
                    Text("Put your iPod into DFU mode")
                        .font(DenPodTheme.headingFont)
                        .foregroundStyle(DenPodTheme.ink)

                    HStack(spacing: 8) {
                        keycap("Menu")
                        Text("+")
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.muted)
                        keycap("Select (Centre)")
                    }

                    Text("Keep the cable plugged in and hold Menu + Select together for about 12 seconds until the screen stays dark. DFU detection flashes the bootloader automatically using --bl-inst.")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .multilineTextAlignment(.center)
                        .fixedSize(horizontal: false, vertical: true)

                    if controller.dfuController.isBusyAccessingUSB {
                        UpdatesChrome.helperText("DFU device spotted on USB — pausing Apple helpers and claiming access…")
                    }
                }
            }

        case .detected(let device):
            VStack(spacing: 12) {
                heroHeader(
                    "iPod detected in DFU mode!",
                    "You can release Menu + Select. Starting dual-boot bootloader install…"
                )
                UpdatesChrome.pill(
                    "\(device.modelName) · \(device.usbIdentifierText) · \(device.mode)",
                    color: DenPodTheme.roomSync)
            }

        case .flashing(let device):
            heroHeader(
                "Installing bootloader…",
                "Flashing \(controller.dfuController.bootloaderImage?.lastPathComponent ?? "bootloader") via --bl-inst to \(device.modelName). Do not unplug."
            )

        case .succeeded(let result):
            VStack(spacing: 10) {
                heroHeader(
                    "Bootloader installed!",
                    "Verified DFU install on \(result.device.modelName). Wrapping up…"
                )
            }

        case .failed(let failure):
            heroHeader("Bootloader installation failed", failure.message)
        }
    }

    private var dfuImageRow: some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text("Bootloader")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 84, alignment: .leading)

            Text(controller.dfuController.bootloaderImage?.lastPathComponent ?? "None selected")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .lineLimit(1)
                .truncationMode(.middle)

            Spacer(minLength: 8)

            Button(controller.dfuController.bootloaderImage == nil
                   ? "Choose Image…"
                   : "Choose Another…") {
                chooseBootloaderImage()
            }
            .buttonStyle(.glass)
            .disabled(!controller.dfuController.canChangeImage)
        }
    }

    private var dfuFooter: some View {
        HStack {
            if case .failed = controller.dfuController.phase {
                Button("Back") {
                    controller.backToSetup()
                }
                .buttonStyle(.glass)

                Spacer()

                Button("Try Again") {
                    controller.retry()
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .keyboardShortcut(.defaultAction)
            } else {
                Button("Back") {
                    controller.backToSetup()
                }
                .buttonStyle(.glass)
                .disabled(!controller.canDismiss)

                Button("Cancel") {
                    finishAndDismiss()
                }
                .buttonStyle(.glass)
                .disabled(!controller.canDismiss)

                Spacer()

                UpdatesChrome.helperText("Apple Device Manager resumes automatically when finished.")
            }
        }
    }

    private func dfuPhasePillText(_ phase: DFUUpdateWizardPhase) -> String {
        switch phase {
        case .scanning(let attempt):
            return attempt > 0 ? "DFU scanner active · #\(attempt)" : "DFU scanner ready"
        case .detected:
            return "DFU detected"
        case .flashing:
            return "Flashing --bl-inst…"
        case .succeeded:
            return "Bootloader installed"
        case .failed:
            return "DFU failed"
        }
    }

    private func dfuPhasePillColor(_ phase: DFUUpdateWizardPhase) -> Color {
        switch phase {
        case .scanning: return store.accent.color
        case .detected, .flashing, .succeeded: return DenPodTheme.roomSync
        case .failed: return DenPodTheme.roomEmpty
        }
    }

    private func chooseBootloaderImage() {
        let panel = NSOpenPanel()
        panel.title = "Choose Bootloader Image"
        panel.prompt = "Choose"
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.canChooseFiles = true
        panel.allowedContentTypes = UpdatesChrome.imageContentTypes(
            forExtensions: ["ipod", "dfu", "bin", "img"])
        guard panel.runModal() == .OK, let url = panel.url else { return }
        controller.dfuController.selectImage(
            url,
            bundledManifest: store.bundledManifest,
            activeManifest: store.activeManifest)
    }

    // MARK: - Stage 4: Complete celebration

    private var completeContent: some View {
        VStack(alignment: .center, spacing: 18) {
            ZStack(alignment: .bottomTrailing) {
                VinylRoomView(
                    state: .syncing(progress: 1.0),
                    accent: store.accent,
                    size: 112
                )

                Image(systemName: "checkmark.circle.fill")
                    .font(.system(size: 28, weight: .bold))
                    .foregroundStyle(DenPodTheme.roomSync)
                    .background(DenPodTheme.canvas, in: Circle())
                    .offset(x: 6, y: 6)
            }

            VStack(spacing: 6) {
                Text("Your DenPod is ready")
                    .font(DenPodTheme.displayFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .multilineTextAlignment(.center)

                Text("Your iPod has been formatted, safely ejected, and flashed with the dual-boot bootloader. Once it reboots, it is ready for music.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .multilineTextAlignment(.center)
                    .frame(maxWidth: 460)
                    .fixedSize(horizontal: false, vertical: true)
            }

            VStack(alignment: .leading, spacing: 8) {
                if let summary = controller.prepareSummary {
                    UpdatesChrome.infoRow("Volume", summary.volumeName)
                    UpdatesChrome.infoRow("Layout", "MBR · DENBOOT (135M) · DENSTATE (68M) · JHFS+")
                    if summary.firmwareFlashed, let fw = summary.firmwareImageName {
                        UpdatesChrome.infoRow("Firmware", fw)
                    }
                    if let backup = summary.backup {
                        UpdatesChrome.infoRow("Raw Backup", "\(bytesText(backup.bytes)) (verified)")
                    }
                }
                if case .succeeded(let dfuResult) = controller.dfuController.phase {
                    UpdatesChrome.infoRow("Bootloader", "\(dfuResult.imageName) (--bl-inst)")
                }
            }
            .padding(16)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(DenPodTheme.canvas.opacity(0.85), in: RoundedRectangle(cornerRadius: 12))
            .overlay {
                RoundedRectangle(cornerRadius: 12)
                    .stroke(DenPodTheme.hairline.opacity(0.55), lineWidth: 1)
            }

            Button("Start Using DenPod") {
                finishAndDismiss()
            }
            .buttonStyle(.glassProminent)
            .tint(store.accent.color)
            .controlSize(.large)
            .keyboardShortcut(.defaultAction)
        }
        .padding(24)
        .frame(maxWidth: .infinity)
        .background(DenPodTheme.surface.opacity(0.94), in: RoundedRectangle(cornerRadius: 20))
        .overlay {
            RoundedRectangle(cornerRadius: 20)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
    }

    // MARK: - helpers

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

    private func finishAndDismiss() {
        controller.endSession()
        store.completeFirstInstallOnboarding()
        onFinish()
        Task { @MainActor in
            await store.refreshFromDevice()
        }
        dismiss()
    }
}
