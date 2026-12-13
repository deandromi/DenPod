// DenPod companion — Card 3: unified Repair & E-08 Recovery.
//
// One card, one 1–5 sequence (RepairStepsView): check the journal
// read-only, claim the disk, take the verified raw backup that gates
// everything after it, run the repair, then eject cleanly. Service Mode
// status sits at the top because repair over USB is Service Mode work,
// and the E-08 banner appears only while the device actually needs it.
//
// The target is re-resolved off the main actor (`diskutil list -plist`
// runs detached) and keyed by USB serial, so a BSD renumbering mid-repair
// keeps the claimed/backup provenance instead of wiping it.

import Foundation
import SwiftUI
import DenPodCompanion

struct RepairRecoveryCard: View {
    @Environment(CompanionStore.self) private var store

    @State private var repairTarget: RepairTarget?
    @State private var isManualTarget = false
    @State private var claimedDisk = false
    @State private var isClaiming = false
    @State private var rawImage: VerifiedRawImage?
    @State private var repairOutcome: RepairOutcome?
    @State private var repairError: String?
    @State private var journalCheckText: String?
    @State private var journalFullOutput: String?
    @State private var journalCheckFailed = false
    @State private var isWorking = false
    @State private var isCheckingJournal = false
    @State private var showingRepairDiskSheet = false

    var body: some View {
        UpdatesChrome.settingsGroup("Repair & Recovery") {
            serviceModeCluster

            if showsE08Banner {
                e08Banner
            }

            RepairStepsView(
                target: repairTarget,
                rawImage: $rawImage,
                claimedDisk: claimedDisk,
                isClaiming: isClaiming,
                isWorking: isWorking,
                isCheckingJournal: isCheckingJournal,
                journalCheckText: journalCheckText,
                journalCheckFailed: journalCheckFailed,
                journalFullOutput: journalFullOutput,
                repairOutcome: repairOutcome,
                onCheckJournal: { Task { await checkJournal() } },
                onClaim: { Task { await claimDisk() } },
                onRunRepair: { Task { await runRepair() } },
                onEject: { Task { await ejectRepairTarget() } },
                onSelectDisk: { showingRepairDiskSheet = true })

            if let repairError {
                Text(repairError)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomEmpty)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .sheet(isPresented: $showingRepairDiskSheet) {
            ExternalDiskPickerSheet(
                title: "Select External Disk",
                message: "Use this only when the DenPod has not mapped over USB automatically. The chosen whole disk becomes the repair target. The macOS startup disk is never offered.",
                confirmTitle: "Use This Disk") { disk in
                showingRepairDiskSheet = false
                selectRepairDisk(disk)
            }
        }
        .task { await syncRepairTarget() }
        .onChange(of: repairPresenceKey) { _, _ in
            Task { await syncRepairTarget() }
        }
    }

    /// The facts whose change re-resolves the repair target: the mounted
    /// device, and the USB-attached device (name, mounted state, disks,
    /// Service Mode, serial) behind it. An unmounted E-08 DenPod changes
    /// this key the moment it enumerates.
    private var repairPresenceKey: String {
        [
            store.monitor.connectedDevice?.id ?? "",
            store.monitor.attachedDevice?.name ?? "",
            String(store.monitor.attachedDevice?.isMounted ?? false),
            store.monitor.attachedDevice?.bsdDisks.joined(separator: ",") ?? "",
            String(store.monitor.attachedDevice?.isServiceMode ?? false),
            store.monitor.attachedDevice?.serial ?? "",
            String(store.monitor.attachedDevice?.isDFU ?? false),
        ].joined(separator: "|")
    }

    // MARK: - Service Mode cluster

    private var serviceModeCluster: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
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
                    if let statusError = store.serviceModeStatusError {
                        Text("Status unknown: \(statusError)")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.roomError)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                }

                Spacer(minLength: 12)

                if store.isServiceMode {
                    Button("Refresh") {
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
                        .help("Ask the DenPod for write access. Hold Centre on the DenPod to confirm.")
                    } else {
                        Button("Relock Read-Only") {
                            Task { @MainActor in
                                await store.relockServiceMode()
                            }
                        }
                        .buttonStyle(.glass)
                        .help("Return the DenPod to read-only Service Mode.")
                    }
                }
            }

            if store.isServiceMode && store.serviceModeReadOnly {
                UpdatesChrome.helperText("To unlock: press Request Write Unlock, then hold Centre on the DenPod.")
            } else if !store.isServiceMode {
                UpdatesChrome.helperText("Service Mode is not active. Repair works over USB once the DenPod reports it.")
            }
        }
    }

    private var serviceModeHeading: String {
        guard store.isServiceMode else {
            return "Service Mode not active"
        }
        if store.serviceModeReadOnly {
            return store.serviceModeAwaitingConfirm
                ? "Read-only — hold Centre on the DenPod to confirm"
                : "Service Mode · Read-Only"
        }
        return "Service Mode · Write Unlocked"
    }

    // MARK: - E-08 banner

    private var showsE08Banner: Bool {
        if journalCheckFailed { return true }
        let code = repairTarget?.failureCode
            ?? store.monitor.connectedDevice?.failureCode
        if code == "E-08" { return true }
        // Unmounted but present on the bus: the classic E-08 shape — the
        // journal is dirty and macOS will not mount the volume.
        return store.monitor.connectedDevice == nil
            && store.monitor.attachedDevice != nil
            && store.monitor.attachedDevice?.isDFU != true
    }

    private var e08Banner: some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                Image(systemName: "exclamationmark.triangle.fill")
                    .foregroundStyle(DenPodTheme.roomError)
                Text("The journal may be dirty and stopping the DenPod mounting (E-08). Check it read-only, take the verified backup, then run the repair below.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }

            UpdatesChrome.technicalDetails("How repair works") {
                Text("The helper unmounts the disk, runs the volume repair (which replays the journal), and if that refuses the unmounted volume falls back to a direct journal replay — never a journal delete or erase. It then unmounts cleanly and verifies read-only. Eject when done so the replayed journal stays replayed.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(DenPodTheme.roomError.opacity(0.08), in: RoundedRectangle(cornerRadius: 12))
        .overlay {
            RoundedRectangle(cornerRadius: 12)
                .stroke(DenPodTheme.roomError.opacity(0.35), lineWidth: 1)
        }
    }

    // MARK: - target resolution

    @MainActor
    private func syncRepairTarget() async {
        let connected = store.monitor.connectedDevice
        let attached = store.monitor.attachedDevice
        // `diskutil list -plist` runs inside the detached task, off the
        // main actor; only the pure resolver runs there.
        let resolved = await Task.detached(priority: .utility) {
            RepairTargetResolver.resolve(
                connected: connected,
                attached: attached,
                mountedSliceProvider: { mountedSlice(for: $0) },
                plistProvider: { Self.diskutilListPlist(wholeDisk: $0) })
        }.value

        guard let resolved, let disk = resolved.bsdDisk else {
            // Disconnected (and not a manually picked disk): the stale
            // target identity goes away. The outcome/backup display is
            // kept until a new target supersedes it.
            if !isManualTarget,
               store.monitor.connectedDevice == nil,
               store.monitor.attachedDevice == nil {
                repairTarget = nil
                claimedDisk = false
                isClaiming = false
            }
            return
        }

        let key = resolved.usbSerial ?? disk
        if let current = repairTarget, current.key == key {
            // Same device (possibly renumbered): keep claimed/backup
            // provenance, take the freshest slice spelling.
            repairTarget = RepairTarget(
                id: resolved.id, name: resolved.name,
                bsdDisk: disk, bsdSlice: resolved.bsdSlice,
                failureCode: resolved.failureCode ?? current.failureCode,
                usbSerial: resolved.usbSerial)
            isManualTarget = false
            return
        }
        if let current = repairTarget, claimedDisk,
           let serial = resolved.usbSerial, current.usbSerial == serial {
            repairTarget = RepairTarget(
                id: resolved.id, name: resolved.name,
                bsdDisk: disk, bsdSlice: resolved.bsdSlice,
                failureCode: resolved.failureCode ?? current.failureCode,
                usbSerial: resolved.usbSerial)
            isManualTarget = false
            return
        }

        repairTarget = RepairTarget(
            id: resolved.id, name: resolved.name,
            bsdDisk: disk, bsdSlice: resolved.bsdSlice,
            failureCode: resolved.failureCode,
            usbSerial: resolved.usbSerial)
        isManualTarget = false
        claimedDisk = false
        isClaiming = false
        rawImage = nil
        repairOutcome = nil
        repairError = nil
        journalCheckText = nil
        journalFullOutput = nil
        journalCheckFailed = false
    }

    /// `diskutil list -plist /dev/<disk>` stdout, or empty data when the
    /// listing cannot be read (the resolver's fallbacks then apply).
    /// Only ever called off the main actor.
    nonisolated private static func diskutilListPlist(wholeDisk: String) -> Data {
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

    private func selectRepairDisk(_ disk: String) {
        repairTarget = RepairTarget(id: disk, name: disk,
                                    bsdDisk: disk, bsdSlice: disk,
                                    failureCode: nil)
        isManualTarget = true
        claimedDisk = false
        isClaiming = false
        rawImage = nil
        repairOutcome = nil
        repairError = nil
        journalCheckText = nil
        journalFullOutput = nil
        journalCheckFailed = false
    }

    // MARK: - steps

    @MainActor
    private func checkJournal() async {
        guard let slice = repairTarget?.bsdSlice ?? repairTarget?.bsdDisk else {
            journalCheckText = "No repair target is identified yet, so the journal cannot be checked."
            journalCheckFailed = true
            return
        }
        isWorking = true
        isCheckingJournal = true
        defer {
            isWorking = false
            isCheckingJournal = false
        }

        let outcome = await DenPodHelperRunner.run(["verify", slice])
        let combined = [outcome.stdout, outcome.stderr]
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
            .joined(separator: "\n")
        journalFullOutput = combined.isEmpty ? outcome.displayText : combined
        if outcome.ok {
            journalCheckText = "Journal check passed: \(outcome.displayText)"
            journalCheckFailed = false
        } else {
            journalCheckText = outcome.displayText
            journalCheckFailed = true
        }
    }

    @MainActor
    private func claimDisk() async {
        guard let disk = repairTarget?.bsdDisk else {
            repairError = "The disk identifier is unavailable, so the disk cannot be claimed."
            return
        }
        // Claiming is marked BEFORE awaiting the helper, so a monitor
        // change that unmounts the volume cannot race this claim and
        // seal the wrong slice behind it.
        isClaiming = true
        isWorking = true
        repairError = nil
        defer {
            isWorking = false
            isClaiming = false
        }

        let outcome = await DenPodHelperRunner.run(["unmount", disk])
        if outcome.ok {
            claimedDisk = true
        } else {
            repairError = outcome.displayText
        }
    }

    @MainActor
    private func runRepair() async {
        guard rawImage != nil else {
            repairError = "Repair is refused until a verified raw backup exists."
            return
        }
        guard let slice = repairTarget?.bsdSlice else {
            repairError = "The volume slice could not be identified, so the repair cannot be run."
            return
        }
        isWorking = true
        repairError = nil
        defer { isWorking = false }

        // In read-only Service Mode the repair would be refused at the
        // device: run and verify the unlock first, and abort cleanly —
        // nothing repaired — if it does not unlock.
        if store.isServiceMode && store.serviceModeReadOnly {
            let unlock = await store.requestServiceWriteUnlock()
            guard unlock == .unlocked || !store.serviceModeReadOnly else {
                repairError = "Write unlock is still waiting for Centre on the DenPod. Nothing was repaired — hold Centre and try again."
                return
            }
        }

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

    @MainActor
    private func ejectRepairTarget() async {
        guard let disk = repairTarget?.bsdDisk else {
            journalCheckText = "No repair target is identified yet, so there is nothing to eject."
            return
        }
        isWorking = true
        defer { isWorking = false }

        let outcome = await DenPodHelperRunner.run(["eject", disk])
        if outcome.ok {
            // The target identity clears on eject; the outcome and backup
            // display stay until a new target supersedes them.
            repairTarget = nil
            isManualTarget = false
            claimedDisk = false
            isClaiming = false
            journalCheckText = "Ejected. It is now safe to disconnect the cable."
            journalCheckFailed = false
        } else {
            journalCheckText = "The DenPod could not be ejected: \(outcome.displayText)"
            journalCheckFailed = true
        }
    }
}
