// DenPod companion — Audio Craft: Mastering Vault (#9) and Intelligent Transitions (#8).
//
// Two quiet workshop rooms behind one segmented picker. The Mastering Vault
// keeps alternate masterings of one recording together and can align their
// envelopes and match their loudness when a person asks. Intelligent
// Transitions plans the joins between an ordered sequence of tracks. Nothing
// here analyses audio on view open: reading tags and cached Sonic DNA is safe,
// while edge analysis, envelope reading and transitioning stay behind an
// explicit button (§7.4).

import Accelerate
import AppKit
import AVFoundation
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

// MARK: - Sub-modes

enum AudioCraftMode: String, CaseIterable, Identifiable, Sendable {
    case masteringVault
    case transitions

    var id: String { rawValue }

    var title: String {
        switch self {
        case .masteringVault: return "Mastering Vault"
        case .transitions: return "Transitions"
        }
    }
}

extension TransitionStyle {
    var audioCraftBadgeName: String {
        switch self {
        case .gaplessPreserve: return "Gapless"
        case .trimSilence: return "Trim Silence"
        case .softCrossfade: return "Soft Crossfade"
        case .beatMatchedCrossfade: return "Beat-Matched Crossfade"
        }
    }
}

// MARK: - Shared formatting and pure planning helpers

enum AudioCraftFormat {
    static func signedMilliseconds(_ milliseconds: Int32) -> String {
        let value = Int(milliseconds)
        if value == 0 { return "0 ms" }
        return String(format: "%+d ms", value)
    }

    static func signedDecibels(_ decibels: Double) -> String {
        let safe = decibels.isFinite ? decibels : 0
        let normalized = abs(safe) < 0.005 ? 0 : safe
        return String(format: "%+.2f dB", normalized)
    }

    static func seconds(_ milliseconds: UInt32) -> String {
        String(format: "%.3f s", Double(milliseconds) / 1000.0)
    }

    /// Exact overlap, boundary gap and trims for a planned cue, in seconds.
    static func transitionTimingSummary(for cue: TransitionCue) -> String {
        let overlap = String(format: "%.3f s", Double(cue.crossfadeMS) / 1000.0)
        let gap = String(format: "%.3f s", 0.0)
        return "Overlap \(overlap) · Gap \(gap) · Trim \(seconds(cue.outroTrimMS)) tail / \(seconds(cue.introTrimMS)) head"
    }

    static func preciseClock(milliseconds: UInt64) -> String {
        let total = Int(milliseconds)
        let hours = total / 3_600_000
        let minutes = (total % 3_600_000) / 60_000
        let secs = (total % 60_000) / 1000
        let millis = total % 1000
        if hours > 0 {
            return String(format: "%d:%02d:%02d.%03d", hours, minutes, secs, millis)
        }
        return String(format: "%d:%02d.%03d", minutes, secs, millis)
    }

    /// Inverse of `SonicDNA`'s energy byte: -60 dBFS maps to 0, 0 dBFS to 255.
    static func estimatedRMS(energyByte: UInt8) -> Double {
        let fraction = Double(energyByte) / 255.0
        return pow(10.0, 3.0 * (fraction - 1.0))
    }

    static func styleExplanation(for cue: TransitionCue,
                                 from: TrackEdgeProfile,
                                 to: TrackEdgeProfile) -> String {
        switch cue.style {
        case .gaplessPreserve:
            return "Both edges are active with near-zero silence, so the tracks join cleanly with no fade, overlap or gap."
        case .trimSilence:
            return "Long dead air at the boundary is trimmed before the join — \(from.trailingSilenceMS) ms from the outgoing tail and \(to.leadingSilenceMS) ms from the incoming head."
        case .beatMatchedCrossfade:
            return "Both edges carry a strong pulse and the tempos (\(from.bpm) and \(to.bpm) BPM) are within 6%, so the crossfade locks to the beat."
        case .softCrossfade:
            return "A gentle fade-out tail and intro overlap use an equal-power soft crossfade to keep the join continuous."
        }
    }

    static func exportDocument(for transitions: [AudioCraftPlannedTransition])
        -> AudioCraftCueSummaryDocument {
        let cues = transitions.map { transition -> AudioCraftCueSummary in
            let cue = transition.cue
            return AudioCraftCueSummary(
                index: transition.id + 1,
                fromTitle: transition.fromTitle,
                toTitle: transition.toTitle,
                style: cue.style.rawValue,
                styleName: cue.style.audioCraftBadgeName,
                reason: cue.reason,
                explanation: styleExplanation(for: cue,
                                             from: transition.fromProfile,
                                             to: transition.toProfile),
                overlapSeconds: Double(cue.crossfadeMS) / 1000.0,
                gapSeconds: 0,
                outroTrimSeconds: Double(cue.outroTrimMS) / 1000.0,
                introTrimSeconds: Double(cue.introTrimMS) / 1000.0,
                fromBPM: transition.fromProfile.bpm,
                toBPM: transition.toProfile.bpm,
                fromEdgeSource: transition.fromSource.title,
                toEdgeSource: transition.toSource.title
            )
        }
        return AudioCraftCueSummaryDocument(
            cueCount: cues.count,
            totalOverlapSeconds: cues.reduce(0) { $0 + $1.overlapSeconds },
            cues: cues
        )
    }

    static func exportJSONData(for transitions: [AudioCraftPlannedTransition]) throws -> Data {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        return try encoder.encode(exportDocument(for: transitions))
    }
}

// MARK: - Export types

struct AudioCraftCueSummary: Codable, Equatable, Sendable {
    let index: Int
    let fromTitle: String
    let toTitle: String
    let style: String
    let styleName: String
    let reason: String
    let explanation: String
    let overlapSeconds: Double
    let gapSeconds: Double
    let outroTrimSeconds: Double
    let introTrimSeconds: Double
    let fromBPM: UInt8
    let toBPM: UInt8
    let fromEdgeSource: String
    let toEdgeSource: String
}

struct AudioCraftCueSummaryDocument: Codable, Equatable, Sendable {
    let cueCount: Int
    let totalOverlapSeconds: Double
    let cues: [AudioCraftCueSummary]
}

enum AudioCraftEdgeSource: String, Equatable, Sendable {
    case localAudio
    case cachedDNA
    case metadata

    var title: String {
        switch self {
        case .localAudio: return "Local audio"
        case .cachedDNA: return "Cached Sonic DNA"
        case .metadata: return "Metadata only"
        }
    }
}

struct AudioCraftPlannedTransition: Identifiable, Equatable, Sendable {
    let id: Int
    let cue: TransitionCue
    let fromTitle: String
    let toTitle: String
    let fromProfile: TrackEdgeProfile
    let toProfile: TrackEdgeProfile
    let fromSource: AudioCraftEdgeSource
    let toSource: AudioCraftEdgeSource
}

// MARK: - Local audio envelope reading

struct AudioCraftEnvelope: Equatable, Sendable {
    let envelope: [Float]
    let rms: Double
    let durationMS: UInt32
}

struct AudioCraftLocalAlignment: Sendable {
    let offsetMS: Int32
    let correlation: Double
    let gainAdjustmentDB: Double
    let referenceDurationMS: UInt32
    let candidateDurationMS: UInt32
}

enum AudioCraftEnvelopeReader {
    static let defaultHopMS = 50

    /// Read a local audio file once into RMS envelope steps plus its overall
    /// RMS, using vDSP for every sum of squares.
    static func read(url: URL, hopMS: Int = defaultHopMS) throws -> AudioCraftEnvelope {
        let file = try AVAudioFile(forReading: url,
                                   commonFormat: .pcmFormatFloat32,
                                   interleaved: false)
        let format = file.processingFormat
        let sampleRate = format.sampleRate
        let channels = Int(format.channelCount)
        let length = file.length
        guard length > 0, channels > 0, sampleRate > 0,
              let buffer = AVAudioPCMBuffer(pcmFormat: format,
                                            frameCapacity: 32_768) else {
            throw CocoaError(.fileReadCorruptFile)
        }

        let safeHopMS = max(1, hopMS)
        let hopFrames = max(1, Int((sampleRate * Double(safeHopMS) / 1000.0).rounded()))
        var envelope: [Float] = []
        envelope.reserveCapacity(Int(length / Int64(hopFrames)) + 1)
        var hopSum = 0.0
        var hopSamples = 0
        var hopFilled = 0
        var totalSum = 0.0
        var totalSamples: Int64 = 0
        var remaining = length

        while remaining > 0 {
            let want = AVAudioFrameCount(min(Int64(buffer.frameCapacity), remaining))
            try file.read(into: buffer, frameCount: want)
            let frames = Int(buffer.frameLength)
            if frames == 0 { break }
            guard let data = buffer.floatChannelData else {
                throw CocoaError(.fileReadCorruptFile)
            }
            var offset = 0
            while offset < frames {
                let take = min(frames - offset, hopFrames - hopFilled)
                guard take > 0 else { break }
                var chunkSum = 0.0
                for channel in 0..<channels {
                    var value: Float = 0
                    vDSP_svesq(data[channel].advanced(by: offset), 1, &value,
                               vDSP_Length(take))
                    guard value.isFinite else {
                        throw CocoaError(.fileReadCorruptFile)
                    }
                    chunkSum += Double(value)
                }
                hopSum += chunkSum
                totalSum += chunkSum
                hopSamples += take * channels
                totalSamples += Int64(take * channels)
                hopFilled += take
                offset += take
                if hopFilled == hopFrames {
                    let rms = hopSamples > 0
                        ? (hopSum / Double(hopSamples)).squareRoot() : 0
                    envelope.append(Float(rms))
                    hopSum = 0
                    hopSamples = 0
                    hopFilled = 0
                }
            }
            remaining -= Int64(frames)
        }

        if hopFilled > 0, hopSamples > 0 {
            let rms = (hopSum / Double(hopSamples)).squareRoot()
            envelope.append(Float(rms))
        }
        let overall = totalSamples > 0
            ? (totalSum / Double(totalSamples)).squareRoot() : 0
        guard overall.isFinite else { throw CocoaError(.fileReadCorruptFile) }
        let durationMS = UInt32(clamping: Int(
            (Double(length) / sampleRate * 1000.0).rounded()))
        return AudioCraftEnvelope(envelope: envelope,
                                  rms: overall,
                                  durationMS: durationMS)
    }
}

// MARK: - Mastering Vault alignment result

enum AudioCraftAlignmentMethod: String, Equatable, Sendable {
    case localAudio
    case sonicDNA
    case vaultRecords

    var title: String {
        switch self {
        case .localAudio: return "Local audio · envelope alignment"
        case .sonicDNA: return "Sonic DNA · energy & dynamics"
        case .vaultRecords: return "Vault records · saved metadata"
        }
    }
}

struct AudioCraftAlignmentResult: Equatable, Sendable {
    let method: AudioCraftAlignmentMethod
    let offsetMS: Int32
    let correlation: Double?
    let gainAdjustmentDB: Double
    /// Effective editions for `MasteringVault.mappedPositionMS`: the reference
    /// sits at 0 ms and the candidate at `offsetMS`.
    let referenceEdition: VaultEdition
    let candidateEdition: VaultEdition
    let referenceDynamics: UInt8?
    let candidateDynamics: UInt8?
    let referenceEnergy: UInt8?
    let candidateEnergy: UInt8?
    let referenceDurationMS: UInt32
    let candidateDurationMS: UInt32
    let detail: String

    var offsetLabel: String { AudioCraftFormat.signedMilliseconds(offsetMS) }
    var gainLabel: String { AudioCraftFormat.signedDecibels(gainAdjustmentDB) }

    static func make(method: AudioCraftAlignmentMethod,
                     reference: VaultEdition,
                     candidate: VaultEdition,
                     offsetMS: Int32,
                     correlation: Double?,
                     gainAdjustmentDB: Double,
                     referenceDynamics: UInt8?,
                     candidateDynamics: UInt8?,
                     referenceEnergy: UInt8?,
                     candidateEnergy: UInt8?,
                     referenceDurationMS: UInt32,
                     candidateDurationMS: UInt32,
                     detail: String) -> AudioCraftAlignmentResult {
        let normalizedReference = VaultEdition(
            id: reference.id,
            label: reference.label,
            year: reference.year,
            contentHashHex: reference.contentHashHex,
            timeOffsetMS: 0,
            gainAdjustmentDB: 0,
            dynamicsScore: reference.dynamicsScore
        )
        let normalizedCandidate = VaultEdition(
            id: candidate.id,
            label: candidate.label,
            year: candidate.year,
            contentHashHex: candidate.contentHashHex,
            timeOffsetMS: offsetMS,
            gainAdjustmentDB: gainAdjustmentDB,
            dynamicsScore: candidate.dynamicsScore
        )
        return AudioCraftAlignmentResult(
            method: method,
            offsetMS: offsetMS,
            correlation: correlation,
            gainAdjustmentDB: gainAdjustmentDB,
            referenceEdition: normalizedReference,
            candidateEdition: normalizedCandidate,
            referenceDynamics: referenceDynamics,
            candidateDynamics: candidateDynamics,
            referenceEnergy: referenceEnergy,
            candidateEnergy: candidateEnergy,
            referenceDurationMS: referenceDurationMS,
            candidateDurationMS: candidateDurationMS,
            detail: detail
        )
    }
}

// MARK: - Audio Craft root

public struct AudioCraftView: View {
    @Environment(CompanionStore.self) private var store

    private let vaultStore: MasteringVaultStore
    @State private var mode: AudioCraftMode = .masteringVault
    @State private var infos: [ContentHash: DiscoverTrackInfo] = [:]
    @State private var profiles: [ContentHash: SonicDNA] = [:]

    public init(vaultStore: MasteringVaultStore = MasteringVaultStore()) {
        self.vaultStore = vaultStore
    }

    public var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            modePicker

            ZStack(alignment: .topLeading) {
                MasteringVaultStudioView(vaultStore: vaultStore,
                                         infos: infos,
                                         profiles: profiles)
                    .opacity(mode == .masteringVault ? 1 : 0)
                    .allowsHitTesting(mode == .masteringVault)
                    .accessibilityHidden(mode != .masteringVault)

                TransitionsStudioView(infos: infos, profiles: profiles)
                    .opacity(mode == .transitions ? 1 : 0)
                    .allowsHitTesting(mode == .transitions)
                    .accessibilityHidden(mode != .transitions)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .background(DenPodTheme.canvas)
        .task(id: store.libraryTracks) {
            let tracks = store.libraryTracks
            let root = store.monitor.connectedDevice?.mountURL
            let loaded = await DiscoverLibrary.loadInfos(for: tracks, deviceRoot: root)
            guard !Task.isCancelled else { return }
            infos = loaded

            let cached = await DiscoverLibrary.cachedProfiles(for: tracks, store: store)
            guard !Task.isCancelled else { return }
            profiles = cached
        }
    }

    private var modePicker: some View {
        Picker("Audio Craft mode", selection: $mode) {
            ForEach(AudioCraftMode.allCases) { item in
                Text(item.title).tag(item)
            }
        }
        .pickerStyle(.segmented)
        .labelsHidden()
        .accessibilityLabel("Audio Craft mode")
        .frame(maxWidth: 360, alignment: .leading)
        .padding(.horizontal, 28)
        .padding(.top, 10)
        .padding(.bottom, 10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(DenPodTheme.canvas)
        .denPodBlockHairline()
    }
}

// MARK: - Mastering Vault

private struct EditionDraft: Identifiable, Equatable {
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

private struct EditionDraftRow: View {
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
                    Text(trackLabel(info))
                        .tag(Optional(info.track.contentHash))
                }
            }
            .labelsHidden()
            .pickerStyle(.menu)
            .frame(maxWidth: 240, alignment: .leading)

            TextField("e.g. 2011 Remaster", text: $draft.label)
                .discoverInputField()
                .frame(maxWidth: 230)

            TextField("Year", text: $draft.yearText)
                .discoverInputField()
                .frame(width: 68)
                .accessibilityLabel("Edition year")

            Button {
                onRemove()
            } label: {
                Text("Remove")
                    .font(DenPodTheme.infoFont)
            }
            .buttonStyle(.glass)
            .controlSize(.small)
            .disabled(!canRemove)
            .accessibilityLabel("Remove edition")
        }
    }

    private func trackLabel(_ info: DiscoverTrackInfo) -> String {
        let artist = info.artist.trimmingCharacters(in: .whitespacesAndNewlines)
        let duration = info.durationMS > 0 ? " · \(info.durationLabel)" : ""
        return artist.isEmpty
            ? "\(info.displayTitle)\(duration)"
            : "\(info.displayTitle) — \(artist)\(duration)"
    }
}

private struct MasteringVaultStudioView: View {
    @Environment(CompanionStore.self) private var store

    let vaultStore: MasteringVaultStore
    let infos: [ContentHash: DiscoverTrackInfo]
    let profiles: [ContentHash: SonicDNA]

    @State private var groups: [VaultTrackGroup] = []
    @State private var selectedGroupID: String?

    @State private var baseTrackHash: ContentHash?
    @State private var draftTitle = ""
    @State private var draftArtist = ""
    @State private var draftAlbum = ""
    @State private var draftEditions: [EditionDraft] = [
        EditionDraft(label: "Reference Edition"),
        EditionDraft(label: "Alternate Edition")
    ]
    @State private var vaultMessage: String?

    @State private var referenceEditionID: String?
    @State private var candidateEditionID: String?
    @State private var alignment: AudioCraftAlignmentResult?
    @State private var isAligning = false
    @State private var alignmentMessage: String?
    @State private var previewActiveEditionID: String?
    @State private var previewPositionMS: Double = 0

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                intro
                createSection
                savedGroupsSection
                if let group = selectedGroup {
                    selectedGroupSection(group)
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .task {
            reloadGroups()
            ensureDraftDefaults()
        }
        .onChange(of: store.libraryTracks) { _, _ in
            ensureDraftDefaults()
        }
        .onChange(of: selectedGroupID) { _, _ in
            resetEditionSelectionForGroup()
        }
    }

    // MARK: Sections

    private var intro: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Mastering Vault")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Keep different masterings of one recording together. Align two editions from local audio, match their loudness, and audition a mapped playback position that stays on the same musical moment when you switch editions.")
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.top, 18)
        .padding(.bottom, 14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var orderedTracks: [DiscoverTrackInfo] {
        DiscoverLibrary.orderedTracks(store.libraryTracks, infos: infos)
    }

    private var selectedGroup: VaultTrackGroup? {
        guard let selectedGroupID else { return nil }
        return groups.first { $0.id == selectedGroupID }
    }

    private var referenceEdition: VaultEdition? {
        guard let referenceEditionID else { return nil }
        return selectedGroup?.editions.first { $0.id == referenceEditionID }
    }

    private var candidateEdition: VaultEdition? {
        guard let candidateEditionID else { return nil }
        return selectedGroup?.editions.first { $0.id == candidateEditionID }
    }

    private var trackByHashHex: [String: Track] {
        var map: [String: Track] = [:]
        for track in store.libraryTracks {
            map[track.contentHash.hex] = track
        }
        return map
    }

    private var canSaveDraft: Bool {
        guard !draftTitle.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
            return false
        }
        guard draftEditions.count >= 2 else { return false }
        for draft in draftEditions {
            guard draft.trackHash != nil else { return false }
            guard !draft.label.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
                return false
            }
            let year = draft.yearText.trimmingCharacters(in: .whitespacesAndNewlines)
            if !year.isEmpty && Int(year) == nil { return false }
        }
        return true
    }

    private var createSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("New Edition Group")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            if orderedTracks.isEmpty {
                Text("Add music to your library to build an edition group from its tracks.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Start from a library track")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    Picker("Base library track", selection: $baseTrackHash) {
                        Text("Choose a track")
                            .tag(Optional<ContentHash>.none)
                        ForEach(orderedTracks, id: \.track.contentHash) { info in
                            Text(trackLabel(info))
                                .tag(Optional(info.track.contentHash))
                        }
                    }
                    .labelsHidden()
                    .pickerStyle(.menu)
                    .frame(maxWidth: 460, alignment: .leading)
                }
                .onChange(of: baseTrackHash) { _, newValue in
                    fillDraftFromBaseTrack(newValue)
                }

                HStack(alignment: .top, spacing: 12) {
                    labeledField("Canonical title", text: $draftTitle, width: 250)
                    labeledField("Artist", text: $draftArtist, width: 190)
                    labeledField("Album", text: $draftAlbum, width: 190)
                }

                HStack(alignment: .firstTextBaseline) {
                    Text("Editions")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    Spacer(minLength: 12)
                    Text(DiscoverFormat.countText(draftEditions.count, singular: "edition"))
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }

                Text("Label each edition for what it is — for example 1982 Original LP, 2011 Remaster or 2023 Japanese SHM.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)

                ForEach(draftEditions) { draft in
                    EditionDraftRow(
                        draft: bindingForDraft(draft.id),
                        orderedTracks: orderedTracks,
                        canRemove: draftEditions.count > 2,
                        onRemove: { removeDraftEdition(id: draft.id) }
                    )
                }

                HStack(spacing: 10) {
                    Button {
                        addDraftEdition()
                    } label: {
                        Text("Add Edition")
                            .font(DenPodTheme.infoFont)
                    }
                    .buttonStyle(.glass)

                    Button {
                        saveGroup()
                    } label: {
                        Text("Save Edition Group")
                            .font(DenPodTheme.infoFont)
                    }
                    .buttonStyle(.glass)
                    .disabled(!canSaveDraft)
                }
            }

            if let vaultMessage {
                Text(vaultMessage)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var savedGroupsSection: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .firstTextBaseline) {
                Text("Saved Edition Groups")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                Spacer(minLength: 12)
                Text(DiscoverFormat.countText(groups.count, singular: "group"))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            if groups.isEmpty {
                Text("No edition groups yet. Group two or more masterings above to keep them side by side.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            } else {
                ForEach(groups) { group in
                    groupRow(group)
                }
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func groupRow(_ group: VaultTrackGroup) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Button {
                selectedGroupID = group.id
            } label: {
                VStack(alignment: .leading, spacing: 2) {
                    Text(group.canonicalTitle)
                        .font(DenPodTheme.nameFont)
                        .lineLimit(1)
                    Text(groupSubtitle(group))
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .buttonStyle(.plain)
            .denPodSelectionMark(isSelected: selectedGroupID == group.id,
                                 accent: store.accent.color)

            Button {
                deleteGroup(group)
            } label: {
                Text("Delete")
                    .font(DenPodTheme.infoFont)
            }
            .buttonStyle(.glass)
            .controlSize(.small)
        }
        .padding(.vertical, 6)
    }

    private func groupSubtitle(_ group: VaultTrackGroup) -> String {
        var parts: [String] = []
        let artist = group.artist.trimmingCharacters(in: .whitespacesAndNewlines)
        let album = group.album.trimmingCharacters(in: .whitespacesAndNewlines)
        if !artist.isEmpty { parts.append(artist) }
        if !album.isEmpty { parts.append(album) }
        parts.append(DiscoverFormat.countText(group.editions.count, singular: "edition"))
        return parts.joined(separator: " · ")
    }

    private func selectedGroupSection(_ group: VaultTrackGroup) -> some View {
        VStack(alignment: .leading, spacing: 16) {
            VStack(alignment: .leading, spacing: 4) {
                Text(group.canonicalTitle)
                    .font(DenPodTheme.headingFont)
                    .foregroundStyle(DenPodTheme.ink)
                Text(groupSubtitle(group))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            VStack(alignment: .leading, spacing: 8) {
                Text("Editions")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                ForEach(group.editions) { edition in
                    editionRow(edition)
                }
            }

            VStack(alignment: .leading, spacing: 12) {
                Text("Align & Match Loudness")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)

                Text("Choose a reference and candidate edition, then press Align & Match Loudness. Local files are read only when you press the button; cached Sonic DNA or saved edition facts are used when audio is not reachable.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)

                if group.editions.count < 2 {
                    Text("Add at least two editions to align a pair.")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                } else {
                    HStack(alignment: .top, spacing: 16) {
                        VStack(alignment: .leading, spacing: 4) {
                            Text("Reference edition")
                                .font(DenPodTheme.metaFont)
                                .foregroundStyle(DenPodTheme.muted)
                            Picker("Reference edition",
                                   selection: referenceBinding(group)) {
                                ForEach(group.editions) { edition in
                                    Text(editionPickerLabel(edition))
                                        .tag(Optional(edition.id))
                                }
                            }
                            .labelsHidden()
                            .pickerStyle(.menu)
                            .frame(maxWidth: 300, alignment: .leading)
                        }

                        VStack(alignment: .leading, spacing: 4) {
                            Text("Candidate edition")
                                .font(DenPodTheme.metaFont)
                                .foregroundStyle(DenPodTheme.muted)
                            Picker("Candidate edition",
                                   selection: candidateBinding(group)) {
                                ForEach(group.editions.filter { $0.id != referenceEditionID }) { edition in
                                    Text(editionPickerLabel(edition))
                                        .tag(Optional(edition.id))
                                }
                            }
                            .labelsHidden()
                            .pickerStyle(.menu)
                            .frame(maxWidth: 300, alignment: .leading)
                        }
                    }

                    HStack(spacing: 10) {
                        Button {
                            runAlignment()
                        } label: {
                            HStack(spacing: 6) {
                                if isAligning {
                                    ProgressView().controlSize(.small)
                                }
                                Text(isAligning ? "Aligning…" : "Align & Match Loudness")
                                    .font(DenPodTheme.infoFont)
                            }
                        }
                        .buttonStyle(.glass)
                        .disabled(candidateEdition == nil || isAligning)
                    }

                    if let alignmentMessage {
                        Text(alignmentMessage)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .fixedSize(horizontal: false, vertical: true)
                    }

                    if let alignment {
                        alignmentResultView(alignment)
                    }
                }
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func labeledField(_ label: String, text: Binding<String>,
                              width: CGFloat) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            TextField(label, text: text)
                .discoverInputField()
                .frame(width: width)
        }
    }

    private func editionRow(_ edition: VaultEdition) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Text(edition.label)
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)
                Spacer(minLength: 12)
                Text("hash \(edition.contentHashHex.prefix(12))…")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
            }

            Text(editionSubtitle(edition))
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .monospacedDigit()
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.vertical, 3)
    }

    private func editionSubtitle(_ edition: VaultEdition) -> String {
        var parts: [String] = []
        if let year = edition.year { parts.append("\(year)") }
        if let track = trackByHashHex[edition.contentHashHex],
           let info = infos[track.contentHash] {
            let artist = info.artist.trimmingCharacters(in: .whitespacesAndNewlines)
            parts.append(artist.isEmpty ? info.displayTitle : "\(info.displayTitle) — \(artist)")
        }
        parts.append("offset \(AudioCraftFormat.signedMilliseconds(edition.timeOffsetMS))")
        parts.append("gain \(AudioCraftFormat.signedDecibels(edition.gainAdjustmentDB))")
        if let dynamics = edition.dynamicsScore {
            parts.append("dynamics \(dynamics)")
        }
        return parts.joined(separator: " · ")
    }

    private func editionPickerLabel(_ edition: VaultEdition) -> String {
        if let year = edition.year {
            return "\(edition.label) (\(year))"
        }
        return edition.label
    }

    private func referenceBinding(_ group: VaultTrackGroup) -> Binding<String?> {
        Binding(
            get: { referenceEditionID },
            set: { newValue in
                referenceEditionID = newValue
                if candidateEditionID == newValue {
                    candidateEditionID = group.editions.first { $0.id != newValue }?.id
                }
                invalidateAlignment()
            }
        )
    }

    private func candidateBinding(_ group: VaultTrackGroup) -> Binding<String?> {
        Binding(
            get: { candidateEditionID },
            set: { newValue in
                candidateEditionID = newValue
                invalidateAlignment()
            }
        )
    }

    private func bindingForDraft(_ id: UUID) -> Binding<EditionDraft> {
        Binding(
            get: {
                draftEditions.first { $0.id == id }
                    ?? EditionDraft(label: "")
            },
            set: { newValue in
                guard let index = draftEditions.firstIndex(where: { $0.id == id }) else {
                    return
                }
                draftEditions[index] = newValue
            }
        )
    }

    private func trackLabel(_ info: DiscoverTrackInfo) -> String {
        let artist = info.artist.trimmingCharacters(in: .whitespacesAndNewlines)
        return artist.isEmpty ? info.displayTitle : "\(info.displayTitle) — \(artist)"
    }

    // MARK: Alignment result view

    private func alignmentResultView(_ result: AudioCraftAlignmentResult) -> some View {
        VStack(alignment: .leading, spacing: 14) {
            Text(result.method.title)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(store.accent.color)

            HStack(alignment: .top, spacing: 28) {
                metric(label: "Computed offset", value: result.offsetLabel)
                metric(label: "Gain compensation", value: result.gainLabel)
                if let correlation = result.correlation {
                    metric(label: "Envelope match",
                           value: String(format: "%.0f%%", max(0, min(1, correlation)) * 100))
                }
            }

            if let dynamicsText = dynamicsSummary(result) {
                Text(dynamicsText)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .monospacedDigit()
                    .fixedSize(horizontal: false, vertical: true)
            }

            Text(result.detail)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            VStack(alignment: .leading, spacing: 8) {
                Text("A/B Playback Position")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)

                Text("Switch editions to keep the same musical moment. The slider edits the active edition's timeline; the other position comes from MasteringVault.mappedPositionMS.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)

                Picker("Active edition",
                       selection: Binding(
                        get: { previewActiveEditionID ?? result.referenceEdition.id },
                        set: { switchPreviewEdition(to: $0, result: result) }
                       )) {
                    Text("A · \(result.referenceEdition.label)")
                        .tag(result.referenceEdition.id)
                    Text("B · \(result.candidateEdition.label)")
                        .tag(result.candidateEdition.id)
                }
                .pickerStyle(.segmented)
                .labelsHidden()
                .frame(maxWidth: 460, alignment: .leading)
                .accessibilityLabel("Active edition for position mapping")

                Slider(value: $previewPositionMS,
                       in: 0...Double(max(1_000, activePreviewDurationMS(result))))
                    .frame(maxWidth: 460)
                    .accessibilityLabel("A/B playback position")

                HStack(alignment: .top, spacing: 28) {
                    positionReadout(
                        label: "A · \(result.referenceEdition.label)",
                        milliseconds: referencePreviewPosition(result)
                    )
                    positionReadout(
                        label: "B · \(result.candidateEdition.label)",
                        milliseconds: candidatePreviewPosition(result)
                    )
                }

                Text(mappingDescription(result))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .monospacedDigit()
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.top, 2)
    }

    private func dynamicsSummary(_ result: AudioCraftAlignmentResult) -> String? {
        guard let referenceDynamics = result.referenceDynamics,
              let candidateDynamics = result.candidateDynamics else {
            return nil
        }
        var text = "Dynamics \(referenceDynamics) (reference) vs \(candidateDynamics) (candidate)"
        if let referenceEnergy = result.referenceEnergy,
           let candidateEnergy = result.candidateEnergy {
            text += " · Energy \(referenceEnergy) vs \(candidateEnergy)"
        }
        return text
    }

    private func metric(label: String, value: String) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            Text(value)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .monospacedDigit()
        }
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

    private func previewDurationMS(for editionID: String?,
                                   result: AudioCraftAlignmentResult) -> UInt32 {
        if editionID == result.referenceEdition.id, result.referenceDurationMS > 0 {
            return result.referenceDurationMS
        }
        if editionID == result.candidateEdition.id, result.candidateDurationMS > 0 {
            return result.candidateDurationMS
        }
        return 300_000
    }

    private func activePreviewDurationMS(_ result: AudioCraftAlignmentResult) -> UInt32 {
        previewDurationMS(for: previewActiveEditionID ?? result.referenceEdition.id,
                          result: result)
    }

    private func clampedPreviewPositionMS() -> UInt32 {
        let rounded = max(0, previewPositionMS.rounded())
        let bounded = min(Double(UInt32.max), rounded)
        return UInt32(clamping: Int(bounded))
    }

    private func referencePreviewPosition(_ result: AudioCraftAlignmentResult) -> UInt32 {
        let activeID = previewActiveEditionID ?? result.referenceEdition.id
        let activePosition = clampedPreviewPositionMS()
        if activeID == result.referenceEdition.id {
            return activePosition
        }
        return MasteringVault.mappedPositionMS(
            fromPositionMS: activePosition,
            fromEdition: result.candidateEdition,
            toEdition: result.referenceEdition
        )
    }

    private func candidatePreviewPosition(_ result: AudioCraftAlignmentResult) -> UInt32 {
        let activeID = previewActiveEditionID ?? result.referenceEdition.id
        let activePosition = clampedPreviewPositionMS()
        if activeID == result.candidateEdition.id {
            return activePosition
        }
        return MasteringVault.mappedPositionMS(
            fromPositionMS: activePosition,
            fromEdition: result.referenceEdition,
            toEdition: result.candidateEdition
        )
    }

    private func switchPreviewEdition(to newID: String,
                                      result: AudioCraftAlignmentResult) {
        guard newID != previewActiveEditionID else { return }
        let currentID = previewActiveEditionID ?? result.referenceEdition.id
        let fromEdition = currentID == result.referenceEdition.id
            ? result.referenceEdition : result.candidateEdition
        let toEdition = newID == result.referenceEdition.id
            ? result.referenceEdition : result.candidateEdition
        let mapped = MasteringVault.mappedPositionMS(
            fromPositionMS: clampedPreviewPositionMS(),
            fromEdition: fromEdition,
            toEdition: toEdition
        )
        let duration = previewDurationMS(for: newID, result: result)
        previewActiveEditionID = newID
        previewPositionMS = Double(min(mapped, duration))
    }

    private func mappingDescription(_ result: AudioCraftAlignmentResult) -> String {
        let activeID = previewActiveEditionID ?? result.referenceEdition.id
        let activePosition = clampedPreviewPositionMS()
        if activeID == result.referenceEdition.id {
            let mapped = candidatePreviewPosition(result)
            return "A \(AudioCraftFormat.preciseClock(milliseconds: UInt64(activePosition))) → B \(AudioCraftFormat.preciseClock(milliseconds: UInt64(mapped))) (\(result.offsetLabel) relative offset)"
        }
        let mapped = referencePreviewPosition(result)
        return "B \(AudioCraftFormat.preciseClock(milliseconds: UInt64(activePosition))) → A \(AudioCraftFormat.preciseClock(milliseconds: UInt64(mapped))) (\(AudioCraftFormat.signedMilliseconds(-result.offsetMS)) relative offset)"
    }

    // MARK: Actions

    private func reloadGroups() {
        do {
            groups = try vaultStore.load()
        } catch {
            groups = []
            vaultMessage = "Could not read the Mastering Vault: \(error.localizedDescription)"
        }
        if let selectedGroupID,
           !groups.contains(where: { $0.id == selectedGroupID }) {
            self.selectedGroupID = groups.first?.id
            resetEditionSelectionForGroup()
        } else if selectedGroupID == nil {
            selectedGroupID = groups.first?.id
            resetEditionSelectionForGroup()
        }
    }

    private func ensureDraftDefaults() {
        let tracks = orderedTracks
        guard !tracks.isEmpty else { return }
        let hashes = Set(tracks.map { $0.track.contentHash })
        for index in draftEditions.indices {
            if let hash = draftEditions[index].trackHash, hashes.contains(hash) {
                continue
            }
            if index == 0 {
                draftEditions[index].trackHash = tracks[0].track.contentHash
            } else {
                draftEditions[index].trackHash =
                    tracks.dropFirst().first?.track.contentHash
                    ?? tracks[0].track.contentHash
            }
        }
    }

    private func fillDraftFromBaseTrack(_ hash: ContentHash?) {
        guard let hash,
              let info = orderedTracks.first(where: { $0.track.contentHash == hash }) else {
            return
        }
        draftTitle = info.displayTitle
        draftArtist = info.artist
        draftAlbum = info.album
        ensureDraftDefaults()
        if !draftEditions.isEmpty {
            draftEditions[0].trackHash = hash
        }
        if draftEditions.count > 1 {
            let other = orderedTracks.first { $0.track.contentHash != hash }?
                .track.contentHash ?? hash
            draftEditions[1].trackHash = other
        }
    }

    private func addDraftEdition() {
        ensureDraftDefaults()
        let nextHash = orderedTracks.first?.track.contentHash
        draftEditions.append(
            EditionDraft(trackHash: nextHash,
                         label: "Edition \(draftEditions.count + 1)",
                         yearText: "")
        )
    }

    private func removeDraftEdition(id: UUID) {
        guard draftEditions.count > 2 else { return }
        draftEditions.removeAll { $0.id == id }
    }

    private func resetDraft() {
        baseTrackHash = nil
        draftTitle = ""
        draftArtist = ""
        draftAlbum = ""
        draftEditions = [
            EditionDraft(label: "Reference Edition"),
            EditionDraft(label: "Alternate Edition")
        ]
        ensureDraftDefaults()
    }

    private func saveGroup() {
        let title = draftTitle.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !title.isEmpty else {
            vaultMessage = "Give the edition group a canonical title."
            return
        }
        guard draftEditions.count >= 2 else {
            vaultMessage = "An edition group needs at least two editions."
            return
        }

        let groupID = "vault-\(UUID().uuidString)"
        var editions: [VaultEdition] = []
        for (index, draft) in draftEditions.enumerated() {
            guard let hash = draft.trackHash else {
                vaultMessage = "Choose a library track for every edition."
                return
            }
            let label = draft.label.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !label.isEmpty else {
                vaultMessage = "Give edition \(index + 1) a label."
                return
            }
            let yearText = draft.yearText.trimmingCharacters(in: .whitespacesAndNewlines)
            let year: Int?
            if yearText.isEmpty {
                year = nil
            } else if let parsed = Int(yearText) {
                year = parsed
            } else {
                vaultMessage = "Edition \(index + 1)'s year must be a number."
                return
            }
            let dynamics = profiles[hash]?.dynamics
            editions.append(VaultEdition(
                id: "\(groupID)-edition-\(index + 1)-\(UUID().uuidString.prefix(8))",
                label: label,
                year: year,
                contentHashHex: hash.hex,
                timeOffsetMS: 0,
                gainAdjustmentDB: 0,
                dynamicsScore: dynamics
            ))
        }

        let group = VaultTrackGroup(
            id: groupID,
            canonicalTitle: title,
            artist: draftArtist.trimmingCharacters(in: .whitespacesAndNewlines),
            album: draftAlbum.trimmingCharacters(in: .whitespacesAndNewlines),
            editions: editions
        )
        do {
            groups = try vaultStore.upsert(group)
            selectedGroupID = groupID
            resetEditionSelectionForGroup()
            resetDraft()
            vaultMessage = "Saved \"\(title)\" with \(DiscoverFormat.countText(editions.count, singular: "edition"))."
        } catch {
            vaultMessage = "Could not save the edition group: \(error.localizedDescription)"
        }
    }

    private func deleteGroup(_ group: VaultTrackGroup) {
        do {
            groups = try vaultStore.removeGroup(id: group.id)
            if selectedGroupID == group.id {
                selectedGroupID = groups.first?.id
                resetEditionSelectionForGroup()
            }
            vaultMessage = "Deleted \"\(group.canonicalTitle)\"."
        } catch {
            vaultMessage = "Could not delete the edition group: \(error.localizedDescription)"
        }
    }

    private func resetEditionSelectionForGroup() {
        guard let group = selectedGroup else {
            referenceEditionID = nil
            candidateEditionID = nil
            invalidateAlignment()
            return
        }
        referenceEditionID = group.editions.first?.id
        candidateEditionID = group.editions.dropFirst().first?.id
        invalidateAlignment()
    }

    private func invalidateAlignment() {
        alignment = nil
        alignmentMessage = nil
        previewActiveEditionID = nil
        previewPositionMS = 0
    }

    private func runAlignment() {
        guard !isAligning else { return }
        guard let reference = referenceEdition,
              let candidate = candidateEdition,
              reference.id != candidate.id else {
            alignmentMessage = "Choose two different editions to align."
            return
        }

        isAligning = true
        alignmentMessage = nil
        alignment = nil
        previewActiveEditionID = nil
        previewPositionMS = 0

        let tracks = trackByHashHex
        let root = store.monitor.connectedDevice?.mountURL
        let referenceTrack = tracks[reference.contentHashHex]
        let candidateTrack = tracks[candidate.contentHashHex]
        let referenceURL = referenceTrack.flatMap {
            LibraryMedia.fileURL(for: $0, deviceRoot: root)
        }
        let candidateURL = candidateTrack.flatMap {
            LibraryMedia.fileURL(for: $0, deviceRoot: root)
        }
        let referenceInfo = referenceTrack.flatMap { infos[$0.contentHash] }
        let candidateInfo = candidateTrack.flatMap { infos[$0.contentHash] }
        let referenceDNA = referenceTrack.flatMap { profiles[$0.contentHash] }
        let candidateDNA = candidateTrack.flatMap { profiles[$0.contentHash] }
        let referenceDurationMS = referenceInfo?.durationMS ?? 0
        let candidateDurationMS = candidateInfo?.durationMS ?? 0
        let hopMS = AudioCraftEnvelopeReader.defaultHopMS
        let maxLagSteps = 100

        Task { @MainActor in
            defer { isAligning = false }
            var result: AudioCraftAlignmentResult?
            var fallbackNote: String?

            if let referenceURL, let candidateURL {
                do {
                    let local = try await Task.detached(priority: .userInitiated) {
                        let referenceEnvelope = try AudioCraftEnvelopeReader.read(
                            url: referenceURL, hopMS: hopMS)
                        let candidateEnvelope = try AudioCraftEnvelopeReader.read(
                            url: candidateURL, hopMS: hopMS)
                        let aligned = MasteringVault.alignEnvelopes(
                            reference: referenceEnvelope.envelope,
                            candidate: candidateEnvelope.envelope,
                            hopMS: hopMS,
                            maxLagSteps: maxLagSteps
                        )
                        let gain = MasteringVault.loudnessAdjustmentDB(
                            referenceRMS: referenceEnvelope.rms,
                            candidateRMS: candidateEnvelope.rms
                        )
                        return AudioCraftLocalAlignment(
                            offsetMS: aligned.offsetMS,
                            correlation: aligned.correlation,
                            gainAdjustmentDB: gain,
                            referenceDurationMS: referenceEnvelope.durationMS,
                            candidateDurationMS: candidateEnvelope.durationMS
                        )
                    }.value
                    guard !Task.isCancelled else { return }
                    result = AudioCraftAlignmentResult.make(
                        method: .localAudio,
                        reference: reference,
                        candidate: candidate,
                        offsetMS: local.offsetMS,
                        correlation: local.correlation,
                        gainAdjustmentDB: local.gainAdjustmentDB,
                        referenceDynamics: referenceDNA?.dynamics ?? reference.dynamicsScore,
                        candidateDynamics: candidateDNA?.dynamics ?? candidate.dynamicsScore,
                        referenceEnergy: referenceDNA?.energy,
                        candidateEnergy: candidateDNA?.energy,
                        referenceDurationMS: local.referenceDurationMS,
                        candidateDurationMS: local.candidateDurationMS,
                        detail: "Compared the local audio files in \(hopMS) ms RMS envelope steps; the offset is the millisecond shift where the candidate best matches the reference."
                    )
                } catch {
                    fallbackNote = "Local audio could not be read (\(error.localizedDescription)); "
                }
            } else {
                fallbackNote = "A local audio file is not reachable for one or both editions; "
            }

            if result == nil, let referenceDNA, let candidateDNA {
                let offset = candidate.timeOffsetMS - reference.timeOffsetMS
                let referenceRMS = AudioCraftFormat.estimatedRMS(energyByte: referenceDNA.energy)
                let candidateRMS = AudioCraftFormat.estimatedRMS(energyByte: candidateDNA.energy)
                let gain = MasteringVault.loudnessAdjustmentDB(
                    referenceRMS: referenceRMS,
                    candidateRMS: candidateRMS
                )
                result = AudioCraftAlignmentResult.make(
                    method: .sonicDNA,
                    reference: reference,
                    candidate: candidate,
                    offsetMS: offset,
                    correlation: nil,
                    gainAdjustmentDB: gain,
                    referenceDynamics: referenceDNA.dynamics,
                    candidateDynamics: candidateDNA.dynamics,
                    referenceEnergy: referenceDNA.energy,
                    candidateEnergy: candidateDNA.energy,
                    referenceDurationMS: referenceDurationMS,
                    candidateDurationMS: candidateDurationMS,
                    detail: "\(fallbackNote ?? "")Used cached Sonic DNA energy (\(referenceDNA.energy) vs \(candidateDNA.energy)) for loudness and dynamics (reference \(referenceDNA.dynamicsLabel), candidate \(candidateDNA.dynamicsLabel)); the time offset comes from the saved vault records."
                )
            }

            if result == nil {
                let offset = candidate.timeOffsetMS - reference.timeOffsetMS
                let storedGain = candidate.gainAdjustmentDB - reference.gainAdjustmentDB
                let clamped = max(-MasteringVault.gainClampDB,
                                  min(MasteringVault.gainClampDB, storedGain))
                result = AudioCraftAlignmentResult.make(
                    method: .vaultRecords,
                    reference: reference,
                    candidate: candidate,
                    offsetMS: offset,
                    correlation: nil,
                    gainAdjustmentDB: clamped,
                    referenceDynamics: reference.dynamicsScore,
                    candidateDynamics: candidate.dynamicsScore,
                    referenceEnergy: nil,
                    candidateEnergy: nil,
                    referenceDurationMS: referenceDurationMS,
                    candidateDurationMS: candidateDurationMS,
                    detail: "\(fallbackNote ?? "")No cached Sonic DNA for both editions; using the saved vault offset and gain records."
                )
            }

            guard let result else { return }
            alignment = result
            previewActiveEditionID = result.referenceEdition.id
            previewPositionMS = 0
            alignmentMessage = "Aligned \(reference.label) as reference and \(candidate.label) as candidate."
        }
    }
}

// MARK: - Intelligent Transitions

private struct SequenceEntry: Sendable {
    let hash: ContentHash
    let track: Track
    let title: String
}

private struct AdjacentPair: Identifiable {
    let first: DiscoverTrackInfo
    let second: DiscoverTrackInfo

    var id: ContentHash { first.track.contentHash }
}

private struct TransitionsStudioView: View {
    private enum SequenceSource: String, CaseIterable, Identifiable {
        case library
        case playlist

        var id: String { rawValue }

        var title: String {
            switch self {
            case .library: return "Library sequence"
            case .playlist: return "Playlist"
            }
        }
    }

    @Environment(CompanionStore.self) private var store

    let infos: [ContentHash: DiscoverTrackInfo]
    let profiles: [ContentHash: SonicDNA]

    @State private var source: SequenceSource = .library
    @State private var sequence: [ContentHash] = []
    @State private var selectedTrackHash: ContentHash?
    @State private var quickPairStartHash: ContentHash?
    @State private var selectedPlaylistID: String?
    @State private var statusMessage: String?

    @State private var plannedTransitions: [AudioCraftPlannedTransition] = []
    @State private var isPlanning = false
    @State private var planMessage: String?

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                intro

                if store.libraryTracks.isEmpty {
                    emptyState
                } else {
                    sequenceSection
                    planSection
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .task {
            ensureSelections()
        }
        .onChange(of: store.libraryTracks) { _, _ in
            ensureSelections()
        }
        .onChange(of: store.playlists) { _, _ in
            ensureSelections()
        }
    }

    private var intro: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Intelligent Transitions")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Choose an ordered sequence from your library or a playlist, then plan the joins. Each adjacent pair gets a transition style, a plain-English reason and an exact overlap or trim in seconds.")
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.top, 18)
        .padding(.bottom, 14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var emptyState: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Your library is empty")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Add music to your library first. Transitions are planned from reachable local edge audio, cached Sonic DNA and the tracks' own metadata.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 28)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    private var orderedTracks: [DiscoverTrackInfo] {
        DiscoverLibrary.orderedTracks(store.libraryTracks, infos: infos)
    }

    private var adjacentPairs: [AdjacentPair] {
        let tracks = orderedTracks
        guard tracks.count >= 2 else { return [] }
        return (0..<(tracks.count - 1)).map {
            AdjacentPair(first: tracks[$0], second: tracks[$0 + 1])
        }
    }

    private var trackByContentHash: [ContentHash: Track] {
        var map: [ContentHash: Track] = [:]
        for track in store.libraryTracks {
            map[track.contentHash] = track
        }
        return map
    }

    private var sequenceSection: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("Ordered Sequence")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            Picker("Sequence source", selection: $source) {
                ForEach(SequenceSource.allCases) { item in
                    Text(item.title).tag(item)
                }
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .frame(maxWidth: 320, alignment: .leading)
            .accessibilityLabel("Sequence source")

            if source == .library {
                librarySequenceControls
            } else {
                playlistControls
            }

            HStack(alignment: .firstTextBaseline) {
                Text("Tracks in order")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Spacer(minLength: 12)
                Text(DiscoverFormat.countText(sequence.count, singular: "track"))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                if !sequence.isEmpty {
                    Button {
                        clearSequence()
                    } label: {
                        Text("Clear")
                            .font(DenPodTheme.infoFont)
                    }
                    .buttonStyle(.glass)
                    .controlSize(.small)
                }
            }

            if sequence.isEmpty {
                Text("No tracks in the sequence yet. Use an adjacent pair, add a track, or load a playlist.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            } else {
                ForEach(Array(sequence.enumerated()), id: \.offset) { index, hash in
                    sequenceRow(hash: hash, index: index)
                }
            }

            if let statusMessage {
                Text(statusMessage)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    @ViewBuilder
    private var librarySequenceControls: some View {
        if adjacentPairs.isEmpty {
            Text("Add at least two tracks to the library to use an adjacent pair.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
        } else {
            VStack(alignment: .leading, spacing: 4) {
                Text("Two adjacent library tracks")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Picker("Adjacent pair", selection: Binding(
                    get: { quickPairStartHash },
                    set: { newValue in
                        quickPairStartHash = newValue
                        useAdjacentPair(startingAt: newValue)
                    }
                )) {
                    Text("Choose an adjacent pair")
                        .tag(Optional<ContentHash>.none)
                    ForEach(adjacentPairs) { pair in
                        Text("\(trackLabel(pair.first)) → \(trackLabel(pair.second))")
                            .tag(Optional(pair.first.track.contentHash))
                    }
                }
                .labelsHidden()
                .pickerStyle(.menu)
                .frame(maxWidth: 480, alignment: .leading)
            }
        }

        VStack(alignment: .leading, spacing: 4) {
            Text("Add a library track")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            HStack(spacing: 10) {
                Picker("Library track", selection: $selectedTrackHash) {
                    Text("Choose a track")
                        .tag(Optional<ContentHash>.none)
                    ForEach(orderedTracks, id: \.track.contentHash) { info in
                        Text(trackLabel(info))
                            .tag(Optional(info.track.contentHash))
                    }
                }
                .labelsHidden()
                .pickerStyle(.menu)
                .frame(maxWidth: 420, alignment: .leading)

                Button {
                    addSelectedTrack()
                } label: {
                    Text("Add to Sequence")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(selectedTrackHash == nil)
            }
        }
    }

    @ViewBuilder
    private var playlistControls: some View {
        if store.playlists.isEmpty {
            Text("No playlists in your library yet. Create one in the Playlist section or use a library sequence.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        } else {
            VStack(alignment: .leading, spacing: 4) {
                Text("Playlist")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Picker("Playlist", selection: Binding(
                    get: { selectedPlaylistID },
                    set: { newValue in
                        selectedPlaylistID = newValue
                        loadPlaylist(id: newValue)
                    }
                )) {
                    Text("Choose a playlist")
                        .tag(Optional<String>.none)
                    ForEach(store.playlists) { playlist in
                        Text("\(playlist.name) (\(DiscoverFormat.countText(playlist.trackPaths.count, singular: "track")))")
                            .tag(Optional(playlist.id))
                    }
                }
                .labelsHidden()
                .pickerStyle(.menu)
                .frame(maxWidth: 420, alignment: .leading)
            }
        }
    }

    @ViewBuilder
    private func sequenceRow(hash: ContentHash, index: Int) -> some View {
        if let info = info(for: hash) {
            let title = info.displayTitle
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                Text("\(index + 1)")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .monospacedDigit()
                    .frame(width: 22, alignment: .trailing)

                VStack(alignment: .leading, spacing: 2) {
                    Text(title)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .lineLimit(1)
                    Text(info.displayArtist)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }

                Spacer(minLength: 12)

                Text(info.durationMS > 0 ? info.durationLabel : "—")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .monospacedDigit()

                Button {
                    moveSequenceTrack(from: index, by: -1)
                } label: {
                    Text("Up")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .controlSize(.small)
                .disabled(index == 0)
                .accessibilityLabel("Move \(title) up")

                Button {
                    moveSequenceTrack(from: index, by: 1)
                } label: {
                    Text("Down")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .controlSize(.small)
                .disabled(index == sequence.count - 1)
                .accessibilityLabel("Move \(title) down")

                Button {
                    removeSequenceTrack(at: index)
                } label: {
                    Text("Remove")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .controlSize(.small)
                .accessibilityLabel("Remove \(title) from sequence")
            }
            .padding(.vertical, 3)
        }
    }

    private var planSection: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack(alignment: .firstTextBaseline, spacing: 16) {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Plan Transitions")
                        .font(DenPodTheme.nameFont)
                        .foregroundStyle(DenPodTheme.ink)
                    Text("Planning reads only the first and last eight seconds of reachable local files. Tempo and pulse come from cached Sonic DNA when available.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .fixedSize(horizontal: false, vertical: true)
                }

                Spacer(minLength: 16)

                Button {
                    planTransitions()
                } label: {
                    HStack(spacing: 6) {
                        if isPlanning {
                            ProgressView().controlSize(.small)
                        }
                        Text(isPlanning ? "Planning…" : "Plan Transitions")
                            .font(DenPodTheme.infoFont)
                    }
                }
                .buttonStyle(.glass)
                .disabled(sequence.count < 2 || isPlanning)
            }

            Text(profileSummary)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            if let planMessage {
                Text(planMessage)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if !plannedTransitions.isEmpty {
                transitionPlanList
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var transitionPlanList: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Text("Planned Cues")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                Spacer(minLength: 12)
                Text(DiscoverFormat.countText(plannedTransitions.count, singular: "transition"))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Button {
                    exportTransitions()
                } label: {
                    Text("Export Cues Summary")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
            }

            ForEach(plannedTransitions) { transition in
                transitionBlock(transition)
            }
        }
        .padding(.top, 4)
    }

    private func transitionBlock(_ transition: AudioCraftPlannedTransition) -> some View {
        let cue = transition.cue
        let edgeSource = transition.fromSource == transition.toSource
            ? transition.fromSource.title
            : "\(transition.fromSource.title) → \(transition.toSource.title)"
        return VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                Text("\(transition.id + 1)")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .monospacedDigit()
                    .frame(width: 20, alignment: .trailing)

                VStack(alignment: .leading, spacing: 4) {
                    Text("\(transition.fromTitle) → \(transition.toTitle)")
                        .font(DenPodTheme.nameFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .fixedSize(horizontal: false, vertical: true)

                    HStack(spacing: 8) {
                        Text(cue.style.audioCraftBadgeName)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(store.accent.color)
                            .padding(.horizontal, 8)
                            .padding(.vertical, 3)
                            .background(store.accent.color.opacity(0.12),
                                        in: Capsule())
                        Text(edgeSource)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .lineLimit(1)
                    }
                }
            }

            Text(AudioCraftFormat.styleExplanation(
                for: cue,
                from: transition.fromProfile,
                to: transition.toProfile
            ))
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)
                .padding(.leading, 30)

            Text(AudioCraftFormat.transitionTimingSummary(for: cue))
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .monospacedDigit()
                .fixedSize(horizontal: false, vertical: true)
                .padding(.leading, 30)

            Text("Engine note: \(cue.reason)")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
                .padding(.leading, 30)
        }
        .padding(.vertical, 4)
    }

    private var profileSummary: String {
        let total = store.libraryTracks.count
        let ready = profiles.count
        return "\(ready) of \(total) tracks have cached Sonic DNA. Local edge silence and energy are measured only when you press Plan Transitions; BPM and pulse come from cached DNA when present."
    }

    private func info(for hash: ContentHash) -> DiscoverTrackInfo? {
        if let info = infos[hash] { return info }
        if let track = trackByContentHash[hash] {
            return DiscoverTrackInfo(track: track, title: "", artist: "",
                                     album: "", durationMS: 0)
        }
        return nil
    }

    private func trackLabel(_ info: DiscoverTrackInfo) -> String {
        let artist = info.artist.trimmingCharacters(in: .whitespacesAndNewlines)
        return artist.isEmpty ? info.displayTitle : "\(info.displayTitle) — \(artist)"
    }

    // MARK: Actions

    private func ensureSelections() {
        let tracks = orderedTracks
        let validHashes = Set(tracks.map { $0.track.contentHash })

        let pruned = sequence.filter { validHashes.contains($0) }
        if pruned != sequence {
            sequence = pruned
            invalidatePlan()
        }

        if let selectedTrackHash, validHashes.contains(selectedTrackHash) {
            // keep
        } else {
            selectedTrackHash = tracks.first?.track.contentHash
        }

        if let quickPairStartHash,
           adjacentPairs.contains(where: { $0.first.track.contentHash == quickPairStartHash }) {
            // keep
        } else {
            quickPairStartHash = adjacentPairs.first?.first.track.contentHash
        }

        if let selectedPlaylistID,
           store.playlists.contains(where: { $0.id == selectedPlaylistID }) {
            // keep
        } else {
            selectedPlaylistID = store.playlists.first?.id
        }
    }

    private func addSelectedTrack() {
        guard let hash = selectedTrackHash, let info = info(for: hash) else {
            statusMessage = "Choose a track first."
            return
        }
        if sequence.contains(hash) {
            statusMessage = "That track is already in the sequence."
            return
        }
        sequence.append(hash)
        invalidatePlan()
        statusMessage = "Added \"\(info.displayTitle)\" to the sequence."
    }

    private func useAdjacentPair(startingAt hash: ContentHash?) {
        guard let hash,
              let pair = adjacentPairs.first(where: { $0.first.track.contentHash == hash }) else {
            return
        }
        sequence = [pair.first.track.contentHash, pair.second.track.contentHash]
        invalidatePlan()
        statusMessage = "Sequence set to \"\(pair.first.displayTitle)\" → \"\(pair.second.displayTitle)\"."
    }

    private func loadPlaylist(id: String?) {
        guard let id,
              let playlist = store.playlists.first(where: { $0.id == id }) else {
            return
        }
        var byPath: [String: Track] = [:]
        for track in store.libraryTracks {
            byPath[track.path] = track
        }
        let matched = playlist.trackPaths.compactMap { path -> ContentHash? in
            if let track = byPath[path] { return track.contentHash }
            if let normalized = try? PlaylistCodec.normalizeTrackPath(path),
               let track = byPath[normalized] {
                return track.contentHash
            }
            return nil
        }
        guard !matched.isEmpty else {
            statusMessage = "No tracks in \"\(playlist.name)\" are in the current library."
            return
        }
        sequence = matched
        invalidatePlan()
        let missing = playlist.trackPaths.count - matched.count
        var note = "Loaded \(DiscoverFormat.countText(matched.count, singular: "track")) from \"\(playlist.name)\"."
        if missing > 0 {
            note += " \(missing) playlist path\(missing == 1 ? "" : "s") not found in the library."
        }
        statusMessage = note
    }

    private func moveSequenceTrack(from index: Int, by offset: Int) {
        let destination = index + offset
        guard sequence.indices.contains(index),
              sequence.indices.contains(destination) else { return }
        let item = sequence.remove(at: index)
        sequence.insert(item, at: destination)
        invalidatePlan()
    }

    private func removeSequenceTrack(at index: Int) {
        guard sequence.indices.contains(index) else { return }
        let removed = sequence.remove(at: index)
        invalidatePlan()
        let title = info(for: removed)?.displayTitle ?? "track"
        statusMessage = "Removed \"\(title)\" from the sequence."
    }

    private func clearSequence() {
        sequence = []
        invalidatePlan()
        statusMessage = "Cleared the sequence."
    }

    private func invalidatePlan() {
        plannedTransitions = []
        planMessage = nil
    }

    private func planTransitions() {
        guard !isPlanning else { return }
        let hashes = sequence
        guard hashes.count >= 2 else {
            planMessage = "Choose at least two tracks in order before planning."
            return
        }

        let tracks = trackByContentHash
        var entries: [SequenceEntry] = []
        entries.reserveCapacity(hashes.count)
        for hash in hashes {
            guard let track = tracks[hash] else {
                planMessage = "Some tracks in the sequence are no longer in the library."
                return
            }
            let title = infos[hash]?.displayTitle
                ?? URL(fileURLWithPath: track.path)
                    .deletingPathExtension().lastPathComponent
            entries.append(SequenceEntry(hash: hash, track: track, title: title))
        }

        isPlanning = true
        planMessage = nil
        plannedTransitions = []

        let root = store.monitor.connectedDevice?.mountURL
        let loadedInfos = infos
        let loadedProfiles = profiles

        Task { @MainActor in
            defer { isPlanning = false }
            var built: [ContentHash: (profile: TrackEdgeProfile,
                                     source: AudioCraftEdgeSource)] = [:]
            var audioCount = 0
            var dnaCount = 0
            var metadataCount = 0

            for item in entries {
                if Task.isCancelled { return }
                let dna = loadedProfiles[item.hash]
                let hash = dna?.hash ?? item.hash.contentHashLow
                let info = loadedInfos[item.hash]
                let url = LibraryMedia.fileURL(for: item.track, deviceRoot: root)

                if let url {
                    do {
                        let profile = try await Task.detached(priority: .userInitiated) {
                            try IntelligentTransitions.analyseEdges(
                                url: url,
                                hash: hash,
                                dna: dna
                            )
                        }.value
                        built[item.hash] = (profile, .localAudio)
                        audioCount += 1
                        continue
                    } catch {
                        // Fall through to cached DNA or metadata below.
                    }
                }

                let fallbackProfile = TrackEdgeProfile(
                    hash: hash,
                    leadingSilenceMS: 0,
                    trailingSilenceMS: 0,
                    introEnergy: dna?.energy ?? 0,
                    outroEnergy: dna?.energy ?? 0,
                    bpm: dna?.bpm ?? 0,
                    pulse: dna?.pulse ?? 0,
                    durationMS: info?.durationMS ?? 0
                )
                built[item.hash] = (fallbackProfile,
                                    dna != nil ? .cachedDNA : .metadata)
                if dna != nil {
                    dnaCount += 1
                } else {
                    metadataCount += 1
                }
            }

            var planned: [AudioCraftPlannedTransition] = []
            if entries.count >= 2 {
                for index in 0..<(entries.count - 1) {
                    let fromEntry = entries[index]
                    let toEntry = entries[index + 1]
                    guard let from = built[fromEntry.hash],
                          let to = built[toEntry.hash] else { continue }
                    let cue = IntelligentTransitions.planTransition(
                        from: from.profile,
                        to: to.profile
                    )
                    planned.append(AudioCraftPlannedTransition(
                        id: index,
                        cue: cue,
                        fromTitle: fromEntry.title,
                        toTitle: toEntry.title,
                        fromProfile: from.profile,
                        toProfile: to.profile,
                        fromSource: from.source,
                        toSource: to.source
                    ))
                }
            }

            guard !Task.isCancelled else { return }
            plannedTransitions = planned
            let edgeSummary = [
                "\(audioCount) from local audio",
                "\(dnaCount) from cached Sonic DNA",
                "\(metadataCount) from metadata only"
            ].joined(separator: ", ")
            planMessage = "Planned \(DiscoverFormat.countText(planned.count, singular: "transition")). Edges: \(edgeSummary)."
        }
    }

    private func exportTransitions() {
        guard !plannedTransitions.isEmpty else { return }
        do {
            let data = try AudioCraftFormat.exportJSONData(for: plannedTransitions)
            let panel = NSSavePanel()
            panel.title = "Export Transition Cues"
            panel.prompt = "Export"
            panel.canCreateDirectories = true
            panel.nameFieldStringValue = "Transition Cues.json"
            panel.allowedContentTypes = [.json]
            guard panel.runModal() == .OK, let url = panel.url else { return }
            try data.write(to: url, options: .atomic)
            planMessage = "Exported \(url.lastPathComponent)."
        } catch {
            planMessage = "Could not export the cue summary: \(error.localizedDescription)"
        }
    }
}
