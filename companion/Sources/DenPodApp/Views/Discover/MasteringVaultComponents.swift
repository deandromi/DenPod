// DenPod companion — Mastering Vault editor and A/B comparison pieces.

import Foundation
import SwiftUI
import DenPodCompanion

struct EditionDraft: Identifiable, Equatable {
    let id: UUID
    var trackHash: ContentHash?
    var label: String
    var yearText: String

    init(id: UUID = UUID(), trackHash: ContentHash? = nil,
         label: String = "", yearText: String = "") {
        self.id = id
        self.trackHash = trackHash
        self.label = label
        self.yearText = yearText
    }
}

struct EditionDraftRow: View {
    @Binding var draft: EditionDraft
    let orderedTracks: [DiscoverTrackInfo]
    let canRemove: Bool
    let onRemove: () -> Void

    var body: some View {
        HStack(alignment: .center, spacing: 10) {
            Picker("Library track", selection: $draft.trackHash) {
                Text("Choose a track")
                    .tag(Optional<ContentHash>.none)
                ForEach(orderedTracks, id: \.track.contentHash) { info in
                    Text(info.pickerLabel(includeDuration: true))
                        .tag(Optional(info.track.contentHash))
                }
            }
            .labelsHidden()
            .pickerStyle(.menu)
            .frame(maxWidth: 250, alignment: .leading)
            .accessibilityLabel("Library track")

            TextField("e.g. 2011 Remaster", text: $draft.label)
                .discoverInputField()
                .frame(maxWidth: 230)

            TextField("Year", text: $draft.yearText)
                .discoverInputField()
                .frame(width: 68)
                .accessibilityLabel("Edition year")

            DiscoverActionButton(title: "Remove", small: true, action: onRemove)
                .disabled(!canRemove)
                .accessibilityLabel("Remove edition")
        }
    }
}

extension VaultEdition {
    var pickerLabel: String {
        if let year { return "\(label) (\(year))" }
        return label
    }
}

// MARK: - Result + live A/B playback

struct AlignmentResultView: View {
    let result: AudioCraftAlignmentResult
    let accent: Color
    let referenceURL: URL?
    let candidateURL: URL?
    /// False while another Audio Craft room covers this one; audio stops.
    let isActive: Bool

    @State private var player = DiscoverAudioPlayer()
    /// M5: the slider's in-flight drag position. While dragging, the slider
    /// shows this value instead of the player's; the seek is committed only
    /// when the drag ends, so dragging never re-opens the file per pixel.
    @State private var scrubDragMS: Double?

    private var activeID: String {
        player.abActiveEditionID ?? result.referenceEdition.id
    }

    private var activeSideURL: URL? {
        activeID == result.referenceEdition.id ? referenceURL : candidateURL
    }

    private var activeEditionLabel: String {
        activeID == result.referenceEdition.id
            ? result.referenceEdition.label : result.candidateEdition.label
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text(result.method.plainTitle)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(accent)

            HStack(alignment: .top, spacing: 10) {
                DiscoverMetricBadge(label: "Timing shift", value: result.offsetLabel)
                DiscoverMetricBadge(label: "Loudness match", value: result.gainLabel)
                if let correlation = result.correlation {
                    DiscoverMetricBadge(
                        label: "Envelope match",
                        value: String(format: "%.0f%%",
                                      max(0, min(1, correlation)) * 100)
                    )
                }
            }

            HStack(alignment: .top, spacing: 18) {
                OffsetScaleView(offsetMS: result.offsetMS, accent: accent)
                    .frame(maxWidth: .infinity, alignment: .leading)
                LoudnessScaleView(gainDB: result.gainAdjustmentDB, accent: accent)
                    .frame(maxWidth: .infinity, alignment: .leading)
            }

            if let dynamicsText = dynamicsSummary {
                DiscoverMetaText(dynamicsText)
            }

            Text(result.detail)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            abPlaybackSection
        }
        .padding(14)
        .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 10))
        .overlay {
            RoundedRectangle(cornerRadius: 10)
                .stroke(DenPodTheme.hairline.opacity(0.55), lineWidth: 1)
        }
        .task(id: result) { configurePlayer() }
        .onChange(of: referenceURL) { _, _ in configurePlayer() }
        .onChange(of: candidateURL) { _, _ in configurePlayer() }
        .onDisappear { player.stop() }
        .onChange(of: isActive) { _, active in
            if !active { player.stop() }
        }
    }

    private func configurePlayer() {
        scrubDragMS = nil
        player.configureAB(
            reference: DiscoverABSide(url: referenceURL,
                                      edition: result.referenceEdition,
                                      durationMS: result.referenceDurationMS),
            candidate: DiscoverABSide(url: candidateURL,
                                      edition: result.candidateEdition,
                                      durationMS: result.candidateDurationMS),
            gainAdjustmentDB: result.gainAdjustmentDB)
    }

    private var abPlaybackSection: some View {
        VStack(alignment: .leading, spacing: 9) {
            Text("Live A/B Playback")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            DiscoverMetaText("Press Play to hear the active edition from the chosen moment. Switching A/B keeps the same musical moment, sample-aligned, with the loudness match applied live.")

            Picker("Active edition",
                   selection: Binding(
                    get: { activeID },
                    set: { player.switchABEdition(to: $0) }
                   )) {
                Text("A · \(result.referenceEdition.label)")
                    .tag(result.referenceEdition.id)
                Text("B · \(result.candidateEdition.label)")
                    .tag(result.candidateEdition.id)
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .frame(maxWidth: 460, alignment: .leading)
            .accessibilityLabel("Active edition for live A/B playback")

            Slider(value: Binding(
                get: { scrubDragMS ?? player.positionMS },
                set: { scrubDragMS = $0 }
            ), in: 0...Double(max(1_000, previewDurationMS(for: activeID))),
            onEditingChanged: { editing in
                if !editing, let dragMS = scrubDragMS {
                    scrubDragMS = nil
                    player.seekAB(toMS: dragMS)
                }
            })
                .frame(maxWidth: 460)
                .accessibilityLabel("A/B playback position")

            HStack(spacing: 10) {
                DiscoverActionButton(
                    title: player.isPaused ? "Resume" : "Play",
                    systemImage: "play",
                    action: {
                        if player.isPaused { player.resume() } else { player.playAB() }
                    }
                )
                .disabled(player.isPlaying || activeSideURL == nil)

                DiscoverActionButton(title: "Pause", systemImage: "pause",
                                     action: { player.pause() })
                    .disabled(!player.isPlaying)

                DiscoverActionButton(title: "Stop", systemImage: "stop",
                                     action: { player.stop() })
                    .disabled(!player.isPlaying && !player.isPaused)
            }

            if activeSideURL == nil {
                DiscoverStatusNote(message: "No local audio file on disk for “\(activeEditionLabel)” — live playback needs the file itself. The position mapping below still works.")
            }

            HStack(alignment: .top, spacing: 28) {
                positionReadout(
                    label: "A · \(result.referenceEdition.label)",
                    milliseconds: referencePreviewPosition
                )
                positionReadout(
                    label: "B · \(result.candidateEdition.label)",
                    milliseconds: candidatePreviewPosition
                )
            }

            if player.isPlaying || player.isPaused {
                let linear = DiscoverAudioDSP.linearGain(forGainDB: player.activeGainDB)
                DiscoverMetaText(
                    "Playing \(activeID == result.referenceEdition.id ? "A" : "B") · gain \(AudioCraftFormat.signedDecibels(player.activeGainDB)) (×\(String(format: "%.2f", linear))) · \(AudioCraftFormat.preciseClock(milliseconds: UInt64(max(0, player.positionMS))))"
                )
            }

            DiscoverMetaText(mappingDescription)
            DiscoverStatusNote(message: player.lastError)
        }
    }

    private var dynamicsSummary: String? {
        guard let referenceDynamics = result.referenceDynamics,
              let candidateDynamics = result.candidateDynamics else {
            return nil
        }
        var text = "Dynamics A \(referenceDynamics) · B \(candidateDynamics)"
        if let referenceEnergy = result.referenceEnergy,
           let candidateEnergy = result.candidateEnergy {
            text += " · Energy A \(referenceEnergy) · B \(candidateEnergy)"
        }
        return text
    }

    private func positionReadout(label: String, milliseconds: UInt32) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .lineLimit(1)
            Text(AudioCraftFormat.preciseClock(milliseconds: UInt64(milliseconds)))
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .monospacedDigit()
        }
    }

    private func previewDurationMS(for editionID: String) -> UInt32 {
        if editionID == result.referenceEdition.id, result.referenceDurationMS > 0 {
            return result.referenceDurationMS
        }
        if editionID == result.candidateEdition.id, result.candidateDurationMS > 0 {
            return result.candidateDurationMS
        }
        return 300_000
    }

    private var clampedPositionMS: UInt32 {
        let rounded = max(0, player.positionMS.rounded())
        let bounded = min(Double(UInt32.max), rounded)
        return UInt32(clamping: Int(bounded))
    }

    private var referencePreviewPosition: UInt32 {
        let activePosition = clampedPositionMS
        if activeID == result.referenceEdition.id {
            return activePosition
        }
        return MasteringVault.mappedPositionMS(
            fromPositionMS: activePosition,
            fromEdition: result.candidateEdition,
            toEdition: result.referenceEdition
        )
    }

    private var candidatePreviewPosition: UInt32 {
        let activePosition = clampedPositionMS
        if activeID == result.candidateEdition.id {
            return activePosition
        }
        return MasteringVault.mappedPositionMS(
            fromPositionMS: activePosition,
            fromEdition: result.referenceEdition,
            toEdition: result.candidateEdition
        )
    }

    private var mappingDescription: String {
        let activePosition = clampedPositionMS
        if activeID == result.referenceEdition.id {
            let mapped = candidatePreviewPosition
            return "A \(AudioCraftFormat.preciseClock(milliseconds: UInt64(activePosition))) → B \(AudioCraftFormat.preciseClock(milliseconds: UInt64(mapped))) (\(result.offsetLabel))"
        }
        let mapped = referencePreviewPosition
        return "B \(AudioCraftFormat.preciseClock(milliseconds: UInt64(activePosition))) → A \(AudioCraftFormat.preciseClock(milliseconds: UInt64(mapped))) (\(AudioCraftFormat.signedMilliseconds(-result.offsetMS)))"
    }
}

// MARK: - Loudness and offset visualization

struct OffsetScaleView: View {
    let offsetMS: Int32
    let accent: Color

    private var markerFraction: CGFloat {
        let magnitude = max(500.0, Double(abs(Int(offsetMS))) * 1.5)
        let raw = 0.5 + Double(offsetMS) / (2.0 * magnitude)
        return CGFloat(min(0.95, max(0.05, raw)))
    }

    private var summary: String {
        if offsetMS == 0 { return "B begins with A" }
        if offsetMS > 0 { return "B begins \(offsetMS) ms after A" }
        return "B begins \(abs(Int(offsetMS))) ms before A"
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 5) {
            Text("Timing offset")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            GeometryReader { proxy in
                let width = proxy.size.width
                let markerX = width * markerFraction
                ZStack(alignment: .leading) {
                    Capsule()
                        .fill(DenPodTheme.hairline.opacity(0.45))
                        .frame(width: width, height: 4)
                    Rectangle()
                        .fill(DenPodTheme.hairline)
                        .frame(width: 1, height: 13)
                        .offset(x: width / 2 - 0.5)
                    Circle()
                        .fill(accent)
                        .frame(width: 10, height: 10)
                        .offset(x: markerX - 5)
                }
                .frame(width: width, height: proxy.size.height, alignment: .leading)
            }
            .frame(height: 18)

            HStack {
                Text("Earlier")
                Spacer()
                Text("Later")
            }
            .font(DenPodTheme.metaFont)
            .foregroundStyle(DenPodTheme.muted)

            Text(summary)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .monospacedDigit()
        }
    }
}

struct LoudnessScaleView: View {
    let gainDB: Double
    let accent: Color

    private var clampedGain: Double {
        max(-MasteringVault.gainClampDB, min(MasteringVault.gainClampDB, gainDB))
    }

    private var summary: String {
        if abs(gainDB) < 0.005 { return "Both editions already match in level" }
        let amount = String(format: "%.2f dB", abs(gainDB))
        return gainDB > 0
            ? "B is raised \(amount) to match A"
            : "B is lowered \(amount) to match A"
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 5) {
            Text("Loudness match")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            GeometryReader { proxy in
                let width = proxy.size.width
                let middle = width / 2
                let fraction = CGFloat(0.5 + clampedGain / (2 * MasteringVault.gainClampDB))
                let markerX = width * fraction
                ZStack(alignment: .leading) {
                    Capsule()
                        .fill(DenPodTheme.hairline.opacity(0.45))
                        .frame(width: width, height: 4)
                    Rectangle()
                        .fill(accent.opacity(0.55))
                        .frame(width: max(1, abs(markerX - middle)), height: 4)
                        .offset(x: min(middle, markerX))
                    Rectangle()
                        .fill(DenPodTheme.hairline)
                        .frame(width: 1, height: 13)
                        .offset(x: middle - 0.5)
                    Circle()
                        .fill(accent)
                        .frame(width: 10, height: 10)
                        .offset(x: markerX - 5)
                }
                .frame(width: width, height: proxy.size.height, alignment: .leading)
            }
            .frame(height: 18)

            HStack {
                Text("−\(Int(MasteringVault.gainClampDB)) dB")
                Spacer()
                Text("+\(Int(MasteringVault.gainClampDB)) dB")
            }
            .font(DenPodTheme.metaFont)
            .foregroundStyle(DenPodTheme.muted)

            Text(summary)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .monospacedDigit()
        }
    }
}
