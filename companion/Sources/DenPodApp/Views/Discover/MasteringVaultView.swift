// DenPod companion — Mastering Vault.
//
// Keep alternate masterings of one recording together, compare a reference and
// candidate edition, and audition the same musical moment across both. Nothing
// reads local audio until Align & Match Loudness is pressed (§7.4).

import Foundation
import SwiftUI
import DenPodCompanion

struct MasteringVaultView: View {
    @Environment(CompanionStore.self) private var store

    let vaultStore: MasteringVaultStore
    let infos: [ContentHash: DiscoverTrackInfo]
    let profiles: [ContentHash: SonicDNA]
    let isLoadingLibrary: Bool
    /// False while the Transitions room covers this one; playback stops then.
    let isActive: Bool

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

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                DiscoverIntro(
                    title: "Mastering Vault",
                    subtitle: "Keep different masterings of one recording together — an original LP beside a remaster. Compare their timing and loudness, then audition the same musical moment across both."
                )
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

    // MARK: - Derived state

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

    /// DJ2: alignment and saving consume `infos`/`profiles`, so both wait
    /// for metadata readiness instead of capturing empty facts.
    private var readiness: DiscoverLibraryReadiness {
        DiscoverLibraryReadiness(isLoading: isLoadingLibrary,
                                 trackCount: store.libraryTracks.count)
    }

    /// The local file for an edition, when it is reachable on disk.
    private func audioURL(for edition: VaultEdition) -> URL? {
        guard let track = trackByHashHex[edition.contentHashHex] else { return nil }
        return LibraryMedia.fileURL(for: track,
                                    deviceRoot: store.monitor.connectedDevice?.mountURL)
    }

    private var canSaveDraft: Bool {
        guard !draftTitle.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty,
              draftEditions.count >= 2 else { return false }
        for draft in draftEditions {
            guard draft.trackHash != nil,
                  !draft.label.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
            else { return false }
            let year = draft.yearText.trimmingCharacters(in: .whitespacesAndNewlines)
            if !year.isEmpty && Int(year) == nil { return false }
        }
        return true
    }

    // MARK: - Sections

    private var createSection: some View {
        DiscoverBlock(spacing: 14) {
            DiscoverBlockHeader(title: "New Edition Group")

            if orderedTracks.isEmpty {
                DiscoverEmptyState(
                    title: "No library tracks yet",
                    message: "Add music to your library to build an edition group from its tracks."
                )
                DiscoverStatusNote(message: vaultMessage)
            } else {
                DiscoverTrackPicker(
                    label: "Start from a library track",
                    selection: $baseTrackHash,
                    tracks: orderedTracks,
                    maxWidth: 460,
                    filterable: true
                )
                .onChange(of: baseTrackHash) { _, newValue in
                    fillDraftFromBaseTrack(newValue)
                }

                HStack(alignment: .top, spacing: 12) {
                    DiscoverField("Canonical title") {
                        TextField("Title", text: $draftTitle)
                            .discoverInputField()
                            .frame(width: 250)
                    }
                    DiscoverField("Artist") {
                        TextField("Artist", text: $draftArtist)
                            .discoverInputField()
                            .frame(width: 190)
                    }
                    DiscoverField("Album") {
                        TextField("Album", text: $draftAlbum)
                            .discoverInputField()
                            .frame(width: 190)
                    }
                }

                HStack(alignment: .firstTextBaseline) {
                    Text("Editions")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    Spacer(minLength: 12)
                    DiscoverMetaText(DiscoverFormat.countText(draftEditions.count,
                                                              singular: "edition"))
                }

                DiscoverMetaText("Label each edition by what it is — for example 1982 Original LP, 2011 Remaster or 2023 Japanese SHM.")

                ForEach(draftEditions) { draft in
                    EditionDraftRow(
                        draft: bindingForDraft(draft.id),
                        orderedTracks: orderedTracks,
                        canRemove: draftEditions.count > 2,
                        onRemove: { removeDraftEdition(id: draft.id) }
                    )
                }

                DiscoverActionFooter(note: vaultMessage) {
                    DiscoverActionButton(title: "Add Edition",
                                         systemImage: "plus",
                                         action: addDraftEdition)
                    DiscoverActionButton(title: "Save Edition Group",
                                         systemImage: "checkmark",
                                         action: saveGroup)
                        .disabled(!canSaveDraft || !readiness.isReady)
                }
                if let pendingNote = readiness.pendingNote {
                    DiscoverStatusNote(message: pendingNote)
                }
            }
        }
    }

    private var savedGroupsSection: some View {
        DiscoverBlock(spacing: 10) {
            DiscoverBlockHeader(title: "Saved Edition Groups") {
                DiscoverMetaText(DiscoverFormat.countText(groups.count, singular: "group"))
            }

            if groups.isEmpty {
                DiscoverEmptyState(
                    title: "No edition groups yet",
                    message: "Group two or more masterings above to keep them side by side."
                )
            } else {
                ForEach(groups) { group in
                    groupRow(group)
                }
            }
        }
    }

    private func groupRow(_ group: VaultTrackGroup) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            DiscoverSelectableRow(
                isSelected: selectedGroupID == group.id,
                accent: store.accent.color,
                action: { selectedGroupID = group.id }
            ) {
                VStack(alignment: .leading, spacing: 2) {
                    Text(group.canonicalTitle)
                        .font(DenPodTheme.nameFont)
                        .lineLimit(1)
                    DiscoverMetaText(groupSubtitle(group))
                        .lineLimit(1)
                }
            }

            DiscoverActionButton(title: "Delete", small: true) {
                deleteGroup(group)
            }
        }
        .padding(.vertical, 4)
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
        DiscoverBlock(spacing: 16) {
            VStack(alignment: .leading, spacing: 4) {
                Text(group.canonicalTitle)
                    .font(DenPodTheme.headingFont)
                    .foregroundStyle(DenPodTheme.ink)
                DiscoverMetaText(groupSubtitle(group))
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
                Text("Compare Two Editions")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)

                DiscoverMetaText("Choose a reference (A) and a candidate (B). Local files are read only when you press Align & Match Loudness; cached Sonic DNA or saved edition facts stand in when audio isn’t reachable.")

                if group.editions.count < 2 {
                    DiscoverStatusNote(message: "Add at least two editions to compare a pair.")
                } else {
                    HStack(alignment: .top, spacing: 16) {
                        DiscoverField("Reference edition (A)") {
                            Picker("Reference edition", selection: referenceBinding(group)) {
                                ForEach(group.editions) { edition in
                                    Text(edition.pickerLabel).tag(Optional(edition.id))
                                }
                            }
                            .labelsHidden()
                            .pickerStyle(.menu)
                            .frame(maxWidth: 300, alignment: .leading)
                            .accessibilityLabel("Reference edition")
                        }

                        DiscoverField("Candidate edition (B)") {
                            Picker("Candidate edition", selection: candidateBinding(group)) {
                                ForEach(group.editions.filter { $0.id != referenceEditionID }) { edition in
                                    Text(edition.pickerLabel).tag(Optional(edition.id))
                                }
                            }
                            .labelsHidden()
                            .pickerStyle(.menu)
                            .frame(maxWidth: 300, alignment: .leading)
                            .accessibilityLabel("Candidate edition")
                        }
                    }

                    DiscoverActionFooter(note: alignmentMessage) {
                        DiscoverActionButton(
                            title: "Align & Match Loudness",
                            busyTitle: "Aligning…",
                            systemImage: "waveform",
                            isBusy: isAligning,
                            action: runAlignment
                        )
                        .disabled(candidateEdition == nil || isAligning || !readiness.isReady)
                    }

                    if let pendingNote = readiness.pendingNote {
                        DiscoverStatusNote(message: pendingNote)
                    }

                    if let alignment {
                        AlignmentResultView(result: alignment,
                                            accent: store.accent.color,
                                            referenceURL: audioURL(for: alignment.referenceEdition),
                                            candidateURL: audioURL(for: alignment.candidateEdition),
                                            isActive: isActive)
                    }
                }
            }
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
                if let year = edition.year {
                    DiscoverBadge(text: String(year), accent: store.accent.color)
                }
            }

            DiscoverMetaText(editionSubtitle(edition))
        }
        .padding(.vertical, 3)
    }

    private func editionSubtitle(_ edition: VaultEdition) -> String {
        var parts: [String] = []
        if let track = trackByHashHex[edition.contentHashHex],
           let info = infos[track.contentHash] {
            parts.append(info.pickerLabel())
        }
        parts.append("timing \(AudioCraftFormat.signedMilliseconds(edition.timeOffsetMS))")
        parts.append("loudness \(AudioCraftFormat.signedDecibels(edition.gainAdjustmentDB))")
        if let dynamics = edition.dynamicsScore {
            parts.append("dynamics \(dynamics)")
        }
        return parts.joined(separator: " · ")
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
            get: { draftEditions.first { $0.id == id } ?? EditionDraft(label: "") },
            set: { newValue in
                guard let index = draftEditions.firstIndex(where: { $0.id == id }) else {
                    return
                }
                draftEditions[index] = newValue
            }
        )
    }

    // MARK: - Actions

    private func reloadGroups() {
        do {
            groups = try vaultStore.load()
        } catch {
            groups = []
            vaultMessage = "Couldn’t read the Mastering Vault: \(error.localizedDescription)"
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
        guard readiness.isReady else {
            vaultMessage = readiness.blockedNote
            return
        }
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
                vaultMessage = "Edition \(index + 1)’s year must be a number."
                return
            }
            editions.append(VaultEdition(
                id: "\(groupID)-edition-\(index + 1)-\(UUID().uuidString.prefix(8))",
                label: label,
                year: year,
                contentHashHex: hash.hex,
                timeOffsetMS: 0,
                gainAdjustmentDB: 0,
                dynamicsScore: profiles[hash]?.dynamics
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
            vaultMessage = "Saved “\(title)” with \(DiscoverFormat.countText(editions.count, singular: "edition"))."
        } catch {
            vaultMessage = "Couldn’t save the edition group: \(error.localizedDescription)"
        }
    }

    private func deleteGroup(_ group: VaultTrackGroup) {
        do {
            groups = try vaultStore.removeGroup(id: group.id)
            if selectedGroupID == group.id {
                selectedGroupID = groups.first?.id
                resetEditionSelectionForGroup()
            }
            vaultMessage = "Deleted “\(group.canonicalTitle)”."
        } catch {
            vaultMessage = "Couldn’t delete the edition group: \(error.localizedDescription)"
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
    }

    private func runAlignment() {
        guard !isAligning else { return }
        guard readiness.isReady else {
            alignmentMessage = readiness.blockedNote
            return
        }
        guard let reference = referenceEdition,
              let candidate = candidateEdition,
              reference.id != candidate.id else {
            alignmentMessage = "Choose two different editions to compare."
            return
        }

        isAligning = true
        alignmentMessage = nil
        alignment = nil

        let tracks = trackByHashHex
        let root = store.monitor.connectedDevice?.mountURL
        let referenceTrack = tracks[reference.contentHashHex]
        let candidateTrack = tracks[candidate.contentHashHex]
        let input = MasteringVaultAlignmentInput(
            reference: reference,
            candidate: candidate,
            referenceURL: referenceTrack.flatMap {
                LibraryMedia.fileURL(for: $0, deviceRoot: root)
            },
            candidateURL: candidateTrack.flatMap {
                LibraryMedia.fileURL(for: $0, deviceRoot: root)
            },
            referenceInfo: referenceTrack.flatMap { infos[$0.contentHash] },
            candidateInfo: candidateTrack.flatMap { infos[$0.contentHash] },
            referenceDNA: referenceTrack.flatMap { profiles[$0.contentHash] },
            candidateDNA: candidateTrack.flatMap { profiles[$0.contentHash] }
        )

        Task { @MainActor in
            defer { isAligning = false }
            let result = await MasteringVaultAlignmentRunner.align(input)
            guard !Task.isCancelled else { return }
            alignment = result
            alignmentMessage = "Aligned “\(reference.label)” (A) with “\(candidate.label)” (B)."
        }
    }
}
