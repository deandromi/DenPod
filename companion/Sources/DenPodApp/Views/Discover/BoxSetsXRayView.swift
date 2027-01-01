// DenPod companion — Digital Box Sets & Musical X-Ray.
//
// Box sets are curated local collections of an artist's recordings and extras.
// Musical X-Ray records who played what on each recording and browses credited
// people, their recordings and collaborators. Both write only to the
// companion's own stores.

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

struct BoxSetsXRayView: View {
    private enum Subsection: String, CaseIterable, Identifiable {
        case boxSets
        case xRay

        var id: String { rawValue }

        var title: String {
            switch self {
            case .boxSets: return "Box Sets"
            case .xRay: return "Musical X-Ray"
            }
        }
    }

    @Environment(CompanionStore.self) private var store
    let infos: [ContentHash: DiscoverTrackInfo]
    let isLoadingLibrary: Bool

    private let boxSetStore = DigitalBoxSetStore()
    private let xRayStore = MusicalXRayStore()

    @State private var subsection: Subsection = .boxSets
    @State private var boxSets: [DigitalBoxSet] = []
    @State private var selectedBoxSetID: String?
    @State private var newBoxTitle = ""
    @State private var newBoxArtist = ""
    @State private var statusMessage: String?

    @State private var creditRecords: [TrackCreditsRecord] = []
    @State private var creditTrackHash: ContentHash?
    @State private var creditPerson = ""
    @State private var creditRole: CreditRole = .vocals
    @State private var creditDetail = ""
    @State private var selectedPerson: String?

    private var orderedTracks: [DiscoverTrackInfo] {
        DiscoverLibrary.orderedTracks(store.libraryTracks, infos: infos)
    }

    /// DJ2: box-set creation and credits consume `infos`, so both wait for
    /// metadata readiness instead of capturing empty tags.
    private var readiness: DiscoverLibraryReadiness {
        DiscoverLibraryReadiness(isLoading: isLoadingLibrary,
                                 trackCount: store.libraryTracks.count)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            DiscoverModeBar(
                accessibilityLabel: "Box sets or X-Ray",
                selection: $subsection,
                options: Subsection.allCases,
                title: { $0.title }
            )

            ScrollView {
                VStack(alignment: .leading, spacing: 0) {
                    if subsection == .boxSets {
                        boxSetsContent
                    } else {
                        xRayContent
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .background(DenPodTheme.canvas)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .background(DenPodTheme.canvas)
        .task {
            reloadBoxSets()
            creditRecords = xRayStore.loadAll()
        }
        .task(id: infos.count) {
            ensureCreditTrackSelection()
        }
        .onChange(of: subsection) { _, _ in
            statusMessage = nil
        }
    }

    // MARK: - Box sets

    @ViewBuilder
    private var boxSetsContent: some View {
        DiscoverIntro(
            title: "Digital Box Sets",
            subtitle: "Curated collections of an artist’s albums, demos, live recordings, interviews and extras. Sets are stored as plain JSON on this Mac and export as clean M3U playlists."
        )

        createBoxSetSection
        boxSetListSection

        if let boxSet = boxSets.first(where: { $0.id == selectedBoxSetID }) {
            boxSetDetail(boxSet)
        }

        if let statusMessage {
            DiscoverBlock(spacing: 0) {
                DiscoverStatusNote(message: statusMessage)
            }
        }
    }

    private var createBoxSetSection: some View {
        DiscoverBlock(spacing: 12) {
            DiscoverBlockHeader(title: "New Box Set from Library")

            HStack(alignment: .bottom, spacing: 12) {
                DiscoverField("Title") {
                    TextField("Box set title", text: $newBoxTitle)
                        .discoverInputField()
                        .frame(width: 220)
                }
                DiscoverField("Artist (optional)") {
                    TextField("Filter by artist", text: $newBoxArtist)
                        .discoverInputField()
                        .frame(width: 220)
                }
                DiscoverActionButton(title: "Create",
                                     systemImage: "plus",
                                     action: createBoxSet)
                    .disabled(!readiness.isReady)
            }

            if let pendingNote = readiness.pendingNote {
                DiscoverStatusNote(message: pendingNote)
            }

            DiscoverMetaText("Matching music tracks are grouped by album into studio-album sections.")
        }
    }

    private var boxSetListSection: some View {
        DiscoverBlock(spacing: 10) {
            DiscoverBlockHeader(title: "Saved Box Sets") {
                DiscoverMetaText(DiscoverFormat.countText(boxSets.count, singular: "box set"))
            }

            if boxSets.isEmpty {
                DiscoverEmptyState(
                    title: "No box sets yet",
                    message: "Create one from your library above."
                )
            } else {
                ForEach(boxSets) { boxSet in
                    boxSetRow(boxSet)
                }
            }
        }
    }

    private func boxSetRow(_ boxSet: DigitalBoxSet) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            DiscoverSelectableRow(
                isSelected: selectedBoxSetID == boxSet.id,
                accent: store.accent.color,
                action: { selectedBoxSetID = boxSet.id }
            ) {
                VStack(alignment: .leading, spacing: 2) {
                    Text(boxSet.title)
                        .font(DenPodTheme.nameFont)
                        .lineLimit(1)
                    DiscoverMetaText("\(boxSet.artist) · \(DiscoverFormat.countText(boxSet.items.count, singular: "item"))")
                        .lineLimit(1)
                }
            }

            DiscoverActionButton(title: "Delete", small: true) {
                deleteBoxSet(boxSet)
            }
        }
        .padding(.vertical, 4)
    }

    private func boxSetDetail(_ boxSet: DigitalBoxSet) -> some View {
        DiscoverBlock(spacing: 12) {
            DiscoverBlockHeader(
                title: boxSet.title,
                subtitle: boxSet.artist + (boxSet.era.map { " · \($0)" } ?? "")
            ) {
                DiscoverActionButton(title: "Export M3U…",
                                     systemImage: "square.and.arrow.down") {
                    exportBoxSet(boxSet)
                }
            }

            if !boxSet.description.isEmpty {
                Text(boxSet.description)
                    .font(DenPodTheme.bodySerifFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if !boxSet.sectionCounts.isEmpty {
                DiscoverMetaText(BoxSetsXRayFormat.sectionSummary(for: boxSet))
            }

            if boxSet.items.isEmpty {
                DiscoverEmptyState(title: "No items yet",
                                   message: "This box set has no items yet.")
            } else {
                ForEach(boxSet.items) { item in
                    boxSetItemRow(item)
                }
            }
        }
    }

    private func boxSetItemRow(_ item: BoxSetItem) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text(item.kind.displayName)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(store.accent.color)
                .frame(minWidth: 108, alignment: .leading)

            VStack(alignment: .leading, spacing: 2) {
                Text(item.title)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)
                if let subtitle = BoxSetsXRayFormat.itemSubtitle(item) {
                    DiscoverMetaText(subtitle)
                        .lineLimit(1)
                }
            }

            Spacer(minLength: 12)

            if item.kind.carriesAudio {
                DiscoverMetaText(DiscoverFormat.countText(item.trackHashes.count,
                                                          singular: "track"))
            }
        }
        .padding(.vertical, 4)
    }

    // MARK: - Musical X-Ray

    private var xrayIndex: MusicalXRayIndex {
        MusicalXRayIndex(records: creditRecords)
    }

    private var xrayPeople: [XRayPersonSummary] {
        xrayIndex.allPeople().map { entry in
            XRayPersonSummary(person: entry.person,
                              recordingCount: entry.recordingCount,
                              roles: entry.roles)
        }
    }

    private var selectedPersonRecordings: [TrackCreditsRecord] {
        guard let selectedPerson else { return [] }
        return xrayIndex.recordings(forPerson: selectedPerson)
    }

    private var selectedPersonCollaborators: [(person: String, sharedRecordings: Int)] {
        guard let selectedPerson else { return [] }
        return xrayIndex.collaborators(forPerson: selectedPerson)
    }

    @ViewBuilder
    private var xRayContent: some View {
        DiscoverIntro(
            title: "Musical X-Ray",
            subtitle: "Who played what on each recording. Add credits from your library, then browse credited people, their recordings and their collaborators."
        )

        addCreditSection
        xRayPeopleSection

        if let selectedPerson {
            xRayDetailSection(person: selectedPerson)
        }
    }

    private var addCreditSection: some View {
        DiscoverBlock(spacing: 12) {
            DiscoverBlockHeader(title: "Add a Credit")

            if orderedTracks.isEmpty {
                DiscoverEmptyState(
                    title: "No library tracks yet",
                    message: "Add music to your library to record credits against a track."
                )
                DiscoverStatusNote(message: statusMessage)
            } else {
                DiscoverTrackPicker(
                    label: "Track",
                    selection: $creditTrackHash,
                    tracks: orderedTracks,
                    maxWidth: 460,
                    filterable: true
                )

                HStack(alignment: .bottom, spacing: 12) {
                    DiscoverField("Person") {
                        TextField("Name", text: $creditPerson)
                            .discoverInputField()
                            .frame(width: 200)
                    }
                    DiscoverField("Role") {
                        Picker("Role", selection: $creditRole) {
                            ForEach(CreditRole.allCases, id: \.self) { role in
                                Text(role.displayName).tag(role)
                            }
                        }
                        .labelsHidden()
                        .pickerStyle(.menu)
                        .frame(width: 180, alignment: .leading)
                        .accessibilityLabel("Role")
                    }
                    DiscoverField("Detail (optional)") {
                        TextField("e.g. baritone saxophone", text: $creditDetail)
                            .discoverInputField()
                            .frame(width: 220)
                    }
                }

                DiscoverActionFooter(note: statusMessage) {
                    DiscoverActionButton(title: "Add Credit",
                                         systemImage: "plus",
                                         action: addCredit)
                        .disabled(creditTrackHash == nil || !readiness.isReady)
                }
                if let pendingNote = readiness.pendingNote {
                    DiscoverStatusNote(message: pendingNote)
                }
            }
        }
    }

    private var xRayPeopleSection: some View {
        DiscoverBlock(spacing: 10) {
            DiscoverBlockHeader(title: "Credited People") {
                DiscoverMetaText(DiscoverFormat.countText(xrayPeople.count, singular: "person"))
            }

            if xrayPeople.isEmpty {
                DiscoverEmptyState(
                    title: "No credits recorded yet",
                    message: "Add one above from your library."
                )
            } else {
                ForEach(xrayPeople) { summary in
                    DiscoverSelectableRow(
                        isSelected: selectedPerson == summary.person,
                        accent: store.accent.color,
                        action: { selectedPerson = summary.person }
                    ) {
                        HStack(alignment: .firstTextBaseline, spacing: 12) {
                            VStack(alignment: .leading, spacing: 2) {
                                Text(summary.person)
                                    .font(DenPodTheme.nameFont)
                                    .lineLimit(1)
                                DiscoverMetaText(summary.roles.map(\.displayName).joined(separator: ", "))
                                    .lineLimit(1)
                            }
                            Spacer(minLength: 12)
                            DiscoverMetaText(DiscoverFormat.countText(summary.recordingCount,
                                                                      singular: "recording"))
                        }
                        .padding(.vertical, 4)
                    }
                }
            }
        }
    }

    private func xRayDetailSection(person: String) -> some View {
        DiscoverBlock(spacing: 12) {
            Text(person)
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            VStack(alignment: .leading, spacing: 6) {
                Text("Recordings")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                if selectedPersonRecordings.isEmpty {
                    DiscoverStatusNote(message: "No recordings found for this person.")
                } else {
                    ForEach(selectedPersonRecordings, id: \.contentHashHex) { record in
                        VStack(alignment: .leading, spacing: 2) {
                            Text(record.title)
                                .font(DenPodTheme.infoFont)
                                .foregroundStyle(DenPodTheme.ink)
                            DiscoverMetaText([record.artist, record.album]
                                .filter { !$0.isEmpty }
                                .joined(separator: " — "))
                            DiscoverMetaText(record.credits.map { credit in
                                "\(credit.person) — \(credit.role.displayName)"
                            }.joined(separator: " · "))
                        }
                        .padding(.vertical, 3)
                    }
                }
            }

            VStack(alignment: .leading, spacing: 6) {
                Text("Collaborators")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                if selectedPersonCollaborators.isEmpty {
                    DiscoverStatusNote(message: "No shared recordings with another credited person yet.")
                } else {
                    ForEach(Array(selectedPersonCollaborators.enumerated()), id: \.offset) { _, collaborator in
                        HStack(alignment: .firstTextBaseline, spacing: 12) {
                            Text(collaborator.person)
                                .font(DenPodTheme.infoFont)
                                .foregroundStyle(DenPodTheme.ink)
                            Spacer(minLength: 12)
                            DiscoverMetaText(DiscoverFormat.countText(collaborator.sharedRecordings,
                                                                       singular: "shared recording"))
                        }
                        .padding(.vertical, 2)
                    }
                }
            }
        }
    }

    // MARK: - Actions

    private func reloadBoxSets() {
        boxSets = boxSetStore.loadAll()
        if let selectedBoxSetID,
           !boxSets.contains(where: { $0.id == selectedBoxSetID }) {
            self.selectedBoxSetID = boxSets.first?.id
        }
        if selectedBoxSetID == nil {
            selectedBoxSetID = boxSets.first?.id
        }
    }

    private func createBoxSet() {
        guard readiness.isReady else {
            statusMessage = readiness.blockedNote
            return
        }
        let draft: DigitalBoxSet
        do {
            draft = try BoxSetDraftBuilder.makeBoxSet(
                title: newBoxTitle,
                artistQuery: newBoxArtist,
                library: store.libraryTracks,
                infos: infos
            )
        } catch {
            statusMessage = error.localizedDescription
            return
        }
        do {
            try boxSetStore.save(draft)
            reloadBoxSets()
            selectedBoxSetID = draft.id
            newBoxTitle = ""
            newBoxArtist = ""
            statusMessage = "Saved box set “\(draft.title)” with \(DiscoverFormat.countText(draft.items.count, singular: "album section"))."
        } catch {
            statusMessage = "Couldn’t save the box set: \(error.localizedDescription)"
        }
    }

    private func deleteBoxSet(_ boxSet: DigitalBoxSet) {
        do {
            // BA1: never claim "Deleted" unless the store actually removed
            // the set — `delete(id:)` no-ops silently for a missing id.
            guard boxSetStore.loadAll().contains(where: { $0.id == boxSet.id }) else {
                reloadBoxSets()
                if selectedBoxSetID == boxSet.id {
                    selectedBoxSetID = boxSets.first?.id
                }
                statusMessage = "“\(boxSet.title)” is no longer in the store — nothing was deleted."
                return
            }
            try boxSetStore.delete(id: boxSet.id)
            reloadBoxSets()
            guard !boxSets.contains(where: { $0.id == boxSet.id }) else {
                statusMessage = "Couldn’t delete “\(boxSet.title)” — it is still stored."
                return
            }
            if selectedBoxSetID == boxSet.id {
                selectedBoxSetID = boxSets.first?.id
            }
            statusMessage = "Deleted “\(boxSet.title)”."
        } catch {
            statusMessage = "Couldn’t delete the box set: \(error.localizedDescription)"
        }
    }

    private func exportBoxSet(_ boxSet: DigitalBoxSet) {
        guard let playlistText = BoxSetPlaylistExporter.playlistText(
            boxSet: boxSet,
            library: store.libraryTracks,
            convertAllToAAC320: store.convertAllToAAC320,
            store: boxSetStore
        ) else {
            statusMessage = "No tracks in “\(boxSet.title)” are in the current library."
            return
        }
        let panel = NSSavePanel()
        panel.title = "Export Box Set Playlist"
        panel.prompt = "Export M3U"
        panel.canCreateDirectories = true
        let stem = DiscoverFormat.safeName(boxSet.title, fallback: "Box Set")
        panel.nameFieldStringValue = "\(stem).m3u"
        if let type = UTType(filenameExtension: "m3u") {
            panel.allowedContentTypes = [type]
        } else {
            panel.allowedContentTypes = [.plainText]
        }
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            try Data(playlistText.utf8).write(to: url, options: .atomic)
            statusMessage = "Exported \(url.lastPathComponent)."
        } catch {
            statusMessage = "Couldn’t export the playlist: \(error.localizedDescription)"
        }
    }

    private func ensureCreditTrackSelection() {
        let tracks = orderedTracks
        if let creditTrackHash,
           tracks.contains(where: { $0.track.contentHash == creditTrackHash }) {
            return
        }
        creditTrackHash = tracks.first?.track.contentHash
    }

    private func addCredit() {
        guard readiness.isReady else {
            statusMessage = readiness.blockedNote
            return
        }
        guard let hash = creditTrackHash,
              let info = orderedTracks.first(where: { $0.track.contentHash == hash }) else {
            statusMessage = "Choose a track first."
            return
        }
        let outcome = MusicalXRayEditor.addCredit(
            records: creditRecords,
            hashHex: hash.hex,
            info: info,
            person: creditPerson,
            role: creditRole,
            detail: creditDetail
        )
        statusMessage = outcome.message
        guard let addedPerson = outcome.addedPerson else { return }
        creditRecords = outcome.records
        do {
            try xRayStore.save(outcome.records)
        } catch {
            statusMessage = "Couldn’t save the credit: \(error.localizedDescription)"
        }
        creditPerson = ""
        creditDetail = ""
        if selectedPerson == nil {
            selectedPerson = addedPerson
        }
    }
}
