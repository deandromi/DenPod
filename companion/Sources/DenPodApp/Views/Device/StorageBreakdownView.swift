// DenPod companion — §7.3's storage breakdown, drawn as a flat museum
// Storage & Device Health Ledger.
//
// The numbers come from `CompanionStore.storageBreakdown`, computed from the
// same `DeviceSnapshot` the sync planner receives. The projected-space line is
// derived only from `store.currentPlan` and its `Fit`; when a conversion's
// output size is not measured yet the ledger says so, never an estimate.
// Removal actions call `store.removeFromLibrary(...)`, so every deletion goes
// through the pending sync plan instead of touching the disk directly.

import Foundation
import SwiftUI
import DenPodCompanion

public struct StorageBreakdownView: View {
    @Environment(CompanionStore.self) private var store
    @Environment(\.dismiss) private var dismiss

    public init() {}

    public var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 28) {
                header

                if let breakdown = store.storageBreakdown,
                   store.monitor.connectedDevice != nil {
                    syncProjectionSection
                    kindRowsSection(breakdown: breakdown)
                    largestSection(breakdown: breakdown)
                } else {
                    emptyState
                }
            }
            .frame(maxWidth: 860, alignment: .leading)
            .padding(.horizontal, 32)
            .padding(.vertical, 28)
            .frame(maxWidth: .infinity, alignment: .center)
        }
        .frame(minWidth: 620, idealWidth: 860, minHeight: 460, idealHeight: 640)
        .background(DenPodTheme.canvas)
    }

    // MARK: - Header

    private var header: some View {
        VStack(alignment: .leading, spacing: 18) {
            HStack(alignment: .top, spacing: 16) {
                VStack(alignment: .leading, spacing: 5) {
                    Text("Device")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)

                    Text("Storage")
                        .font(DenPodTheme.displayFont)
                        .foregroundStyle(DenPodTheme.ink)

                    if let device = store.monitor.connectedDevice {
                        Text(device.name)
                            .font(DenPodTheme.nameFont)
                            .foregroundStyle(DenPodTheme.ink)

                        Text(StorageBreakdownFormatting.deviceHealthSummary(
                            boardID: device.boardID,
                            firmware: device.version,
                            isServiceMode: store.isServiceMode,
                            serviceModeReadOnly: store.serviceModeReadOnly,
                            failureCode: device.failureCode))
                            .font(DenPodTheme.metaFont.monospacedDigit())
                            .foregroundStyle(DenPodTheme.muted)
                            .fixedSize(horizontal: false, vertical: true)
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

            if let breakdown = store.storageBreakdown,
               let device = store.monitor.connectedDevice {
                capacityLedger(breakdown: breakdown, device: device)
            }
        }
        .padding(.bottom, 4)
    }

    // MARK: - Capacity and usage proportion

    private func capacityLedger(breakdown: StorageBreakdown,
                                device: ConnectedDevice) -> some View {
        let free = freeBytes(for: device)
        let capacity = capacityBytes(used: breakdown.totalBytes, free: free,
                                     reportedTotal: device.totalBytes)
        let usedFraction = StorageBreakdownFormatting.fraction(
            bytes: breakdown.totalBytes, total: capacity)

        return VStack(alignment: .leading, spacing: 14) {
            HStack(alignment: .firstTextBaseline, spacing: 36) {
                capacityFigure("Free", bytes: free, prominent: true)
                capacityFigure("Total capacity", bytes: capacity, prominent: false)

                Spacer(minLength: 12)

                VStack(alignment: .trailing, spacing: 3) {
                    Text(StorageBreakdownFormatting.percentText(
                        bytes: breakdown.totalBytes, total: capacity))
                        .font(DenPodTheme.headingFont.monospacedDigit())
                        .foregroundStyle(DenPodTheme.ink)
                    Text("used")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }

            // One clean accent rule, never a capsule bar.
            GeometryReader { proxy in
                ZStack(alignment: .leading) {
                    Rectangle()
                        .fill(DenPodTheme.hairline.opacity(0.55))
                    Rectangle()
                        .fill(store.accent.color)
                        .frame(width: breakdown.totalBytes > 0
                               ? max(2, proxy.size.width * usedFraction)
                               : 0)
                        .denPodChange(on: usedFraction)
                }
            }
            .frame(height: 3)
            .accessibilityHidden(true)

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Text("\(StorageBreakdownFormatting.fileCountText(breakdown.entryCount))"
                     + " · \(StorageBreakdownFormatting.coverCountText(breakdown.coverFileCount))")
                    .font(DenPodTheme.metaFont.monospacedDigit())
                    .foregroundStyle(DenPodTheme.muted)

                Spacer(minLength: 12)

                Text("\(StorageBreakdownFormatting.byteCount(breakdown.totalBytes)) used")
                    .font(DenPodTheme.metaFont.monospacedDigit())
                    .foregroundStyle(DenPodTheme.muted)
            }
        }
        .padding(.bottom, 16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func capacityFigure(_ label: String, bytes: UInt64,
                                prominent: Bool) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            Text(StorageBreakdownFormatting.byteCount(bytes))
                .font((prominent ? DenPodTheme.displayFont
                                 : DenPodTheme.headingFont).monospacedDigit())
                .foregroundStyle(DenPodTheme.ink)
                .lineLimit(1)
                .minimumScaleFactor(0.7)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    // MARK: - After pending sync

    private var syncProjectionSection: some View {
        let projection = StorageBreakdownFormatting.pendingSyncProjection(
            for: store.currentPlan)

        return VStack(alignment: .leading, spacing: 6) {
            Text("After pending sync")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text(projection.headline)
                .font(DenPodTheme.infoFont.monospacedDigit())
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            Text(projection.detail)
                .font(DenPodTheme.metaFont.monospacedDigit())
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.bottom, 16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    // MARK: - Hairline-divided kind rows

    private func kindRowsSection(breakdown: StorageBreakdown) -> some View {
        let rows = StorageBreakdownFormatting.kindRows(
            entries: store.deviceSnapshot.entries,
            coverBytes: breakdown.coverBytes,
            coverFileCount: breakdown.coverFileCount,
            lyrics: store.deviceSnapshot.lyricsEntries)

        return VStack(alignment: .leading, spacing: 8) {
            Text("By kind")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            if rows.isEmpty {
                Text("No files on the device.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .padding(.vertical, 8)
            } else {
                VStack(spacing: 0) {
                    ForEach(rows) { row in
                        kindRow(row, total: breakdown.totalBytes)
                    }
                }
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    private func kindRow(_ row: StorageBreakdownFormatting.LedgerRow,
                         total: UInt64) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text(row.title)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)

            Text(StorageBreakdownFormatting.fileCountText(row.fileCount))
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            Spacer(minLength: 12)

            Text(StorageBreakdownFormatting.byteCount(row.bytes))
                .font(DenPodTheme.infoFont.monospacedDigit())
                .foregroundStyle(DenPodTheme.ink)

            Text(StorageBreakdownFormatting.percentText(bytes: row.bytes, total: total))
                .font(DenPodTheme.metaFont.monospacedDigit())
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 44, alignment: .trailing)
        }
        .padding(.vertical, 9)
        .denPodBlockHairline()
        .accessibilityElement(children: .combine)
    }

    // MARK: - Largest albums and files

    private func largestSection(breakdown: StorageBreakdown) -> some View {
        HStack(alignment: .top, spacing: 36) {
            largestAlbumsSection(breakdown.largestAlbums)
            largestFilesSection(breakdown.largestFiles)
        }
    }

    private func largestAlbumsSection(_ albums: [StorageBreakdown.AlbumTotal]) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            sectionHeading("Largest albums")

            if albums.isEmpty {
                Text("No albums on the device.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                ForEach(albums) { album in
                    albumRow(album)
                }
            }
        }
        .padding(.bottom, 14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func largestFilesSection(_ files: [StorageBreakdown.FileItem]) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            sectionHeading("Largest files")

            if files.isEmpty {
                Text("No files on the device.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                ForEach(files) { file in
                    fileRow(file)
                }
            }
        }
        .padding(.bottom, 14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func sectionHeading(_ title: String) -> some View {
        Text(title)
            .font(DenPodTheme.headingFont)
            .foregroundStyle(DenPodTheme.ink)
    }

    private func albumRow(_ album: StorageBreakdown.AlbumTotal) -> some View {
        let albumTracks = tracks(for: album)
        let scheduled = !albumTracks.isEmpty
            && albumTracks.allSatisfy { isScheduled($0) }

        return VStack(alignment: .leading, spacing: 5) {
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                Text(album.album)
                    .font(DenPodTheme.nameFont)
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

            inlineActions(
                revealTitle: "Reveal",
                reveal: { revealAlbum(album) },
                schedule: albumTracks.isEmpty
                    ? nil
                    : { store.removeFromLibrary(albumTracks) },
                isScheduled: scheduled)
        }
    }

    private func fileRow(_ file: StorageBreakdown.FileItem) -> some View {
        let deviceTrack = track(for: file)
        let scheduled = isScheduled(path: file.path)

        return VStack(alignment: .leading, spacing: 5) {
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                VStack(alignment: .leading, spacing: 2) {
                    Text(file.path)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .lineLimit(1)
                        .truncationMode(.middle)
                        .help(file.path)

                    Text("\(StorageBreakdownFormatting.formatTitle(for: file.path, kind: file.kind))"
                         + " · \(StorageBreakdownFormatting.kindTitle(file.kind))")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }

                Spacer(minLength: 8)

                Text(StorageBreakdownFormatting.byteCount(file.bytes))
                    .font(DenPodTheme.infoFont.monospacedDigit())
                    .foregroundStyle(DenPodTheme.ink)
            }

            inlineActions(
                revealTitle: "Reveal",
                reveal: { revealFile(file, track: deviceTrack) },
                schedule: deviceTrack.map { matched in
                    { store.removeFromLibrary([matched]) }
                },
                isScheduled: scheduled)
        }
    }

    private func inlineActions(
        revealTitle: String,
        reveal: @escaping () -> Void,
        schedule: (() -> Void)?,
        isScheduled: Bool
    ) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 16) {
            Button(revealTitle, action: reveal)
                .buttonStyle(.plain)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(store.accent.color)
                .help("Reveal in the library")

            if let schedule {
                if isScheduled {
                    Text("Removal scheduled")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.roomSync)
                } else {
                    Button("Schedule Removal", action: schedule)
                        .buttonStyle(.plain)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .disabled(store.isSyncing || store.isSyncStarting)
                        .help("Schedule removal for the next sync — nothing is deleted directly from disk")
                }
            }
        }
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
        .padding(.vertical, 16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    // MARK: - Actions and arithmetic

    private func revealAlbum(_ album: StorageBreakdown.AlbumTotal) {
        store.selectedSection = .albums
        dismiss()
    }

    private func revealFile(_ file: StorageBreakdown.FileItem, track: Track?) {
        store.selectedSection = StorageBreakdownFormatting.librarySection(for: file.kind)
        if let track {
            store.selectedTrackID = track.contentHash.hex
        }
        dismiss()
    }

    private func track(for file: StorageBreakdown.FileItem) -> Track? {
        let folded = SyncPlanner.foldedDevicePath(file.path)
        return store.deviceTracks.first {
            SyncPlanner.foldedDevicePath($0.path) == folded
        }
    }

    private func tracks(for album: StorageBreakdown.AlbumTotal) -> [Track] {
        store.deviceTracks.filter {
            StorageBreakdown.defaultAlbumName(for: $0.path) == album.album
        }
    }

    private func isScheduled(_ track: Track) -> Bool {
        isScheduled(path: track.path)
    }

    private func isScheduled(path: String) -> Bool {
        let folded = SyncPlanner.foldedDevicePath(path)
        return store.pendingDeviceRemovalPaths.contains {
            SyncPlanner.foldedDevicePath($0) == folded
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

/// Pure formatting, projection and proportional-width arithmetic for the
/// storage ledger, kept separate from the view so the numbers can be tested
/// directly without a window or a device.
enum StorageBreakdownFormatting {

    /// One flat ledger row for a format/kind total or the Covers row.
    struct LedgerRow: Equatable, Identifiable {
        let id: String
        let title: String
        let bytes: UInt64
        let fileCount: Int
    }

    /// The honest "After pending sync" projection derived only from `Fit`.
    struct SyncProjection: Equatable {
        let headline: String
        let detail: String
    }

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

    /// The sidebar destination that inspects a device file of this kind.
    static func librarySection(for kind: LibraryKind) -> SidebarSection {
        switch kind {
        case .music: return .tracks
        case .games: return .games
        case .settings: return .settings
        case .podcasts: return .podcasts
        case .audiobooks: return .audiobooks
        }
    }

    /// A calm header summary: board, firmware, and Service/Sync mode.
    static func deviceHealthSummary(
        boardID: UInt32,
        firmware: DenPodVersion,
        isServiceMode: Bool,
        serviceModeReadOnly: Bool,
        failureCode: String?
    ) -> String {
        let board = String(format: "Board 0x%08X", boardID)
        let firmwareText = "Firmware \(firmware.description)"
        let service: String
        if isServiceMode {
            service = serviceModeReadOnly
                ? "Service Mode · Read-Only"
                : "Service Mode · Write Unlocked"
        } else if let failureCode, !failureCode.isEmpty {
            service = "Failure \(failureCode)"
        } else {
            service = "Sync Mode"
        }
        return "\(board) · \(firmwareText) · \(service)"
    }

    /// The ledger title for one file: its audio format when known, Lyrics for
    /// a sidecar, or its library kind for non-audio files.
    static func formatTitle(for path: String, format: AudioFormat? = nil,
                            kind: LibraryKind = .music) -> String {
        let ext = (path as NSString).pathExtension.lowercased()
        if ext == "lrc" { return "Lyrics" }

        if let format {
            switch format {
            case .flac: return "FLAC"
            case .alac: return "ALAC"
            case .wav: return "WAV"
            case .aiff: return "AIFF"
            case .mp3: return "MP3"
            case .aacLC: return "AAC"
            case .vorbis: return "Vorbis"
            case .opus: return "Opus"
            case .heAAC: return "HE-AAC"
            case .wma: return "WMA"
            case .ape: return "APE"
            case .dsd: return "DSD"
            case .unknown: break
            }
        }

        switch ext {
        case "flac": return "FLAC"
        case "alac": return "ALAC"
        case "m4a", "m4b", "mp4", "aac": return "AAC"
        case "wav", "wave": return "WAV"
        case "aif", "aiff", "aifc": return "AIFF"
        case "mp3": return "MP3"
        case "ogg", "oga": return "Vorbis"
        case "opus": return "Opus"
        case "wma": return "WMA"
        case "ape": return "APE"
        case "dsf", "dff": return "DSD"
        default:
            switch kind {
            case .music: return "Other"
            case .podcasts: return "Podcasts"
            case .audiobooks: return "Audiobooks"
            case .games: return "Games"
            case .settings: return "Settings"
            }
        }
    }

    /// Aggregate snapshot entries into flat format/kind rows plus Covers,
    /// largest first, with ties ordered by title.
    static func kindRows(
        entries: [DeviceEntry],
        coverBytes: UInt64,
        coverFileCount: Int,
        lyrics: [LyricsDeviceEntry] = []
    ) -> [LedgerRow] {
        struct Accumulator {
            var bytes: UInt64 = 0
            var fileCount: Int = 0
        }
        var totals: [String: Accumulator] = [:]

        for entry in entries {
            let title = formatTitle(for: entry.path, format: entry.format,
                                    kind: entry.kind)
            var accumulator = totals[title] ?? Accumulator()
            let sum = accumulator.bytes.addingReportingOverflow(entry.bytes)
            accumulator.bytes = sum.overflow ? UInt64.max : sum.partialValue
            accumulator.fileCount += 1
            totals[title] = accumulator
        }

        for lyric in lyrics {
            let title = formatTitle(for: lyric.path, kind: lyric.kind)
            var accumulator = totals[title] ?? Accumulator()
            let sum = accumulator.bytes.addingReportingOverflow(lyric.bytes)
            accumulator.bytes = sum.overflow ? UInt64.max : sum.partialValue
            accumulator.fileCount += 1
            totals[title] = accumulator
        }

        if coverBytes > 0 || coverFileCount > 0 {
            var accumulator = totals["Covers"] ?? Accumulator()
            let sum = accumulator.bytes.addingReportingOverflow(coverBytes)
            accumulator.bytes = sum.overflow ? UInt64.max : sum.partialValue
            accumulator.fileCount += coverFileCount
            totals["Covers"] = accumulator
        }

        return totals.map { title, accumulator in
            LedgerRow(id: title, title: title,
                      bytes: accumulator.bytes, fileCount: accumulator.fileCount)
        }
        .sorted {
            if $0.bytes != $1.bytes { return $0.bytes > $1.bytes }
            return $0.title < $1.title
        }
    }

    /// Project device space after the pending sync from `SyncPlan.fit` only.
    /// Unknown conversion sizes never become an invented estimate.
    static func pendingSyncProjection(for plan: SyncPlan?) -> SyncProjection {
        guard let plan else {
            return SyncProjection(
                headline: "No pending sync plan",
                detail: "Read the device to calculate the next sync.")
        }

        let known = "Writes \(byteCount(plan.requiredBytes))"
            + " · Frees \(byteCount(plan.freedBytes))"

        switch plan.fit {
        case .fits(let spareBytes):
            return SyncProjection(
                headline: "\(byteCount(spareBytes)) free after pending sync",
                detail: "\(known) · \(plan.pendingCount) pending")
        case .exceeds(let bytes):
            let over = plan.unknownSizes > 0
                ? "over by at least \(byteCount(bytes))"
                : "over by \(byteCount(bytes))"
            let unknown = plan.unknownSizes > 0
                ? " · \(plan.unknownSizes) conversion size(s) still unknown"
                : ""
            return SyncProjection(
                headline: "\(over) after pending sync",
                detail: "\(known)\(unknown)")
        case let .unknown(spareBytes, unknownSizes):
            return SyncProjection(
                headline: "unknown until conversion is measured",
                detail: "\(known) · \(byteCount(spareBytes)) spare after known sizes"
                    + " · \(unknownSizes) conversion size(s) unmeasured")
        }
    }
}
