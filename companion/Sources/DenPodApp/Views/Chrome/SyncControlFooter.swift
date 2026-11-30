// DenPod companion — §7.6 & §8.10's bottom-left corner: the room and the sync control.
//
// Liquid Glass owns the chrome (§7.2), so this footer sits inside a native
// `GlassEffectContainer` with `.glassEffect(.regular.interactive(), in: ...)`.
// Above the control sit the two calm interruptions §7.7 and §7.8 allow: an
// available update banner and an interrupted-sync resume banner. Below them
// sit the room (§8.10), the single pending count across all kinds (§7.6), and
// the one-press Sync button with its `#3E8E4E` fill progress.

import SwiftUI
import DenPodCompanion

public struct SyncControlFooter: View {
    @Environment(CompanionStore.self) private var store

    @State private var showingFailures = false

    public init() {}

    public var body: some View {
        GlassEffectContainer(spacing: 8) {
            VStack(alignment: .leading, spacing: 8) {
                if store.availableUpdate != nil {
                    updateBanner
                }

                if store.interruptedResumeAvailable && !store.isSyncing {
                    resumeBanner
                }

                syncCard
            }
        }
    }

    // MARK: - Banners above the sync control

    private var updateBanner: some View {
        Button {
            store.selectedSection = .updatesAndRepair
        } label: {
            HStack(spacing: 8) {
                Image(systemName: "arrow.down.circle.fill")
                    .foregroundStyle(store.accent.color)
                Text("Update available")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                Spacer(minLength: 4)
                Image(systemName: "chevron.right")
                    .font(.caption2)
                    .foregroundStyle(DenPodTheme.muted)
            }
            .padding(.horizontal, 12)
            .padding(.vertical, 8)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .glassEffect(.regular.interactive(), in: RoundedRectangle(cornerRadius: 12))
    }

    private var resumeBanner: some View {
        Button {
            Task { @MainActor in
                await store.resumeInterruptedSync()
            }
        } label: {
            HStack(spacing: 8) {
                Image(systemName: "arrow.clockwise.circle")
                    .foregroundStyle(DenPodTheme.roomSync)
                Text("Sync interrupted — Continue")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                Spacer(minLength: 4)
            }
            .padding(.horizontal, 12)
            .padding(.vertical, 8)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .glassEffect(.regular.interactive(), in: RoundedRectangle(cornerRadius: 12))
    }

    // MARK: - Room + Sync control

    private var syncCard: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .center, spacing: 10) {
                VinylRoomView(
                    state: store.roomState,
                    accent: store.accent,
                    size: 56
                )

                VStack(alignment: .leading, spacing: 2) {
                    Text(deviceTitle)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .lineLimit(1)

                    Text(statusSubtitle)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(statusColor)
                        .lineLimit(2)
                }
            }

            if !store.pendingBreakdown.isEmpty && !store.isSyncing {
                Text(breakdownSummary)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(2)
            }

            if store.isSyncing {
                syncProgressBar
            }

            HStack(spacing: 8) {
                Button {
                    Task { @MainActor in
                        await store.startSync()
                    }
                } label: {
                    Text(store.isSyncing ? "Syncing…" : "Sync")
                        .font(DenPodTheme.infoFont)
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 6)
                }
                .buttonStyle(.borderedProminent)
                .tint(store.isSyncing ? DenPodTheme.roomSync : store.accent.color)
                .disabled(!canStartSync)

                if !store.lastFailures.isEmpty {
                    Button {
                        showingFailures.toggle()
                    } label: {
                        Image(systemName: "exclamationmark.triangle")
                            .foregroundStyle(DenPodTheme.roomEmpty)
                    }
                    .buttonStyle(.bordered)
                    .help("View failed transfers")
                    .popover(isPresented: $showingFailures) {
                        failuresPopover
                    }
                }
            }
        }
        .padding(12)
        .glassEffect(.regular.interactive(), in: RoundedRectangle(cornerRadius: 16))
    }

    private var syncProgressBar: some View {
        GeometryReader { proxy in
            ZStack(alignment: .leading) {
                Capsule()
                    .fill(DenPodTheme.hairline.opacity(0.6))
                Capsule()
                    .fill(DenPodTheme.roomSync)
                    .frame(width: max(4, proxy.size.width * min(max(store.syncProgress, 0), 1)))
            }
        }
        .frame(height: 6)
        .animation(.linear(duration: 0.12), value: store.syncProgress)
    }

    private var failuresPopover: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Failed items (\(store.lastFailures.count))")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)

            ForEach(Array(store.lastFailures.enumerated()), id: \.offset) { _, failure in
                Text("\(failure.item.path) (\(failure.attempts) attempts)")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
            }
        }
        .padding(14)
        .frame(width: 280, alignment: .leading)
    }

    // MARK: - Helpers

    private var canStartSync: Bool {
        store.monitor.connectedDevice != nil
            && !store.isSyncing
            && store.overflowBytes == nil
            && store.pendingCount > 0
    }

    private var deviceTitle: String {
        store.monitor.connectedDevice?.name
            ?? store.attachedButUnmounted?.name
            ?? "No DenPod"
    }

    private var statusSubtitle: String {
        if store.monitor.connectedDevice == nil {
            if store.attachedButUnmounted != nil {
                return "Connected — music volume not mounted"
            }
            return "Connect via USB"
        }
        if let overflow = store.overflowBytes {
            return "This is \(formatBytes(overflow)) too much"
        }
        if store.isSyncing {
            let pct = Int((store.syncProgress * 100).rounded())
            return "Syncing · \(pct)%"
        }
        if store.pendingCount == 0 {
            return "Up to date"
        }
        return "\(store.pendingCount) pending"
    }

    private var statusColor: Color {
        if store.overflowBytes != nil {
            return DenPodTheme.roomEmpty
        }
        if store.isSyncing {
            return DenPodTheme.roomSync
        }
        return DenPodTheme.muted
    }

    private var breakdownSummary: String {
        store.pendingBreakdown
            .map { "\($0.1) \(kindLabel($0.0))" }
            .joined(separator: " · ")
    }

    private func kindLabel(_ kind: LibraryKind) -> String {
        switch kind {
        case .music: return "music"
        case .podcasts: return "podcasts"
        case .audiobooks: return "audiobooks"
        case .games: return "games"
        case .settings: return "settings"
        }
    }

    private func formatBytes(_ bytes: UInt64) -> String {
        ByteCountFormatter.string(fromByteCount: Int64(clamping: bytes), countStyle: .file)
    }
}
