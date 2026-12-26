// DenPod companion — macOS 26 Liquid Glass footer with room state and sync controls.

import SwiftUI
import DenPodCompanion

public struct SyncControlFooter: View {
    @Environment(CompanionStore.self) private var store

    @State private var showingFailures = false
    @State private var showingPreview = false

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
        let status = store.deviceStatus
        return VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .center, spacing: 10) {
                VinylRoomView(
                    state: store.roomState,
                    accent: store.accent,
                    size: 56
                )

                VStack(alignment: .leading, spacing: 2) {
                    Text(status.title)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .lineLimit(1)

                    Text(status.subtitle)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(status.color)
                        .lineLimit(2)
                }
            }

            if !store.pendingBreakdown.isEmpty && !store.isSyncing {
                Text(breakdownSummary)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(2)
            }

            if !store.isSyncing {
                HStack(spacing: 8) {
                    Button {
                        showingPreview.toggle()
                    } label: {
                        HStack(spacing: 5) {
                            Image(systemName: "list.bullet.rectangle")
                                .font(DenPodTheme.metaFont)
                            Text("\(store.pendingCount) pending")
                                .font(DenPodTheme.metaFont)
                        }
                        .foregroundStyle(DenPodTheme.ink)
                        .padding(.horizontal, 8)
                        .padding(.vertical, 4)
                        .background(DenPodTheme.surface, in: Capsule())
                        .overlay {
                            Capsule()
                                .stroke(DenPodTheme.hairline.opacity(0.65), lineWidth: 1)
                        }
                    }
                    .buttonStyle(.plain)
                    .help("Open the sync preview")
                    .accessibilityLabel("Sync preview, \(store.pendingCount) pending")
                    .popover(isPresented: $showingPreview) {
                        SyncPreviewPopover(preview: store.syncPreview)
                    }

                    if store.settingsAndPlaylistsDirty {
                        Text("Settings pending")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .lineLimit(1)
                    }
                    Spacer(minLength: 0)
                }
            }

            if !store.lyricsWarnings.isEmpty && !store.isSyncing {
                HStack(alignment: .firstTextBaseline, spacing: 6) {
                    Image(systemName: "exclamationmark.triangle")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.roomEmpty)
                        .accessibilityHidden(true)
                    Text("Lyrics: \(store.lyricsWarnings.denPodSummary)")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.roomEmpty)
                        .lineLimit(3)
                        .fixedSize(horizontal: false, vertical: true)
                }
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

}
