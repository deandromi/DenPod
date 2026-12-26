// DenPod companion — InstallWizardView health (journal check) step.

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

extension InstallWizardView {
    // MARK: - health (the journal check, before any write)

    var healthContent: some View {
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
}
