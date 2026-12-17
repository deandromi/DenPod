// DenPod companion — §7.3's storage breakdown sheet.
//
// The numbers come from `CompanionStore.storageBreakdown`, which is computed
// from the same `DeviceSnapshot` the sync planner receives, so this view and the
// sync arithmetic cannot disagree about what the device holds. Free space comes
// from the connected volume with the snapshot as a fallback; the capacity bar
// keeps the used and free portions in one picture.

import SwiftUI
import DenPodCompanion

public struct StorageBreakdownView: View {
    @Environment(CompanionStore.self) private var store
    @Environment(\.dismiss) private var dismiss

    public init() {}

    public var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 20) {
                header

                if let breakdown = store.storageBreakdown,
                   let device = store.monitor.connectedDevice {
                    summaryCard(breakdown: breakdown, device: device)
                    kindsCard(breakdown: breakdown)
                    largestSection(breakdown: breakdown)
                } else {
                    emptyState
                }
            }
            .frame(maxWidth: 860, alignment: .leading)
            .padding(.horizontal, 28)
            .padding(.vertical, 24)
            .frame(maxWidth: .infinity, alignment: .center)
        }
        .frame(minWidth: 620, idealWidth: 860, minHeight: 460, idealHeight: 640)
        .background(DenPodTheme.canvas)
    }

    // MARK: - Header

    private var header: some View {
        HStack(alignment: .top, spacing: 16) {
            VStack(alignment: .leading, spacing: 4) {
                Text("Device")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                Text("Storage")
                    .font(DenPodTheme.displayFont)
                    .foregroundStyle(DenPodTheme.ink)

                if let device = store.monitor.connectedDevice {
                    Text(device.name)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                }

                if let status = store.statusMessage, !status.isEmpty {
                    Text(status)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(store.accent.color)
                        .fixedSize(horizontal: false, vertical: true)
                        .padding(.top, 2)
                }
            }

            Spacer(minLength: 16)

            HStack(spacing: 8) {
                Button {
                    Task { @MainActor in
                        await store.refreshFromDevice()
                    }
                } label: {
                    Label("Refresh", systemImage: "arrow.clockwise")
                }
                .buttonStyle(.glass)
                .disabled(store.monitor.connectedDevice == nil
                          || store.isReloading
                          || store.isSyncing)
                .help("Read the device's storage again")

                Button("Done") {
                    dismiss()
                }
                .buttonStyle(.glass)
                .keyboardShortcut(.defaultAction)
            }
        }
        .padding(.bottom, 4)
    }

    // MARK: - Empty state

    private var emptyState: some View {
        let hasDevice = store.monitor.connectedDevice != nil
        return VStack(alignment: .leading, spacing: 10) {
            Image(systemName: hasDevice ? "internaldrive" : "cable.connector")
                .font(.system(size: 28))
                .foregroundStyle(DenPodTheme.muted)

            Text(hasDevice ? "Storage breakdown unavailable" : "No DenPod connected")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text(hasDevice
                 ? "Refresh to read the device's library and capacity."
                 : "Connect a DenPod over USB to see what is using its storage.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(24)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 16))
        .overlay {
            RoundedRectangle(cornerRadius: 16)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
    }

    // MARK: - Summary

    private func summaryCard(breakdown: StorageBreakdown,
                             device: ConnectedDevice) -> some View {
        let free = freeBytes(for: device)
        let capacity = capacityBytes(used: breakdown.totalBytes, free: free,
                                     reportedTotal: device.totalBytes)
        let usedFraction = StorageBreakdownFormatting.fraction(
            bytes: breakdown.totalBytes, total: capacity)

        return card {
            HStack(alignment: .top, spacing: 24) {
                summaryStat("Used", breakdown.totalBytes)
                summaryStat("Free", free)
                summaryStat("Capacity", capacity)
                summaryStat("Covers", breakdown.coverBytes)
            }

            VStack(alignment: .leading, spacing: 8) {
                GeometryReader { proxy in
                    ZStack(alignment: .leading) {
                        Capsule()
                            .fill(DenPodTheme.hairline.opacity(0.45))
                        Capsule()
                            .fill(store.accent.color)
                            .frame(width: breakdown.totalBytes > 0
                                   ? max(3, proxy.size.width * usedFraction)
                                   : 0)
                            .denPodChange(on: usedFraction)
                    }
                }
                .frame(height: 8)

                HStack(spacing: 12) {
                    Text("\(StorageBreakdownFormatting.fileCountText(breakdown.entryCount))"
                         + " · \(StorageBreakdownFormatting.coverCountText(breakdown.coverFileCount))")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)

                    Spacer(minLength: 12)

                    if capacity > 0 {
                        Text("\(StorageBreakdownFormatting.percentText(bytes: breakdown.totalBytes, total: capacity)) used")
                            .font(DenPodTheme.metaFont.monospacedDigit())
                            .foregroundStyle(DenPodTheme.muted)
                    }
                }
            }
        }
    }

    private func summaryStat(_ label: String, _ bytes: UInt64) -> some View {
        VStack(alignment: .leading, spacing: 3) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            Text(StorageBreakdownFormatting.byteCount(bytes))
                .font(DenPodTheme.headingFont.monospacedDigit())
                .foregroundStyle(DenPodTheme.ink)
                .lineLimit(1)
                .minimumScaleFactor(0.75)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    // MARK: - By kind

    private func kindsCard(breakdown: StorageBreakdown) -> some View {
        card {
            Text("By kind")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            VStack(alignment: .leading, spacing: 14) {
                ForEach(breakdown.kindTotals) { total in
                    storageBarRow(
                        title: StorageBreakdownFormatting.kindTitle(total.kind),
                        systemImage: StorageBreakdownFormatting.kindSystemImage(total.kind),
                        bytes: total.bytes,
                        detail: StorageBreakdownFormatting.fileCountText(total.fileCount),
                        total: breakdown.totalBytes,
                        tint: store.accent.color)
                }

                if breakdown.coverBytes > 0 || breakdown.coverFileCount > 0 {
                    storageBarRow(
                        title: "Covers",
                        systemImage: "photo",
                        bytes: breakdown.coverBytes,
                        detail: StorageBreakdownFormatting.fileCountText(breakdown.coverFileCount),
                        total: breakdown.totalBytes,
                        tint: store.accent.color.opacity(0.55))
                }
            }
        }
    }

    private func storageBarRow(title: String,
                               systemImage: String,
                               bytes: UInt64,
                               detail: String,
                               total: UInt64,
                               tint: Color) -> some View {
        let fraction = StorageBreakdownFormatting.fraction(bytes: bytes, total: total)

        return VStack(alignment: .leading, spacing: 5) {
            HStack(spacing: 8) {
                Image(systemName: systemImage)
                    .font(.caption)
                    .foregroundStyle(DenPodTheme.muted)
                    .frame(width: 16)

                Text(title)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)

                Text(detail)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                Spacer(minLength: 8)

                Text(StorageBreakdownFormatting.byteCount(bytes))
                    .font(DenPodTheme.infoFont.monospacedDigit())
                    .foregroundStyle(DenPodTheme.ink)

                Text(StorageBreakdownFormatting.percentText(bytes: bytes, total: total))
                    .font(DenPodTheme.metaFont.monospacedDigit())
                    .foregroundStyle(DenPodTheme.muted)
                    .frame(width: 40, alignment: .trailing)
            }

            GeometryReader { proxy in
                ZStack(alignment: .leading) {
                    Capsule()
                        .fill(DenPodTheme.hairline.opacity(0.35))
                    Capsule()
                        .fill(tint)
                        .frame(width: bytes > 0
                               ? max(3, proxy.size.width * fraction)
                               : 0)
                        .denPodChange(on: fraction)
                }
            }
            .frame(height: 5)
            .accessibilityHidden(true)
        }
        .accessibilityElement(children: .combine)
    }

    // MARK: - Largest albums and files

    private func largestSection(breakdown: StorageBreakdown) -> some View {
        HStack(alignment: .top, spacing: 16) {
            largestAlbumsCard(breakdown.largestAlbums)
            largestFilesCard(breakdown.largestFiles)
        }
    }

    private func largestAlbumsCard(_ albums: [StorageBreakdown.AlbumTotal]) -> some View {
        let maxBytes = albums.first?.bytes ?? 0

        return card {
            Text("Largest albums")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            if albums.isEmpty {
                Text("No albums on the device.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                VStack(alignment: .leading, spacing: 10) {
                    ForEach(albums) { album in
                        VStack(alignment: .leading, spacing: 4) {
                            HStack(alignment: .firstTextBaseline, spacing: 8) {
                                Text(album.album)
                                    .font(DenPodTheme.infoFont)
                                    .foregroundStyle(DenPodTheme.ink)
                                    .lineLimit(1)
                                    .truncationMode(.middle)

                                Text(StorageBreakdownFormatting.fileCountText(album.fileCount))
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)

                                Spacer(minLength: 8)

                                Text(StorageBreakdownFormatting.byteCount(album.bytes))
                                    .font(DenPodTheme.infoFont.monospacedDigit())
                                    .foregroundStyle(DenPodTheme.ink)
                            }

                            GeometryReader { proxy in
                                let fraction = StorageBreakdownFormatting.fraction(
                                    bytes: album.bytes, total: maxBytes)
                                ZStack(alignment: .leading) {
                                    Capsule()
                                        .fill(DenPodTheme.hairline.opacity(0.35))
                                    Capsule()
                                        .fill(store.accent.color.opacity(0.75))
                                        .frame(width: album.bytes > 0
                                               ? max(3, proxy.size.width * fraction)
                                               : 0)
                                }
                            }
                            .frame(height: 4)
                            .accessibilityHidden(true)
                        }
                        .accessibilityElement(children: .combine)
                    }
                }
            }
        }
    }

    private func largestFilesCard(_ files: [StorageBreakdown.FileItem]) -> some View {
        card {
            Text("Largest files")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            if files.isEmpty {
                Text("No files on the device.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                VStack(alignment: .leading, spacing: 10) {
                    ForEach(files) { file in
                        HStack(alignment: .firstTextBaseline, spacing: 8) {
                            VStack(alignment: .leading, spacing: 2) {
                                Text(file.path)
                                    .font(DenPodTheme.infoFont)
                                    .foregroundStyle(DenPodTheme.ink)
                                    .lineLimit(1)
                                    .truncationMode(.middle)
                                    .help(file.path)

                                Text(StorageBreakdownFormatting.kindTitle(file.kind))
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                            }

                            Spacer(minLength: 8)

                            Text(StorageBreakdownFormatting.byteCount(file.bytes))
                                .font(DenPodTheme.infoFont.monospacedDigit())
                                .foregroundStyle(DenPodTheme.ink)
                        }
                        .accessibilityElement(children: .combine)
                    }
                }
            }
        }
    }

    // MARK: - Card chrome and arithmetic

    private func card<Content: View>(@ViewBuilder content: () -> Content) -> some View {
        VStack(alignment: .leading, spacing: 14) {
            content()
        }
        .padding(18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 16))
        .overlay {
            RoundedRectangle(cornerRadius: 16)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
    }

    private func freeBytes(for device: ConnectedDevice) -> UInt64 {
        if device.freeBytes > 0 { return device.freeBytes }
        return store.deviceSnapshot.freeBytes
    }

    private func capacityBytes(used: UInt64, free: UInt64,
                               reportedTotal: UInt64) -> UInt64 {
        let sum = used.addingReportingOverflow(free)
        let minimum = sum.overflow ? UInt64.max : sum.partialValue
        return max(reportedTotal, minimum)
    }
}

/// Pure formatting and proportional-width arithmetic for the storage sheet,
/// kept separate from the view so the numbers can be tested directly.
enum StorageBreakdownFormatting {
    static func byteCount(_ bytes: UInt64) -> String {
        ByteCountFormatter.string(fromByteCount: Int64(clamping: bytes),
                                  countStyle: .file)
    }

    /// A clamped 0…1 fraction for a bar width. Zero totals give zero width,
    /// never a division by zero or a NaN.
    static func fraction(bytes: UInt64, total: UInt64) -> Double {
        guard total > 0 else { return 0 }
        return min(max(Double(bytes) / Double(total), 0), 1)
    }

    static func percentText(bytes: UInt64, total: UInt64) -> String {
        guard total > 0 else { return "0%" }
        let percent = Int((fraction(bytes: bytes, total: total) * 100).rounded())
        return "\(percent)%"
    }

    static func fileCountText(_ count: Int) -> String {
        count == 1 ? "1 file" : "\(count) files"
    }

    static func coverCountText(_ count: Int) -> String {
        count == 1 ? "1 cover" : "\(count) covers"
    }

    static func kindTitle(_ kind: LibraryKind) -> String {
        switch kind {
        case .music: return "Music"
        case .games: return "Games"
        case .settings: return "Settings"
        case .podcasts: return "Podcasts"
        case .audiobooks: return "Audiobooks"
        }
    }

    static func kindSystemImage(_ kind: LibraryKind) -> String {
        switch kind {
        case .music: return "music.note"
        case .games: return "gamecontroller"
        case .settings: return "gearshape"
        case .podcasts: return "mic"
        case .audiobooks: return "book"
        }
    }
}
