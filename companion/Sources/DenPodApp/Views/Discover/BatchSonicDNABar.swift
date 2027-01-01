// DenPod companion — the batch Sonic DNA bar on the Discover hub.
//
// A calm, flat strip in the museum's own language: no card, no shadow, no
// pill — a hairline under the block, the theme's serif for the title and the
// sans for the machine's numbers, and a three-pixel progress rule drawn as
// plain rectangles. The bar is always present so the feature is discoverable:
// idle, it offers the CPU budget and one explicit Start; running, it reports
// cached vs analyzed counts and the ETA and hands over Pause, Resume and
// Cancel. Analysis only ever starts from a person's press (§7.4).

import SwiftUI
import DenPodCompanion

public struct BatchSonicDNABar: View {
    @Environment(CompanionStore.self) private var store

    public init() {}

    public var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .center, spacing: 16) {
                Text("Sonic DNA batch")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)

                // The budget picker stays enabled during a run so the person
                // can retune concurrency live — the analyzer's permit gate
                // picks up the new budget on the next poll.
                Picker("CPU budget", selection: Binding(
                    get: { store.batchAnalysisBudget },
                    set: { budget in
                        Task { @MainActor in await store.setBatchBudget(budget) }
                    }
                )) {
                    ForEach(BatchAnalysisBudget.allCases, id: \.self) { budget in
                        Text(budget.displayName).tag(budget)
                    }
                }
                .labelsHidden()
                .pickerStyle(.segmented)
                .frame(width: 240)
                .disabled(store.isPreparingBatchSonicDNA)
                .help("Quiet uses one worker, Balanced two, Fast four")

                Spacer(minLength: 12)

                actionButtons
            }

            if store.isPreparingBatchSonicDNA {
                Text("Hashing library files…")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
            }

            if let progress = store.batchAnalysisProgress, progress.total > 0 {
                flatProgressRule(fraction: progress.fractionCompleted)
                countsLine(progress)
            }

            if let status = store.batchAnalysisStatus, !status.isEmpty {
                Text(status)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 12)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(DenPodTheme.canvas)
        .denPodBlockHairline()
    }

    // MARK: - state

    private var progress: BatchAnalysisProgress? {
        store.batchAnalysisProgress
    }

    private var isRunning: Bool {
        progress?.isRunning == true
    }

    private var isPaused: Bool {
        progress?.isPaused == true
    }

    // MARK: - buttons

    @ViewBuilder
    private var actionButtons: some View {
        if store.isPreparingBatchSonicDNA {
            Button("Cancel") {
                Task { @MainActor in await store.cancelBatchSonicDNA() }
            }
            .buttonStyle(.glass)
        } else if isRunning {
            if isPaused {
                Button("Resume") {
                    Task { @MainActor in await store.resumeBatchSonicDNA() }
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
            } else {
                Button("Pause") {
                    Task { @MainActor in await store.pauseBatchSonicDNA() }
                }
                .buttonStyle(.glass)
            }
            Button("Cancel") {
                Task { @MainActor in await store.cancelBatchSonicDNA() }
            }
            .buttonStyle(.glass)
        } else {
            Button("Analyze Library") {
                Task { @MainActor in
                    await store.startBatchSonicDNA(budget: store.batchAnalysisBudget)
                }
            }
            .buttonStyle(.glassProminent)
            .tint(store.accent.color)
            .disabled(store.libraryTracks.isEmpty || store.batchRunInFlight)
            .help(store.libraryTracks.isEmpty
                  ? "Add music to the library first"
                  : "Analyze Sonic DNA and loudness for the readable library")
        }
    }

    // MARK: - the flat progress rule and the machine's numbers

    /// A three-pixel rule drawn as plain rectangles — no rounded tracking
    /// capsule, matching §5's flat rules.
    private func flatProgressRule(fraction: Double) -> some View {
        GeometryReader { proxy in
            ZStack(alignment: .leading) {
                Rectangle()
                    .fill(DenPodTheme.hairline.opacity(0.35))
                Rectangle()
                    .fill(store.accent.color)
                    .frame(width: proxy.size.width * CGFloat(min(1, max(0, fraction))))
                    .denPodChange(on: fraction)
            }
        }
        .frame(height: 3)
        .accessibilityElement()
        .accessibilityLabel("Batch analysis progress")
        .accessibilityValue("\(Int((progress?.fractionCompleted ?? 0) * 100)) percent")
    }

    private func countsLine(_ progress: BatchAnalysisProgress) -> some View {
        VStack(alignment: .leading, spacing: 3) {
            Text(countText(progress))
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
            if let title = progress.currentTrackTitle, progress.isRunning, !progress.isPaused {
                Text(title)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
            }
        }
    }

    private func countText(_ progress: BatchAnalysisProgress) -> String {
        var parts = [
            "\(progress.completed) of \(progress.total)",
            "\(progress.analyzed) analyzed",
            "\(progress.cachedHits) cached",
        ]
        if progress.failed > 0 {
            parts.append("\(progress.failed) failed")
        }
        var line = parts.joined(separator: " · ")
        if progress.isPaused {
            line += " · paused"
        } else if progress.isRunning,
                  let remaining = progress.estimatedRemainingSeconds,
                  remaining > 0 {
            line += " · about \(Self.etiquette(remaining)) left"
        }
        return line
    }

    /// A calm duration spelling: "45 s", "3 min", "1 h 20 min".
    private static func etiquette(_ seconds: Double) -> String {
        let total = Int(seconds.rounded())
        if total < 60 {
            return "\(total) s"
        }
        let minutes = total / 60
        if minutes < 60 {
            return "\(minutes) min"
        }
        let hours = minutes / 60
        let rest = minutes % 60
        return rest > 0 ? "\(hours) h \(rest) min" : "\(hours) h"
    }
}
