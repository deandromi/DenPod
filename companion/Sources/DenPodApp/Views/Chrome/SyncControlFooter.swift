// DenPod companion — macOS 26 Liquid Glass footer with room state and sync controls.

import SwiftUI
import DenPodCompanion

public struct SyncControlFooter: View {
    @Environment(CompanionStore.self) private var store

    @State private var showingFailures = false

    public init() {}

    public var body: some View {
        GlassEffectContainer(spacing: 8) {
            VStack(alignment: .leading, spacing: 8) {
                if store.isServiceMode {
                    serviceModeBanner
                }

                if store.availableUpdate != nil {
                    updateBanner
                }

                if store.interruptedResumeAvailable && !store.isSyncing && !store.isSyncStarting {
                    resumeBanner
                }

                syncCard
            }
            .denPodChange(on: store.isSyncing)
            .denPodChange(on: store.availableUpdate != nil)
            .denPodChange(on: store.isServiceMode)
        }
    }

    // MARK: - Banners above the sync control

    private var serviceModeBanner: some View {
        Button {
            store.selectedSection = .updatesAndRepair
        } label: {
            HStack(spacing: 8) {
                Image(systemName: store.serviceModeReadOnly
                      ? "lock.shield.fill"
                      : "lock.open.fill")
                    .foregroundStyle(store.serviceModeReadOnly
                                     ? DenPodTheme.roomError
                                     : DenPodTheme.roomSync)
                VStack(alignment: .leading, spacing: 1) {
                    Text(store.serviceModeReadOnly
                         ? "Service Mode · Read-Only"
                         : "Service Mode · Write Unlocked")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.ink)
                    if let code = store.serviceRefusalCode {
                        Text(String(format: "Status code 0x%04X", code))
                            .font(.caption2)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                }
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

            if !store.planRefusals.isEmpty && !store.isSyncing {
                VStack(alignment: .leading, spacing: 2) {
                    ForEach(Array(store.planRefusals.enumerated()), id: \.offset) { _, refusal in
                        Text(refusal.summary)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.roomEmpty)
                            .lineLimit(2)
                    }
                }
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
                    Text(syncButtonTitle)
                        .font(DenPodTheme.infoFont)
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 4)
                }
                .buttonStyle(.glassProminent)
                .tint(store.isSyncing ? DenPodTheme.roomSync : store.accent.color)
                .disabled(!store.canStartLibrarySync)

                if store.isSyncing {
                    Button {
                        store.cancelSync()
                    } label: {
                        Text(store.isCancellingSync ? "Cancelling…" : "Cancel")
                            .font(DenPodTheme.infoFont)
                            .lineLimit(1)
                            .fixedSize(horizontal: true, vertical: false)
                            .padding(.vertical, 4)
                    }
                    .buttonStyle(.glass)
                    .disabled(store.isCancellingSync)
                    .help("Cancel the current sync")
                    .accessibilityLabel(store.isCancellingSync
                                        ? "Cancelling sync"
                                        : "Cancel sync")
                }

                if !store.lastFailures.isEmpty {
                    Button {
                        showingFailures.toggle()
                    } label: {
                        Image(systemName: "exclamationmark.triangle")
                            .foregroundStyle(DenPodTheme.roomEmpty)
                    }
                    .buttonStyle(.glass)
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
        .denPodChange(on: store.syncProgress)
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



    /// The sync button's title: while the connected device has not been
    /// read yet there is no snapshot to sync from, so the button says so
    /// (and `canStartLibrarySync` keeps it disabled) instead of offering a sync
    /// that would write settings and an index from an empty placeholder.
    private var syncButtonTitle: String {
        if store.isSyncing { return "Syncing…" }
        if store.isSyncStarting { return "Preparing sync…" }
        if store.monitor.connectedDevice != nil && !store.isSnapshotLoaded {
            return "Reading device…"
        }
        return "Sync"
    }

    private var deviceTitle: String {
        store.monitor.connectedDevice?.name
            ?? store.attachedButUnmounted?.name
            ?? "No DenPod"
    }

    private var statusSubtitle: String {
        if store.isServiceMode && store.serviceModeReadOnly {
            return "Service Mode · Read-only"
        }
        if store.monitor.connectedDevice == nil {
            if store.attachedButUnmounted != nil {
                return "Connected — music volume not mounted"
            }
            return "Connect via USB"
        }
        if !store.isSnapshotLoaded {
            return "Reading device…"
        }
        if let overflow = store.overflowBytes {
            return "This is \(formatBytes(overflow)) too much"
        }
        if store.isSyncing {
            if store.isCancellingSync {
                return "Cancelling sync…"
            }
            let pct = Int((store.syncProgress * 100).rounded())
            return "Syncing · \(pct)%"
        }
        if store.preparingLibrary { return "Preparing library…" }
        if store.pendingCount > 0 {
            return "\(store.pendingCount) pending"
        }
        if !store.pendingDeviceRemovalPaths.isEmpty {
            let count = store.pendingDeviceRemovalPaths.count
            return count == 1 ? "1 removal pending" : "\(count) removals pending"
        }
        if store.settingsAndPlaylistsDirty {
            return "Settings or playlists updated"
        }
        if !store.planRefusals.isEmpty {
            let noun = store.planRefusals.count == 1 ? "item" : "items"
            return "\(store.planRefusals.count) \(noun) not planned"
        }
        return "Up to date"
    }

    private var statusColor: Color {
        if store.overflowBytes != nil {
            return DenPodTheme.roomEmpty
        }
        if !store.planRefusals.isEmpty && store.pendingCount == 0
            && !store.settingsAndPlaylistsDirty {
            return DenPodTheme.roomEmpty
        }
        if store.isSyncing {
            return DenPodTheme.roomSync
        }
        if store.isServiceMode && store.serviceModeReadOnly {
            return DenPodTheme.roomError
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
