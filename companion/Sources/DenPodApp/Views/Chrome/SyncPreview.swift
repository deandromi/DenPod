// DenPod companion — calm museum-style sync preview popover.
//
// The sync itself stays one click. This popover is inspection only: it shows
// what the current plan already knows, including honest "unknown until
// conversion is measured" space and every lyrics/refusal warning.

import SwiftUI
import DenPodCompanion

struct SyncPreviewPopover: View {
    let preview: SyncPreview

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Sync Preview")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            actionsSection
            hairline
            spaceSection
            hairline
            detailsSection

            if !preview.refusals.isEmpty {
                hairline
                refusalSection
            }
            if !preview.lyricsWarnings.isEmpty {
                hairline
                lyricsWarningSection
            }
        }
        .padding(16)
        .frame(width: 330, alignment: .leading)
        .background(DenPodTheme.canvas)
        .foregroundStyle(DenPodTheme.ink)
    }

    private var hairline: some View {
        Rectangle()
            .fill(DenPodTheme.hairline)
            .frame(height: 1)
    }

    private var actionsSection: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text(summaryLine)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
            if preview.pendingCount == 0 {
                Text("Nothing in the transfer plan.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        }
    }

    private var summaryLine: String {
        var parts = [
            "Copy \(preview.copyCount)",
            "Reduce \(preview.reduceCount)",
            "Convert \(preview.convertCount)",
            "Remove \(preview.removeCount)",
        ]
        if preview.renameCount > 0 {
            parts.append("Rename \(preview.renameCount)")
        }
        return parts.joined(separator: " · ")
    }

    private var spaceSection: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Write \(preview.writeBytesDescription) · Freed \(preview.freedBytesDescription)")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
            Text("Spare: \(preview.spareDescription)")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(preview.fitIsUnknown
                                 ? DenPodTheme.muted : DenPodTheme.ink)
            if preview.unknownSizes > 0 {
                Text("\(preview.unknownSizes) converted size\(preview.unknownSizes == 1 ? "" : "s") not yet measured.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        }
    }

    private var detailsSection: some View {
        VStack(alignment: .leading, spacing: 5) {
            detailRow(
                title: "Settings & playlists",
                value: preview.settingsAndPlaylistsPending ? "Changes pending" : "Clean")
            detailRow(
                title: "Lyrics",
                value: "Prepared for \(preview.lyricsPreparedTrackCount) track"
                    + (preview.lyricsPreparedTrackCount == 1 ? "" : "s")
                    + " · \(preview.lyricsSupplyCount) suppl"
                    + (preview.lyricsSupplyCount == 1 ? "y" : "ies"))
            detailRow(
                title: "Sonic DNA",
                value: "\(preview.sonicDNAProfileCount) cached profile"
                    + (preview.sonicDNAProfileCount == 1 ? "" : "s"))
            detailRow(
                title: "Mood Compass",
                value: "\(preview.moodCompassEntryCount) entr"
                    + (preview.moodCompassEntryCount == 1 ? "y" : "ies"))
            detailRow(
                title: "Personal liner notes",
                value: "\(preview.personalLinerNoteCount) note"
                    + (preview.personalLinerNoteCount == 1 ? "" : "s"))
        }
    }

    private func detailRow(title: String, value: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 8) {
            Text(title)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            Spacer(minLength: 8)
            Text(value)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.ink)
                .multilineTextAlignment(.trailing)
        }
    }

    private var refusalSection: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Not planned (\(preview.refusals.count))")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.roomEmpty)
            ForEach(Array(preview.refusals.enumerated()), id: \.offset) { _, refusal in
                Text(refusal.summary)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private var lyricsWarningSection: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Lyrics adjustments (\(preview.lyricsWarnings.count))")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.roomEmpty)
            ForEach(Array(preview.lyricsWarnings.enumerated()), id: \.offset) { _, record in
                Text("\(record.lyricsPath) — \(record.warning.summary)")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }
}
