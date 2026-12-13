// DenPod companion — the one 1–5 repair sequence (§8.7, §8.8's backup gate).
//
//   1. Check the journal, read-only
//   2. Claim the disk
//   3. Verified raw backup — the mandatory gate; repair stays locked without it
//   4. Run the repair
//   5. Outcome & safe eject
//
// This view only draws the sequence and its gates; RepairRecoveryCard owns
// the state and runs the helper commands.

import SwiftUI

struct RepairTarget: Equatable {
    let id: String
    let name: String
    let bsdDisk: String?
    let bsdSlice: String?
    let failureCode: String?
    let usbSerial: String?

    init(id: String, name: String, bsdDisk: String?, bsdSlice: String?,
         failureCode: String? = nil, usbSerial: String? = nil) {
        self.id = id
        self.name = name
        self.bsdDisk = bsdDisk
        self.bsdSlice = bsdSlice
        self.failureCode = failureCode
        self.usbSerial = usbSerial
    }

    /// Repair state is keyed by USB identity, not by BSD node: renumbering
    /// (`disk7` → `disk9`) must not wipe backup provenance mid-repair.
    var key: String { usbSerial ?? bsdDisk ?? id }
}

struct RepairOutcome: Equatable {
    let succeeded: Bool
    let exitCode: Int32
    let output: String
    let lostAndFound: [String]
    let finishedAt: Date
}

enum RepairStepStatus {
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

struct RepairStepRow<Content: View>: View {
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

struct RepairStepsView: View {
    @Environment(CompanionStore.self) private var store

    let target: RepairTarget?
    @Binding var rawImage: VerifiedRawImage?
    let claimedDisk: Bool
    let isClaiming: Bool
    let isWorking: Bool
    let isCheckingJournal: Bool
    let journalCheckText: String?
    let journalCheckFailed: Bool
    let journalFullOutput: String?
    let repairOutcome: RepairOutcome?
    let onCheckJournal: () -> Void
    let onClaim: () -> Void
    let onRunRepair: () -> Void
    let onEject: () -> Void
    let onSelectDisk: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            checkJournalStep
            claimStep
            backupStep
            runRepairStep
            outcomeStep
        }
    }

    // MARK: - 1. journal check

    private var checkJournalStep: some View {
        RepairStepRow(
            number: 1,
            title: "Check Journal (Read-Only)",
            detail: "A read-only check first, so a dirty journal is named before anything is written.",
            status: journalCheckText != nil && !journalCheckFailed ? .done : .next
        ) {
            VStack(alignment: .leading, spacing: 8) {
                HStack(alignment: .firstTextBaseline, spacing: 12) {
                    Button("Check Journal (Read-Only)") {
                        onCheckJournal()
                    }
                    .buttonStyle(.glass)
                    .disabled(journalTarget == nil || isWorking || isCheckingJournal)
                    .help(journalTarget == nil
                          ? "No repair target is identified yet."
                          : "Run the read-only journal check.")

                    if isCheckingJournal {
                        ProgressView().controlSize(.small)
                    }
                }

                if journalTarget == nil {
                    UpdatesChrome.helperText("No repair target is identified yet — connect the DenPod.")
                }

                if let journalCheckText {
                    Text(journalCheckText)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(journalCheckFailed ? DenPodTheme.roomEmpty : DenPodTheme.ink)
                        .textSelection(.enabled)
                        .fixedSize(horizontal: false, vertical: true)

                    if let journalFullOutput, !journalFullOutput.isEmpty {
                        UpdatesChrome.technicalDetails("Full journal output") {
                            UpdatesChrome.monoLine(journalFullOutput)
                        }
                    }
                }
            }
        }
    }

    // MARK: - 2. claim

    private var claimStep: some View {
        RepairStepRow(
            number: 2,
            title: "Claim Disk",
            detail: "Unmount the whole disk so nothing on the Mac changes it while it is repaired.",
            status: claimedDisk ? .done : .next
        ) {
            VStack(alignment: .leading, spacing: 8) {
                HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button(claimedDisk ? "Disk Claimed" : "Claim Disk") {
                    onClaim()
                }
                .buttonStyle(.glass)
                .disabled(claimedDisk || target?.bsdDisk == nil || isWorking || isClaiming)
                .help(target?.bsdDisk == nil
                      ? "No disk is identified yet."
                      : "Unmount the disk above before the backup.")

                if let disk = target?.bsdDisk {
                    Text(disk)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }

                if isClaiming {
                    ProgressView().controlSize(.small)
                    Text("Claiming…")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                } else if claimedDisk {
                    Text("Claimed.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
                }

                if target?.bsdDisk == nil {
                    UpdatesChrome.helperText("No disk identified yet — connect the DenPod, or pick one in step 5.")
                }
            }
        }
    }

    // MARK: - 3. verified backup (the mandatory gate)

    private var backupStep: some View {
        RepairStepRow(
            number: 3,
            title: "Verified Raw Backup",
            detail: "Mandatory gate: a whole-disk backup, read back and hashed. Repair stays locked without it.",
            status: rawImage != nil ? .done : (claimedDisk ? .next : .locked)
        ) {
            if claimedDisk {
                RawImageCaptureControl(bsdDisk: target?.bsdDisk,
                                       deviceName: target?.name ?? "DenPod",
                                       image: $rawImage)
            } else {
                UpdatesChrome.helperText("Claim the disk first.")
            }
        }
    }

    // MARK: - 4. run repair

    private var runRepairStep: some View {
        RepairStepRow(
            number: 4,
            title: "Run Repair",
            detail: "Replays the journal on the volume, then verifies it. The verified backup above is the undo path.",
            status: repairOutcome != nil
                ? .done
                : (claimedDisk && rawImage != nil ? .next : .locked)
        ) {
            VStack(alignment: .leading, spacing: 8) {
                HStack(alignment: .firstTextBaseline, spacing: 12) {
                    Button("Run Repair") {
                        onRunRepair()
                    }
                    .buttonStyle(.glassProminent)
                    .tint(store.accent.color)
                    .disabled(!claimedDisk || rawImage == nil || isWorking || isCheckingJournal)
                    .help(runRepairHelp)

                    if isWorking && !isClaiming && !isCheckingJournal {
                        ProgressView().controlSize(.small)
                    }
                }

                if target?.bsdSlice == nil {
                    UpdatesChrome.helperText("The volume slice could not be identified, so the repair cannot be run.")
                } else if rawImage == nil {
                    UpdatesChrome.helperText("Repair stays locked until a verified raw backup exists.")
                } else if store.isServiceMode && store.serviceModeReadOnly {
                    UpdatesChrome.helperText("In Service Mode this first unlocks write access — hold Centre on the DenPod to confirm.")
                }
            }
        }
    }

    private var runRepairHelp: String {
        if rawImage == nil { return "A verified raw backup is required first." }
        if !claimedDisk { return "Claim the disk first." }
        return "Run the repair on the verified-backed-up volume."
    }

    // MARK: - 5. outcome & safe eject

    private var outcomeStep: some View {
        RepairStepRow(
            number: 5,
            title: "Outcome & Safe Eject",
            detail: "What happened, then eject cleanly so a repaired journal stays repaired.",
            status: repairOutcome != nil ? .done : .locked
        ) {
            VStack(alignment: .leading, spacing: 10) {
                if let repairOutcome {
                    outcomeContent(repairOutcome)
                } else {
                    UpdatesChrome.helperText("Waiting for the repair. Afterwards, eject from here.")
                }

                HStack(alignment: .firstTextBaseline, spacing: 12) {
                    Button("Safely Eject") {
                        onEject()
                    }
                    .buttonStyle(.glass)
                    .disabled(target?.bsdDisk == nil || isWorking)
                    .help(target?.bsdDisk == nil
                          ? "No disk is identified to eject."
                          : "Eject the disk cleanly.")

                    Button("Select External Disk…") {
                        onSelectDisk()
                    }
                    .buttonStyle(.glass)
                    .disabled(isWorking)
                    .help("Name a whole external disk as the repair target.")
                }

                if target?.bsdDisk == nil {
                    UpdatesChrome.helperText("No disk identified — use “Select External Disk…” if USB attach has not mapped the device.")
                }
            }
        }
    }

    @ViewBuilder
    private func outcomeContent(_ outcome: RepairOutcome) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(outcome.succeeded ? "Repair completed." : "Repair did not complete.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(outcome.succeeded ? store.accent.color : DenPodTheme.roomEmpty)

            Text(conclusionText(outcome))
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            Text("The disk remains cleanly unmounted until you replug it — reconnecting is how it mounts again.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            UpdatesChrome.technicalDetails("Full repair output") {
                UpdatesChrome.monoLine(outcome.output.isEmpty ? "No output was returned." : outcome.output)
                if !outcome.lostAndFound.isEmpty {
                    ForEach(outcome.lostAndFound, id: \.self) { line in
                        UpdatesChrome.monoLine(line)
                    }
                }
                if let rawImage {
                    UpdatesChrome.monoLine(rawImage.path)
                    UpdatesChrome.monoLine("SHA-256 \(rawImage.hash.prefix(16))…")
                }
            }
        }
    }

    private func conclusionText(_ outcome: RepairOutcome) -> String {
        if outcome.succeeded {
            if outcome.lostAndFound.isEmpty {
                return "Nothing was moved aside; the volume is intact and can be trusted again."
            }
            return "\(outcome.lostAndFound.count) item(s) were moved aside and are recoverable there; the rest of the volume is intact."
        }
        return "Nothing was erased. Do not write to the disk until the failure is understood; the verified backup is still the fallback."
    }

    private var journalTarget: String? {
        target?.bsdSlice ?? target?.bsdDisk
    }
}
