// DenPod companion — Studio & Archive.
//
// The quiet workshop behind Discover: personal liner notes, the mixtape
// studio, permanent library time capsules, offline DenPod Radio programmes,
// and a browser for digital box sets and Musical X-Ray credits. Every piece
// writes only to the companion's own local stores; nothing touches the device
// except the explicit playlist actions.

import AppKit
import Foundation
import SwiftUI
import UniformTypeIdentifiers
import DenPodCompanion

public enum CollectionsStudioSection: String, CaseIterable, Identifiable, Sendable {
    case linerNotes
    case mixtapeStudio
    case timeCapsule
    case radio
    case boxSetsXRay

    public var id: String { rawValue }

    public var title: String {
        switch self {
        case .linerNotes: return "Liner Notes"
        case .mixtapeStudio: return "Mixtape"
        case .timeCapsule: return "Time Capsule"
        case .radio: return "Radio"
        case .boxSetsXRay: return "Box Sets & X-Ray"
        }
    }
}

public struct CollectionsStudioView: View {
    @Environment(CompanionStore.self) private var store

    @State private var section: CollectionsStudioSection = .linerNotes
    @State private var infos: [ContentHash: DiscoverTrackInfo] = [:]

    public init() {}

    public var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            sectionPicker

            ZStack(alignment: .topLeading) {
                LinerNotesStudioView(infos: infos)
                    .opacity(section == .linerNotes ? 1 : 0)
                    .allowsHitTesting(section == .linerNotes)
                    .accessibilityHidden(section != .linerNotes)

                MixtapeStudioView(infos: infos)
                    .opacity(section == .mixtapeStudio ? 1 : 0)
                    .allowsHitTesting(section == .mixtapeStudio)
                    .accessibilityHidden(section != .mixtapeStudio)

                TimeCapsuleStudioView(infos: infos)
                    .opacity(section == .timeCapsule ? 1 : 0)
                    .allowsHitTesting(section == .timeCapsule)
                    .accessibilityHidden(section != .timeCapsule)

                DenPodRadioStudioView(infos: infos)
                    .opacity(section == .radio ? 1 : 0)
                    .allowsHitTesting(section == .radio)
                    .accessibilityHidden(section != .radio)

                BoxSetsXRayStudioView(infos: infos)
                    .opacity(section == .boxSetsXRay ? 1 : 0)
                    .allowsHitTesting(section == .boxSetsXRay)
                    .accessibilityHidden(section != .boxSetsXRay)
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
        }
    }

    private var sectionPicker: some View {
        Picker("Studio section", selection: $section) {
            ForEach(CollectionsStudioSection.allCases) { item in
                Text(item.title).tag(item)
            }
        }
        .pickerStyle(.segmented)
        .labelsHidden()
        .accessibilityLabel("Studio and archive section")
        .frame(maxWidth: 760, alignment: .leading)
        .padding(.horizontal, 28)
        .padding(.top, 10)
        .padding(.bottom, 10)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(DenPodTheme.canvas)
        .denPodBlockHairline()
    }
}

// MARK: - Shared studio pieces

private struct DurationMeter: View {
    let seconds: Int
    let limit: Int
    let accent: Color

    private var isOver: Bool { seconds > limit }

    var body: some View {
        GeometryReader { proxy in
            meterBody(width: proxy.size.width)
        }
        .frame(height: 4)
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("Side duration")
        .accessibilityValue("\(DiscoverFormat.clock(seconds: seconds)) of \(DiscoverFormat.clock(seconds: limit))")
    }

    private func meterBody(width: CGFloat) -> some View {
        let fraction: CGFloat
        if limit > 0 {
            fraction = min(1.0, max(0.0, CGFloat(seconds) / CGFloat(limit)))
        } else {
            fraction = 0
        }
        return ZStack(alignment: .leading) {
            Rectangle()
                .fill(DenPodTheme.hairline.opacity(0.45))
            Rectangle()
                .fill(isOver ? DenPodTheme.roomEmpty : accent)
                .frame(width: width * fraction)
        }
    }
}

// MARK: - Personal Liner Notes

private struct LinerNotesStudioView: View {
    private enum SubjectKind: String, CaseIterable, Identifiable {
        case track
        case album

        var id: String { rawValue }

        var title: String {
            switch self {
            case .track: return "Track"
            case .album: return "Album"
            }
        }
    }

    private struct AlbumChoice: Identifiable, Hashable {
        let id: String
        let artist: String
        let title: String
        let trackCount: Int
    }

    @Environment(CompanionStore.self) private var store
    let infos: [ContentHash: DiscoverTrackInfo]

    private var noteStore: PersonalLinerNotesStore { store.personalLinerNotesStore }

    @State private var subjectKind: SubjectKind = .track
    @State private var selectedTrackHash: ContentHash?
    @State private var selectedAlbumID: String?
    @State private var story = ""
    @State private var acquiredAt = ""
    @State private var introducedBy = ""
    @State private var notes: [PersonalLinerNote] = []
    @State private var statusMessage: String?

    private var orderedTracks: [DiscoverTrackInfo] {
        DiscoverLibrary.orderedTracks(store.libraryTracks, infos: infos)
    }

    private var albums: [AlbumChoice] {
        var counts: [String: (artist: String, title: String, count: Int)] = [:]
        for info in orderedTracks {
            guard let album = info.albumValue else { continue }
            let artist = info.artist.trimmingCharacters(in: .whitespacesAndNewlines)
            let key = "\(artist)\u{1F}\(album)"
            var entry = counts[key] ?? (artist: artist, title: album, count: 0)
            entry.count += 1
            counts[key] = entry
        }
        return counts.keys.sorted { lhs, rhs in
            guard let left = counts[lhs], let right = counts[rhs] else { return lhs < rhs }
            let titleOrder = left.title.localizedCaseInsensitiveCompare(right.title)
            if titleOrder != .orderedSame { return titleOrder == .orderedAscending }
            return left.artist.localizedCaseInsensitiveCompare(right.artist) == .orderedAscending
        }.compactMap { key in
            guard let entry = counts[key] else { return nil }
            return AlbumChoice(id: key, artist: entry.artist,
                               title: entry.title, trackCount: entry.count)
        }
    }

    private var currentSubject: LinerNoteSubject? {
        switch subjectKind {
        case .track:
            guard let selectedTrackHash else { return nil }
            return .track(contentHashHex: selectedTrackHash.hex)
        case .album:
            guard let selectedAlbumID,
                  let album = albums.first(where: { $0.id == selectedAlbumID }) else {
                return nil
            }
            return .album(artist: album.artist, title: album.title)
        }
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                intro
                editor
                savedNotes
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .task(id: infos.count) {
            reloadNotes()
            ensureSelections()
            loadSelectedNote()
        }
        .onChange(of: subjectKind) { _, _ in
            ensureSelections()
            loadSelectedNote()
        }
        .onChange(of: selectedTrackHash) { _, _ in
            loadSelectedNote()
        }
        .onChange(of: selectedAlbumID) { _, _ in
            loadSelectedNote()
        }
    }

    private var intro: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Personal Liner Notes")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("A small, permanent story attached to an album or a track: where it was bought, who introduced it, or why it matters. Notes are never evicted.")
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

    private var editor: some View {
        VStack(alignment: .leading, spacing: 12) {
            Picker("Note subject", selection: $subjectKind) {
                ForEach(SubjectKind.allCases) { kind in
                    Text(kind.title).tag(kind)
                }
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .frame(maxWidth: 220, alignment: .leading)

            if subjectKind == .track {
                if orderedTracks.isEmpty {
                    Text("Add music to your library to choose a track.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                } else {
                    VStack(alignment: .leading, spacing: 4) {
                        Text("Track")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                        Picker("Track", selection: $selectedTrackHash) {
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
                }
            } else {
                if albums.isEmpty {
                    Text("No tagged albums in your library yet.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                } else {
                    VStack(alignment: .leading, spacing: 4) {
                        Text("Album")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                        Picker("Album", selection: $selectedAlbumID) {
                            Text("Choose an album")
                                .tag(Optional<String>.none)
                            ForEach(albums) { album in
                                Text(albumLabel(album))
                                    .tag(Optional(album.id))
                            }
                        }
                        .labelsHidden()
                        .pickerStyle(.menu)
                        .frame(maxWidth: 460, alignment: .leading)
                    }
                }
            }

            VStack(alignment: .leading, spacing: 4) {
                Text("Story")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                TextField("Where does it come from? Why does it matter?", text: $story, axis: .vertical)
                    .textFieldStyle(.plain)
                    .font(DenPodTheme.bodySerifFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(5...12)
                    .padding(10)
                    .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 8))
                    .overlay {
                        RoundedRectangle(cornerRadius: 8)
                            .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
                    }
            }

            HStack(alignment: .top, spacing: 16) {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Acquired")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    TextField("Record shop, year…", text: $acquiredAt)
                        .discoverInputField()
                        .frame(maxWidth: 240)
                }

                VStack(alignment: .leading, spacing: 4) {
                    Text("Introduced by")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    TextField("Who shared it?", text: $introducedBy)
                        .discoverInputField()
                        .frame(maxWidth: 240)
                }
            }

            HStack(spacing: 10) {
                Button {
                    saveNote()
                } label: {
                    Text("Save Liner Note")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(currentSubject == nil)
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

    private var savedNotes: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .firstTextBaseline) {
                Text("Saved Notes")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                Spacer(minLength: 12)
                Text(DiscoverFormat.countText(notes.count, singular: "note"))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            if notes.isEmpty {
                Text("No liner notes yet. Choose a track or album above and write its story.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                ForEach(notes, id: \.subject) { note in
                    noteRow(note)
                }
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func noteRow(_ note: PersonalLinerNote) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack(alignment: .firstTextBaseline) {
                Text(subjectTitle(note.subject))
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)

                Spacer(minLength: 12)

                Button {
                    deleteNote(note)
                } label: {
                    Text("Delete")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .controlSize(.small)
            }

            Text(note.story)
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            HStack(spacing: 12) {
                if let acquired = note.acquiredAt, !acquired.isEmpty {
                    Text("Acquired \(acquired)")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
                if let introduced = note.introducedBy, !introduced.isEmpty {
                    Text("From \(introduced)")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
                Text("Updated \(DiscoverFormat.shortDate(unixSeconds: note.updatedAtUnixSeconds))")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        }
        .padding(.vertical, 4)
    }

    private func trackLabel(_ info: DiscoverTrackInfo) -> String {
        let artist = info.artist.trimmingCharacters(in: .whitespacesAndNewlines)
        return artist.isEmpty ? info.displayTitle : "\(info.displayTitle) — \(artist)"
    }

    private func albumLabel(_ album: AlbumChoice) -> String {
        let base = album.artist.isEmpty ? album.title : "\(album.title) — \(album.artist)"
        return "\(base) (\(DiscoverFormat.countText(album.trackCount, singular: "track")))"
    }

    private func subjectTitle(_ subject: LinerNoteSubject) -> String {
        switch subject {
        case .album(let artist, let title):
            return artist.isEmpty ? title : "\(title) — \(artist)"
        case .track(let contentHashHex):
            if let info = infos.values.first(where: { $0.track.contentHash.hex == contentHashHex }) {
                return info.displayTitle
            }
            return "Track \(String(contentHashHex.prefix(8)))…"
        }
    }

    private func reloadNotes() {
        notes = noteStore.allNotes()
    }

    private func ensureSelections() {
        if subjectKind == .track {
            if selectedTrackHash == nil || !orderedTracks.contains(where: { $0.track.contentHash == selectedTrackHash }) {
                selectedTrackHash = orderedTracks.first?.track.contentHash
            }
        } else {
            if selectedAlbumID == nil || !albums.contains(where: { $0.id == selectedAlbumID }) {
                selectedAlbumID = albums.first?.id
            }
        }
    }

    private func loadSelectedNote() {
        guard let subject = currentSubject else {
            story = ""
            acquiredAt = ""
            introducedBy = ""
            return
        }
        if let note = noteStore.load(for: subject) {
            story = note.story
            acquiredAt = note.acquiredAt ?? ""
            introducedBy = note.introducedBy ?? ""
        } else {
            story = ""
            acquiredAt = ""
            introducedBy = ""
        }
    }

    private func saveNote() {
        guard let subject = currentSubject else {
            statusMessage = "Choose a track or album first."
            return
        }
        let trimmedStory = story.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmedStory.isEmpty else {
            statusMessage = "Write a story before saving."
            return
        }
        let acquired = acquiredAt.trimmingCharacters(in: .whitespacesAndNewlines)
        let introduced = introducedBy.trimmingCharacters(in: .whitespacesAndNewlines)
        let note = PersonalLinerNote(
            subject: subject,
            story: trimmedStory,
            acquiredAt: acquired.isEmpty ? nil : acquired,
            introducedBy: introduced.isEmpty ? nil : introduced
        )
        do {
            try noteStore.save(note)
            notes = noteStore.allNotes()
            statusMessage = "Saved the liner note for \(subjectTitle(subject))."
        } catch {
            statusMessage = "Could not save the note: \(error.localizedDescription)"
        }
    }

    private func deleteNote(_ note: PersonalLinerNote) {
        if noteStore.delete(for: note.subject) {
            notes = noteStore.allNotes()
            if currentSubject == note.subject {
                loadSelectedNote()
            }
            statusMessage = "Deleted the liner note."
        } else {
            statusMessage = "That note was already gone."
        }
    }
}

// MARK: - Mixtape Studio

private struct MixtapeStudioView: View {
    private enum MixtapeSide {
        case a
        case b
    }

    @Environment(CompanionStore.self) private var store
    let infos: [ContentHash: DiscoverTrackInfo]

    @State private var document = MixtapeDocument(title: "Untitled Mixtape")
    @State private var selectedTrackHash: ContentHash?
    @State private var statusMessage: String?

    private var orderedTracks: [DiscoverTrackInfo] {
        DiscoverLibrary.orderedTracks(store.libraryTracks, infos: infos)
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                intro
                designSection
                addTrackSection
                sidesSection
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .onChange(of: infos.count) { _, _ in
            ensureTrackSelection()
        }
    }

    private var intro: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Mixtape Studio")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Design a cassette: title, message, theme and length, then build Side A and Side B with a live duration meter. Export the design as a portable .denpod-mixtape JSON document.")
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

    private var designSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Cassette Design")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            VStack(alignment: .leading, spacing: 4) {
                Text("Title")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                TextField("Mixtape title", text: $document.title)
                    .discoverInputField()
                    .frame(maxWidth: 460)
            }

            VStack(alignment: .leading, spacing: 4) {
                Text("Personal message")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                TextField("A note for the listener…", text: $document.personalMessage, axis: .vertical)
                    .discoverInputField()
                    .lineLimit(2...5)
                    .frame(maxWidth: 460)
            }

            HStack(alignment: .top, spacing: 20) {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Cassette length")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    Picker("Cassette length", selection: $document.length) {
                        ForEach(CassetteLength.allCases, id: \.self) { length in
                            Text(cassetteLengthLabel(length)).tag(length)
                        }
                    }
                    .labelsHidden()
                    .pickerStyle(.menu)
                    .frame(maxWidth: 240, alignment: .leading)
                }

                VStack(alignment: .leading, spacing: 4) {
                    Text("Cassette theme")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    Picker("Cassette theme", selection: $document.theme) {
                        ForEach(CassetteTheme.allCases, id: \.self) { theme in
                            Text(cassetteThemeLabel(theme)).tag(theme)
                        }
                    }
                    .labelsHidden()
                    .pickerStyle(.menu)
                    .frame(maxWidth: 240, alignment: .leading)
                }
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var addTrackSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Add a Track")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            if orderedTracks.isEmpty {
                Text("Add music to your library to build a mixtape.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Library track")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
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
                    .frame(maxWidth: 460, alignment: .leading)
                }

                HStack(spacing: 10) {
                    Button {
                        addSelectedTrack(to: .a)
                    } label: {
                        Text("Add to Side A")
                            .font(DenPodTheme.infoFont)
                    }
                    .buttonStyle(.glass)
                    .disabled(selectedTrackHash == nil)

                    Button {
                        addSelectedTrack(to: .b)
                    } label: {
                        Text("Add to Side B")
                            .font(DenPodTheme.infoFont)
                    }
                    .buttonStyle(.glass)
                    .disabled(selectedTrackHash == nil)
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

    private var sidesSection: some View {
        VStack(alignment: .leading, spacing: 18) {
            sideBlock(
                title: "Side A",
                specs: document.sideA,
                seconds: document.sideADurationSeconds,
                limit: document.length.sideLimitSeconds,
                side: .a
            )

            sideBlock(
                title: "Side B",
                specs: document.sideB,
                seconds: document.sideBDurationSeconds,
                limit: document.length.sideLimitSeconds,
                side: .b
            )

            HStack(alignment: .firstTextBaseline) {
                Text("Total \(DiscoverFormat.clock(seconds: document.sideADurationSeconds + document.sideBDurationSeconds))")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)

                Spacer(minLength: 12)

                Button {
                    exportMixtape()
                } label: {
                    Text("Export .denpod-mixtape")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    @ViewBuilder
    private func sideBlock(title: String,
                           specs: [MixtapeTrackSpec],
                           seconds: Int,
                           limit: Int,
                           side: MixtapeSide) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline) {
                Text(title)
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)

                Spacer(minLength: 12)

                Text("\(DiscoverFormat.clock(seconds: seconds)) / \(DiscoverFormat.clock(seconds: limit))")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            DurationMeter(seconds: seconds, limit: limit, accent: store.accent.color)

            if seconds > limit {
                Text("Over by \(DiscoverFormat.clock(seconds: seconds - limit))")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomEmpty)
            }

            if specs.isEmpty {
                Text("No tracks on \(title) yet.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                ForEach(Array(specs.enumerated()), id: \.offset) { index, spec in
                    specRow(spec, index: index, side: side)
                }
            }
        }
    }

    private func specRow(_ spec: MixtapeTrackSpec,
                         index: Int,
                         side: MixtapeSide) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 10) {
            Text("\(index + 1)")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 22, alignment: .trailing)

            VStack(alignment: .leading, spacing: 2) {
                Text(spec.title)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)
                Text(spec.artist.isEmpty ? "Unknown artist" : spec.artist)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
            }

            Spacer(minLength: 12)

            Text(DiscoverFormat.clock(seconds: spec.durationSeconds))
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            Button {
                removeTrack(at: index, from: side)
            } label: {
                Text("Remove")
                    .font(DenPodTheme.infoFont)
            }
            .buttonStyle(.glass)
            .controlSize(.small)
            .accessibilityLabel("Remove \(spec.title) from \(side == .a ? "Side A" : "Side B")")
        }
        .padding(.vertical, 3)
    }

    private func trackLabel(_ info: DiscoverTrackInfo) -> String {
        let artist = info.artist.trimmingCharacters(in: .whitespacesAndNewlines)
        let duration = info.durationMS > 0 ? " · \(info.durationLabel)" : ""
        return artist.isEmpty ? "\(info.displayTitle)\(duration)" : "\(info.displayTitle) — \(artist)\(duration)"
    }

    private func cassetteLengthLabel(_ length: CassetteLength) -> String {
        switch length {
        case .c46: return "C46 — 23 min per side"
        case .c60: return "C60 — 30 min per side"
        case .c90: return "C90 — 45 min per side"
        case .c120: return "C120 — 60 min per side"
        }
    }

    private func cassetteThemeLabel(_ theme: CassetteTheme) -> String {
        switch theme {
        case .creamPaper: return "Cream Paper"
        case .smokedWalnut: return "Smoked Walnut"
        case .terracotta: return "Terracotta"
        case .cobalt: return "Cobalt"
        case .studioBlack: return "Studio Black"
        }
    }

    private func ensureTrackSelection() {
        if let selectedTrackHash, infos[selectedTrackHash] == nil {
            self.selectedTrackHash = orderedTracks.first?.track.contentHash
        } else if selectedTrackHash == nil {
            selectedTrackHash = orderedTracks.first?.track.contentHash
        }
    }

    private func addSelectedTrack(to side: MixtapeSide) {
        guard let hash = selectedTrackHash, let info = infos[hash] else {
            statusMessage = "Choose a track first."
            return
        }
        let spec = MixtapeTrackSpec(
            title: info.displayTitle,
            artist: info.artist,
            album: info.albumValue,
            durationSeconds: info.durationSeconds,
            contentHashHex: info.track.contentHash.hex,
            transitionNote: nil
        )
        switch side {
        case .a:
            if document.sideA.contains(where: { $0.contentHashHex == spec.contentHashHex }) {
                statusMessage = "That track is already on Side A."
                return
            }
            document.sideA.append(spec)
            statusMessage = "Added \"\(info.displayTitle)\" to Side A."
        case .b:
            if document.sideB.contains(where: { $0.contentHashHex == spec.contentHashHex }) {
                statusMessage = "That track is already on Side B."
                return
            }
            document.sideB.append(spec)
            statusMessage = "Added \"\(info.displayTitle)\" to Side B."
        }
    }

    private func removeTrack(at index: Int, from side: MixtapeSide) {
        switch side {
        case .a:
            guard document.sideA.indices.contains(index) else { return }
            document.sideA.remove(at: index)
        case .b:
            guard document.sideB.indices.contains(index) else { return }
            document.sideB.remove(at: index)
        }
    }

    private func exportMixtape() {
        do {
            let data = try document.exportData()
            let panel = NSSavePanel()
            panel.title = "Export Mixtape"
            panel.prompt = "Export"
            panel.canCreateDirectories = true
            let stem = DiscoverFormat.safeName(document.title, fallback: "Mixtape")
            panel.nameFieldStringValue = "\(stem).denpod-mixtape"
            guard panel.runModal() == .OK, let url = panel.url else { return }
            try data.write(to: url, options: .atomic)
            statusMessage = "Exported \(url.lastPathComponent)."
        } catch {
            statusMessage = "Could not export the mixtape: \(error.localizedDescription)"
        }
    }
}

// MARK: - Time Capsule

private struct TimeCapsuleStudioView: View {
    @Environment(CompanionStore.self) private var store
    let infos: [ContentHash: DiscoverTrackInfo]

    private let capsuleStore = LibraryTimeCapsuleStore()
    private var notesStore: PersonalLinerNotesStore { store.personalLinerNotesStore }

    @State private var snapshots: [TimeCapsuleSnapshot] = []
    @State private var selectedSnapshotID: String?
    @State private var label = ""
    @State private var diff: TimeCapsuleDiff?
    @State private var statusMessage: String?

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                intro
                captureSection
                snapshotsSection
                selectedSection
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .task(id: infos.count) {
            reloadSnapshots()
        }
        .onChange(of: selectedSnapshotID) { _, _ in
            updateDiff()
        }
    }

    private var intro: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Time Capsule")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Capture a dated snapshot of the library's structure: tracks, playlists, play count and personal liner notes. Snapshots are permanent JSON files kept on this Mac.")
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

    private var captureSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Capture Today")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            VStack(alignment: .leading, spacing: 4) {
                Text("Label (optional)")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                TextField("e.g. After the record fair", text: $label)
                    .discoverInputField()
                    .frame(maxWidth: 420)
            }

            HStack(spacing: 10) {
                Button {
                    captureSnapshot()
                } label: {
                    Text("Capture Snapshot")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(store.libraryTracks.isEmpty)

                Text("\(DiscoverFormat.countText(store.libraryTracks.count, singular: "track")) · \(DiscoverFormat.countText(store.playlists.count, singular: "playlist"))")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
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

    private var snapshotsSection: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .firstTextBaseline) {
                Text("Saved Snapshots")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                Spacer(minLength: 12)
                Text(DiscoverFormat.countText(snapshots.count, singular: "snapshot"))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            if snapshots.isEmpty {
                Text("No time capsules yet. Capture one to keep the shape of today's library.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                ForEach(snapshots) { snapshot in
                    snapshotRow(snapshot)
                }
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func snapshotRow(_ snapshot: TimeCapsuleSnapshot) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Button {
                selectedSnapshotID = snapshot.id
            } label: {
                VStack(alignment: .leading, spacing: 2) {
                    Text(snapshot.label)
                        .font(DenPodTheme.nameFont)
                        .lineLimit(1)
                    Text(snapshotSummary(snapshot))
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .buttonStyle(.plain)
            .denPodSelectionMark(
                isSelected: selectedSnapshotID == snapshot.id,
                accent: store.accent.color
            )

            Button {
                deleteSnapshot(snapshot)
            } label: {
                Text("Delete")
                    .font(DenPodTheme.infoFont)
            }
            .buttonStyle(.glass)
            .controlSize(.small)
        }
        .padding(.vertical, 6)
    }

    @ViewBuilder
    private var selectedSection: some View {
        if let snapshot = snapshots.first(where: { $0.id == selectedSnapshotID }) {
            VStack(alignment: .leading, spacing: 10) {
                Text(snapshot.label)
                    .font(DenPodTheme.headingFont)
                    .foregroundStyle(DenPodTheme.ink)

                Text("Captured \(DiscoverFormat.shortDate(unixSeconds: snapshot.capturedAtUnixSeconds))")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                Text(snapshotSummary(snapshot))
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)

                if let diff {
                    VStack(alignment: .leading, spacing: 4) {
                        Text("Compared with your library today")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)

                        Text("Tracks: +\(diff.addedTracks.count) added, −\(diff.removedTracks.count) removed")
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.ink)
                        Text("Playlists: +\(diff.addedPlaylists.count) added, −\(diff.removedPlaylists.count) removed")
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.ink)

                        if diff.addedTracks.isEmpty && diff.removedTracks.isEmpty
                            && diff.addedPlaylists.isEmpty && diff.removedPlaylists.isEmpty {
                            Text("No track or playlist changes since this snapshot.")
                                .font(DenPodTheme.metaFont)
                                .foregroundStyle(DenPodTheme.muted)
                        } else {
                            ForEach(Array(diff.addedTracks.prefix(5).enumerated()), id: \.offset) { _, track in
                                Text("+ \(track.title) — \(track.artist)")
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                                    .lineLimit(1)
                            }
                            ForEach(Array(diff.removedTracks.prefix(5).enumerated()), id: \.offset) { _, track in
                                Text("− \(track.title) — \(track.artist)")
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                                    .lineLimit(1)
                            }
                        }
                    }
                    .padding(.top, 4)
                }
            }
            .padding(.horizontal, 28)
            .padding(.vertical, 18)
            .frame(maxWidth: .infinity, alignment: .leading)
            .denPodBlockHairline()
        }
    }

    private func snapshotSummary(_ snapshot: TimeCapsuleSnapshot) -> String {
        "\(DiscoverFormat.shortDate(unixSeconds: snapshot.capturedAtUnixSeconds)) · "
            + "\(DiscoverFormat.countText(snapshot.tracks.count, singular: "track")) · "
            + "\(DiscoverFormat.countText(snapshot.playlists.count, singular: "playlist")) · "
            + "\(DiscoverFormat.countText(snapshot.listeningPlayCount, singular: "play")) · "
            + DiscoverFormat.countText(snapshot.notes.count, singular: "note")
    }

    private func makeCurrentSnapshot() -> TimeCapsuleSnapshot {
        let tracks = store.libraryTracks.map { track -> TimeCapsuleTrack in
            let info = infos[track.contentHash]
            let title: String
            if let info {
                title = info.displayTitle
            } else {
                let name = URL(fileURLWithPath: track.path)
                    .deletingPathExtension().lastPathComponent
                title = name.isEmpty ? track.path : name
            }
            return TimeCapsuleTrack(
                contentHashHex: track.contentHash.hex,
                path: track.path,
                title: title,
                artist: info?.artist ?? "",
                album: info?.album ?? "",
                durationMS: info?.durationMS ?? 0
            )
        }

        var pathToHash: [String: String] = [:]
        for track in store.libraryTracks {
            pathToHash[track.path] = track.contentHash.hex
        }
        let playlists = store.playlists.map { playlist in
            TimeCapsulePlaylist(
                name: playlist.name,
                trackHashes: playlist.trackPaths.compactMap { pathToHash[$0] }
            )
        }
        return TimeCapsuleSnapshot(
            id: "current",
            label: "Current Library",
            capturedAtUnixSeconds: UInt64(Date().timeIntervalSince1970),
            tracks: tracks,
            playlists: playlists,
            listeningPlayCount: store.listeningHistory.totalPlayCount,
            notes: notesStore.allNotes()
        )
    }

    private func reloadSnapshots() {
        snapshots = capsuleStore.listSnapshots()
        if let selectedSnapshotID,
           !snapshots.contains(where: { $0.id == selectedSnapshotID }) {
            self.selectedSnapshotID = snapshots.first?.id
        }
        if selectedSnapshotID == nil {
            selectedSnapshotID = snapshots.first?.id
        }
        updateDiff()
    }

    private func updateDiff() {
        guard let selectedSnapshotID,
              let snapshot = snapshots.first(where: { $0.id == selectedSnapshotID }) else {
            diff = nil
            return
        }
        diff = LibraryTimeCapsuleStore.diff(from: snapshot, to: makeCurrentSnapshot())
    }

    private func captureSnapshot() {
        let trimmed = label.trimmingCharacters(in: .whitespacesAndNewlines)
        let finalLabel = trimmed.isEmpty
            ? "Library — \(DiscoverFormat.shortDate(unixSeconds: UInt64(Date().timeIntervalSince1970)))"
            : trimmed
        let current = makeCurrentSnapshot()
        do {
            let saved = try capsuleStore.capture(
                label: finalLabel,
                tracks: current.tracks,
                playlists: current.playlists,
                listeningPlayCount: current.listeningPlayCount,
                notes: current.notes
            )
            snapshots = capsuleStore.listSnapshots()
            selectedSnapshotID = saved.id
            label = ""
            updateDiff()
            statusMessage = "Captured \"\(saved.label)\" with \(DiscoverFormat.countText(saved.tracks.count, singular: "track"))."
        } catch {
            statusMessage = "Could not capture the snapshot: \(error.localizedDescription)"
        }
    }

    private func deleteSnapshot(_ snapshot: TimeCapsuleSnapshot) {
        if capsuleStore.delete(id: snapshot.id) {
            snapshots = capsuleStore.listSnapshots()
            if selectedSnapshotID == snapshot.id {
                selectedSnapshotID = snapshots.first?.id
            }
            updateDiff()
            statusMessage = "Deleted \"\(snapshot.label)\"."
        } else {
            statusMessage = "That snapshot could not be deleted."
        }
    }
}

// MARK: - DenPod Radio

private struct DenPodRadioStudioView: View {
    @Environment(CompanionStore.self) private var store
    let infos: [ContentHash: DiscoverTrackInfo]

    @State private var showTitle = "DenPod Radio"
    @State private var themeDescription = ""
    @State private var targetMinutes = 30
    @State private var includeJingles = true
    @State private var programme: RadioProgramme?
    @State private var isBuilding = false
    @State private var statusMessage: String?

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                intro
                controls
                programmeSection
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
    }

    private var intro: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("DenPod Radio")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Build an offline radio programme from your library: a spoken show intro, ordered music, per-track introductions, artist stories, station jingles and an outro. Nothing leaves the Mac.")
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

    private var controls: some View {
        VStack(alignment: .leading, spacing: 12) {
            VStack(alignment: .leading, spacing: 4) {
                Text("Show title")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                TextField("Show title", text: $showTitle)
                    .discoverInputField()
                    .frame(maxWidth: 420)
            }

            VStack(alignment: .leading, spacing: 4) {
                Text("Theme")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                TextField("Late-night soul, Sunday morning folk…", text: $themeDescription)
                    .discoverInputField()
                    .frame(maxWidth: 420)
            }

            VStack(alignment: .leading, spacing: 6) {
                HStack {
                    Text("Running time")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    Spacer(minLength: 12)
                    Text("\(targetMinutes) min")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                }
                .frame(maxWidth: 420)

                HStack(spacing: 12) {
                    Slider(
                        value: Binding(
                            get: { Double(targetMinutes) },
                            set: { targetMinutes = min(120, max(10, Int($0.rounded()))) }
                        ),
                        in: 10...120,
                        step: 5
                    )
                    .frame(maxWidth: 320)
                    .accessibilityLabel("Running time in minutes")

                    Stepper("Running time", value: $targetMinutes, in: 10...120, step: 5)
                        .labelsHidden()
                        .accessibilityLabel("Running time in minutes")
                }
            }

            Toggle("Include spoken station jingles", isOn: $includeJingles)
                .toggleStyle(.switch)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)

            HStack(spacing: 10) {
                Button {
                    buildProgramme()
                } label: {
                    Text(isBuilding ? "Building…" : "Build Programme")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(isBuilding || store.libraryTracks.isEmpty)

                if isBuilding {
                    ProgressView().controlSize(.small)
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
    private var programmeSection: some View {
        if let programme {
            VStack(alignment: .leading, spacing: 12) {
                HStack(alignment: .firstTextBaseline, spacing: 16) {
                    VStack(alignment: .leading, spacing: 3) {
                        Text(programme.showTitle)
                            .font(DenPodTheme.headingFont)
                            .foregroundStyle(DenPodTheme.ink)

                        Text(programmeSummary(programme))
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }

                    Spacer(minLength: 16)

                    Button {
                        saveM3U(programme)
                    } label: {
                        Text("Save M3U…")
                            .font(DenPodTheme.infoFont)
                    }
                    .buttonStyle(.glass)

                    Button {
                        addToPlaylists(programme)
                    } label: {
                        Text("Add to Playlists")
                            .font(DenPodTheme.infoFont)
                    }
                    .buttonStyle(.glass)
                }

                if !programme.themeDescription.isEmpty {
                    Text(programme.themeDescription)
                        .font(DenPodTheme.bodySerifFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .fixedSize(horizontal: false, vertical: true)
                }

                VStack(alignment: .leading, spacing: 6) {
                    Text("Transcript")
                        .font(DenPodTheme.nameFont)
                        .foregroundStyle(DenPodTheme.ink)

                    Text(programme.scriptTranscript())
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .lineSpacing(3)
                        .textSelection(.enabled)
                        .fixedSize(horizontal: false, vertical: true)
                }
                .padding(.top, 4)
            }
            .padding(.horizontal, 28)
            .padding(.vertical, 18)
            .frame(maxWidth: .infinity, alignment: .leading)
            .denPodBlockHairline()
        } else {
            VStack(alignment: .leading, spacing: 6) {
                Text("No programme yet")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)

                Text("Choose a title, theme and running time, then build the programme. Its transcript and playlist appear here.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .padding(.horizontal, 28)
            .padding(.vertical, 22)
            .frame(maxWidth: .infinity, alignment: .leading)
        }
    }

    private func programmeSummary(_ programme: RadioProgramme) -> String {
        let musicCount = programme.segments.filter { $0.kind == .musicTrack }.count
        let spokenCount = programme.segments.filter { $0.kind != .musicTrack }.count
        return "\(DiscoverFormat.clock(seconds: programme.totalDurationSeconds)) · "
            + "\(DiscoverFormat.countText(musicCount, singular: "track")) · "
            + "\(DiscoverFormat.countText(spokenCount, singular: "spoken segment"))"
    }

    private func buildProgramme() {
        guard !isBuilding else { return }
        isBuilding = true
        statusMessage = nil
        let tracks = store.libraryTracks
        let loadedInfos = infos
        let title = showTitle
        let theme = themeDescription
        let minutes = targetMinutes
        let jingles = includeJingles

        Task { @MainActor in
            defer { isBuilding = false }
            var inputs: [RadioTrackInput] = []
            inputs.reserveCapacity(tracks.count)
            for track in tracks {
                if Task.isCancelled { return }
                let info = loadedInfos[track.contentHash]
                let profile = await store.sonicDNA(for: track)
                let fallbackName = URL(fileURLWithPath: track.path)
                    .deletingPathExtension().lastPathComponent
                let titleText = info?.displayTitle
                    ?? (fallbackName.isEmpty ? track.path : fallbackName)
                inputs.append(RadioTrackInput(
                    hash: profile?.hash ?? track.contentHash.contentHashLow,
                    hashHex: track.contentHash.hex,
                    title: titleText,
                    artist: info?.artist ?? "",
                    album: info?.album ?? "",
                    year: nil,
                    path: track.path,
                    durationSeconds: info?.durationSeconds ?? 0,
                    dna: profile,
                    editorialNote: nil
                ))
            }

            let built = DenPodRadio.buildProgramme(
                title: title,
                theme: theme,
                tracks: inputs,
                targetMinutes: minutes,
                includeJingles: jingles
            )
            programme = built
            if built.segments.isEmpty {
                statusMessage = "No tracks fit in that running time."
            } else {
                statusMessage = "Built \"\(built.showTitle)\" — \(DiscoverFormat.countText(built.segments.count, singular: "segment")), \(DiscoverFormat.clock(seconds: built.totalDurationSeconds))."
            }
        }
    }

    private func saveM3U(_ programme: RadioProgramme) {
        let text = programme.exportM3U()
        let panel = NSSavePanel()
        panel.title = "Save Radio Playlist"
        panel.prompt = "Save M3U"
        panel.canCreateDirectories = true
        let stem = DiscoverFormat.safeName(programme.showTitle, fallback: "DenPod Radio")
        panel.nameFieldStringValue = "\(stem).m3u"
        if let type = UTType(filenameExtension: "m3u") {
            panel.allowedContentTypes = [type]
        } else {
            panel.allowedContentTypes = [.plainText]
        }
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            try Data(text.utf8).write(to: url, options: .atomic)
            statusMessage = "Saved \(url.lastPathComponent)."
        } catch {
            statusMessage = "Could not save the M3U: \(error.localizedDescription)"
        }
    }

    private func addToPlaylists(_ programme: RadioProgramme) {
        let paths = programme.segments.compactMap { segment -> String? in
            guard segment.kind == .musicTrack else { return nil }
            return segment.trackPath
        }
        guard !paths.isEmpty else {
            statusMessage = "The programme has no music tracks to add."
            return
        }
        let name = DiscoverFormat.safeName(programme.showTitle, fallback: "DenPod Radio")
        let alreadyExists = store.playlists.contains {
            $0.name.caseInsensitiveCompare(name) == .orderedSame
        }
        store.addPlaylist(name: name, trackPaths: paths)
        if alreadyExists {
            statusMessage = "A playlist named \"\(name)\" already exists."
        } else if store.playlists.contains(where: { $0.name == name }) {
            statusMessage = "Added \"\(name)\" to your playlists with \(paths.count) tracks."
        } else {
            statusMessage = "Could not add the playlist."
        }
    }
}

// MARK: - Digital Box Sets & Musical X-Ray

private struct XRayPersonSummary: Identifiable {
    let person: String
    let recordingCount: Int
    let roles: [CreditRole]

    var id: String { person }
}

private struct BoxSetsXRayStudioView: View {
    private enum Subsection: String, CaseIterable, Identifiable {
        case boxSets
        case xRay

        var id: String { rawValue }

        var title: String {
            switch self {
            case .boxSets: return "Digital Box Sets"
            case .xRay: return "Musical X-Ray"
            }
        }
    }

    @Environment(CompanionStore.self) private var store
    let infos: [ContentHash: DiscoverTrackInfo]

    private let boxSetStore = DigitalBoxSetStore()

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

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                subsectionPicker

                if subsection == .boxSets {
                    boxSetsContent
                } else {
                    xRayContent
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .task {
            reloadBoxSets()
        }
        .task(id: infos.count) {
            ensureCreditTrackSelection()
        }
    }

    private var subsectionPicker: some View {
        Picker("Box sets or X-Ray", selection: $subsection) {
            ForEach(Subsection.allCases) { item in
                Text(item.title).tag(item)
            }
        }
        .pickerStyle(.segmented)
        .labelsHidden()
        .frame(maxWidth: 360, alignment: .leading)
        .padding(.horizontal, 28)
        .padding(.top, 14)
        .padding(.bottom, 12)
        .denPodBlockHairline()
    }

    // MARK: Box sets

    @ViewBuilder
    private var boxSetsContent: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Digital Box Sets")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Curated collections of an artist's albums, demos, live recordings, interviews and extras. Sets are stored as plain JSON on this Mac and export as clean M3U playlists.")
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.top, 18)
        .padding(.bottom, 14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()

        createBoxSetSection
        boxSetListSection

        if let boxSet = boxSets.first(where: { $0.id == selectedBoxSetID }) {
            boxSetDetail(boxSet)
        }

        if let statusMessage {
            Text(statusMessage)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
                .padding(.horizontal, 28)
                .padding(.bottom, 18)
        }
    }

    private var createBoxSetSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("New Box Set from Library")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            HStack(alignment: .bottom, spacing: 12) {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Title")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    TextField("Box set title", text: $newBoxTitle)
                        .discoverInputField()
                        .frame(width: 220)
                }

                VStack(alignment: .leading, spacing: 4) {
                    Text("Artist (optional)")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    TextField("Filter by artist", text: $newBoxArtist)
                        .discoverInputField()
                        .frame(width: 220)
                }

                Button {
                    createBoxSet()
                } label: {
                    Text("Create")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(store.libraryTracks.isEmpty)
            }

            Text("Matching music tracks are grouped by album into studio-album sections.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var boxSetListSection: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .firstTextBaseline) {
                Text("Saved Box Sets")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                Spacer(minLength: 12)
                Text(DiscoverFormat.countText(boxSets.count, singular: "box set"))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            if boxSets.isEmpty {
                Text("No box sets yet. Create one from your library above.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                ForEach(boxSets) { boxSet in
                    boxSetRow(boxSet)
                }
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func boxSetRow(_ boxSet: DigitalBoxSet) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Button {
                selectedBoxSetID = boxSet.id
            } label: {
                VStack(alignment: .leading, spacing: 2) {
                    Text(boxSet.title)
                        .font(DenPodTheme.nameFont)
                        .lineLimit(1)
                    Text("\(boxSet.artist) · \(DiscoverFormat.countText(boxSet.items.count, singular: "item"))")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .buttonStyle(.plain)
            .denPodSelectionMark(
                isSelected: selectedBoxSetID == boxSet.id,
                accent: store.accent.color
            )

            Button {
                deleteBoxSet(boxSet)
            } label: {
                Text("Delete")
                    .font(DenPodTheme.infoFont)
            }
            .buttonStyle(.glass)
            .controlSize(.small)
        }
        .padding(.vertical, 6)
    }

    private func boxSetDetail(_ boxSet: DigitalBoxSet) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .firstTextBaseline, spacing: 16) {
                VStack(alignment: .leading, spacing: 3) {
                    Text(boxSet.title)
                        .font(DenPodTheme.headingFont)
                        .foregroundStyle(DenPodTheme.ink)

                    Text(boxSet.artist + (boxSet.era.map { " · \($0)" } ?? ""))
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                }

                Spacer(minLength: 16)

                Button {
                    exportBoxSet(boxSet)
                } label: {
                    Text("Export M3U…")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
            }

            if !boxSet.description.isEmpty {
                Text(boxSet.description)
                    .font(DenPodTheme.bodySerifFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .fixedSize(horizontal: false, vertical: true)
            }

            if !boxSet.sectionCounts.isEmpty {
                Text(boxSetSectionSummary(boxSet))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            if boxSet.items.isEmpty {
                Text("This box set has no items yet.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                ForEach(boxSet.items) { item in
                    boxSetItemRow(item)
                }
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func boxSetSectionSummary(_ boxSet: DigitalBoxSet) -> String {
        let counts = boxSet.sectionCounts
        let parts: [String] = BoxSetItemKind.allCases.compactMap { kind in
            guard let count = counts[kind], count > 0 else { return nil }
            return "\(count) \(kind.displayName.lowercased())\(count == 1 ? "" : "s")"
        }
        return parts.joined(separator: " · ")
    }

    private func boxSetItemSubtitle(_ item: BoxSetItem) -> String? {
        let parts = [item.subtitle, item.year.map(String.init)]
            .compactMap { $0 }
            .filter { !$0.isEmpty }
        return parts.isEmpty ? nil : parts.joined(separator: " · ")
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

                if let subtitle = boxSetItemSubtitle(item) {
                    Text(subtitle)
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }
            }

            Spacer(minLength: 12)

            if item.kind.carriesAudio {
                Text(DiscoverFormat.countText(item.trackHashes.count, singular: "track"))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        }
        .padding(.vertical, 4)
    }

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
        let title = newBoxTitle.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !title.isEmpty else {
            statusMessage = "Enter a title for the box set."
            return
        }
        let artistQuery = newBoxArtist.trimmingCharacters(in: .whitespacesAndNewlines)
        let library = store.libraryTracks
        guard !library.isEmpty else {
            statusMessage = "Your library is empty."
            return
        }

        var byAlbum: [String: [Track]] = [:]
        for track in library where track.kind == .music {
            let info = infos[track.contentHash]
            let artist = info?.artist ?? ""
            if !artistQuery.isEmpty,
               !artist.localizedCaseInsensitiveContains(artistQuery) {
                continue
            }
            let album = info?.albumValue ?? "Singles & Unfiled"
            byAlbum[album, default: []].append(track)
        }

        let items: [BoxSetItem] = byAlbum.keys.sorted().compactMap { album in
            guard let tracks = byAlbum[album], !tracks.isEmpty else { return nil }
            return BoxSetItem(
                id: UUID().uuidString,
                kind: .studioAlbum,
                title: album,
                subtitle: artistQuery.isEmpty ? nil : artistQuery,
                year: nil,
                trackHashes: tracks.map { $0.contentHash.hex },
                assetRelativePath: nil,
                noteText: nil
            )
        }
        guard !items.isEmpty else {
            statusMessage = "No music tracks match that artist."
            return
        }

        let boxSet = DigitalBoxSet(
            id: UUID().uuidString,
            title: title,
            artist: artistQuery.isEmpty ? "Various Artists" : artistQuery,
            era: nil,
            description: "Assembled from the current library.",
            coverAssetPath: nil,
            items: items
        )
        do {
            try boxSetStore.save(boxSet)
            reloadBoxSets()
            selectedBoxSetID = boxSet.id
            newBoxTitle = ""
            newBoxArtist = ""
            statusMessage = "Saved box set \"\(title)\" with \(DiscoverFormat.countText(items.count, singular: "album section"))."
        } catch {
            statusMessage = "Could not save the box set: \(error.localizedDescription)"
        }
    }

    private func deleteBoxSet(_ boxSet: DigitalBoxSet) {
        do {
            try boxSetStore.delete(id: boxSet.id)
            reloadBoxSets()
            if selectedBoxSetID == boxSet.id {
                selectedBoxSetID = boxSets.first?.id
            }
            statusMessage = "Deleted \"\(boxSet.title)\"."
        } catch {
            statusMessage = "Could not delete the box set: \(error.localizedDescription)"
        }
    }

    private func exportBoxSet(_ boxSet: DigitalBoxSet) {
        var pathByHash: [String: String] = [:]
        for track in store.libraryTracks {
            pathByHash[track.contentHash.hex] = track.path
        }
        let playlistText = boxSetStore.exportDevicePlaylist(boxSet) { hash in
            pathByHash[hash.lowercased()]
        }
        let resolvedLines = playlistText.split(separator: "\n").filter {
            !$0.isEmpty && !$0.hasPrefix("#")
        }
        guard !resolvedLines.isEmpty else {
            statusMessage = "No tracks in \"\(boxSet.title)\" are in the current library."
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
            statusMessage = "Could not export the playlist: \(error.localizedDescription)"
        }
    }

    // MARK: Musical X-Ray

    private var xrayIndex: MusicalXRayIndex {
        MusicalXRayIndex(records: creditRecords)
    }

    private var xrayPeople: [XRayPersonSummary] {
        xrayIndex.allPeople().map { entry in
            XRayPersonSummary(
                person: entry.person,
                recordingCount: entry.recordingCount,
                roles: entry.roles
            )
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
        VStack(alignment: .leading, spacing: 4) {
            Text("Musical X-Ray")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Who played what on each recording. Add credits from your library, then browse credited people, their recordings and their collaborators.")
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.top, 18)
        .padding(.bottom, 14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()

        addCreditSection
        xRayPeopleSection

        if let selectedPerson {
            xRayDetailSection(person: selectedPerson)
        }

        if let statusMessage {
            Text(statusMessage)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
                .padding(.horizontal, 28)
                .padding(.bottom, 18)
        }
    }

    private var addCreditSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Add a Credit")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            if orderedTracks.isEmpty {
                Text("Add music to your library to record credits against a track.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Track")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    Picker("Credit track", selection: $creditTrackHash) {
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

                HStack(alignment: .bottom, spacing: 12) {
                    VStack(alignment: .leading, spacing: 4) {
                        Text("Person")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                        TextField("Name", text: $creditPerson)
                            .discoverInputField()
                            .frame(width: 200)
                    }

                    VStack(alignment: .leading, spacing: 4) {
                        Text("Role")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                        Picker("Role", selection: $creditRole) {
                            ForEach(CreditRole.allCases, id: \.self) { role in
                                Text(role.displayName).tag(role)
                            }
                        }
                        .labelsHidden()
                        .pickerStyle(.menu)
                        .frame(width: 180, alignment: .leading)
                    }

                    VStack(alignment: .leading, spacing: 4) {
                        Text("Detail (optional)")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                        TextField("e.g. baritone saxophone", text: $creditDetail)
                            .discoverInputField()
                            .frame(width: 220)
                    }
                }

                Button {
                    addCredit()
                } label: {
                    Text("Add Credit")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(creditTrackHash == nil)
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    @ViewBuilder
    private var xRayPeopleSection: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .firstTextBaseline) {
                Text("Credited People")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                Spacer(minLength: 12)
                Text(DiscoverFormat.countText(xrayPeople.count, singular: "person"))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            if xrayPeople.isEmpty {
                Text("No credits recorded yet. Add one above from your library.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            } else {
                ForEach(xrayPeople) { summary in
                    Button {
                        selectedPerson = summary.person
                    } label: {
                        HStack(alignment: .firstTextBaseline, spacing: 12) {
                            VStack(alignment: .leading, spacing: 2) {
                                Text(summary.person)
                                    .font(DenPodTheme.nameFont)
                                    .lineLimit(1)
                                Text(summary.roles.map(\.displayName).joined(separator: ", "))
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                                    .lineLimit(1)
                            }
                            Spacer(minLength: 12)
                            Text(DiscoverFormat.countText(summary.recordingCount, singular: "recording"))
                                .font(DenPodTheme.metaFont)
                                .foregroundStyle(DenPodTheme.muted)
                        }
                        .padding(.vertical, 5)
                    }
                    .buttonStyle(.plain)
                    .denPodSelectionMark(
                        isSelected: selectedPerson == summary.person,
                        accent: store.accent.color
                    )
                }
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func xRayDetailSection(person: String) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(person)
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            VStack(alignment: .leading, spacing: 6) {
                Text("Recordings")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                if selectedPersonRecordings.isEmpty {
                    Text("No recordings found for this person.")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                } else {
                    ForEach(selectedPersonRecordings, id: \.contentHashHex) { record in
                        VStack(alignment: .leading, spacing: 2) {
                            Text(record.title)
                                .font(DenPodTheme.infoFont)
                                .foregroundStyle(DenPodTheme.ink)
                            Text([record.artist, record.album]
                                .filter { !$0.isEmpty }
                                .joined(separator: " — "))
                                .font(DenPodTheme.metaFont)
                                .foregroundStyle(DenPodTheme.muted)
                            Text(record.credits.map { credit in
                                "\(credit.person) — \(credit.role.displayName)"
                            }.joined(separator: " · "))
                                .font(DenPodTheme.metaFont)
                                .foregroundStyle(DenPodTheme.muted)
                                .fixedSize(horizontal: false, vertical: true)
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
                    Text("No shared recordings with another credited person yet.")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                } else {
                    ForEach(Array(selectedPersonCollaborators.enumerated()), id: \.offset) { _, collaborator in
                        HStack(alignment: .firstTextBaseline, spacing: 12) {
                            Text(collaborator.person)
                                .font(DenPodTheme.infoFont)
                                .foregroundStyle(DenPodTheme.ink)
                            Spacer(minLength: 12)
                            Text("\(DiscoverFormat.countText(collaborator.sharedRecordings, singular: "shared recording"))")
                                .font(DenPodTheme.metaFont)
                                .foregroundStyle(DenPodTheme.muted)
                        }
                        .padding(.vertical, 2)
                    }
                }
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func trackLabel(_ info: DiscoverTrackInfo) -> String {
        let artist = info.artist.trimmingCharacters(in: .whitespacesAndNewlines)
        return artist.isEmpty ? info.displayTitle : "\(info.displayTitle) — \(artist)"
    }

    private func ensureCreditTrackSelection() {
        if let creditTrackHash, infos[creditTrackHash] == nil {
            self.creditTrackHash = orderedTracks.first?.track.contentHash
        } else if creditTrackHash == nil {
            creditTrackHash = orderedTracks.first?.track.contentHash
        }
    }

    private func addCredit() {
        guard let hash = creditTrackHash, let info = infos[hash] else {
            statusMessage = "Choose a track first."
            return
        }
        let person = creditPerson.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !person.isEmpty else {
            statusMessage = "Enter a credited person's name."
            return
        }
        let detail = creditDetail.trimmingCharacters(in: .whitespacesAndNewlines)
        let credit = TrackCredit(
            person: person,
            role: creditRole,
            detail: detail.isEmpty ? nil : detail
        )
        let hashHex = hash.hex

        if let index = creditRecords.firstIndex(where: {
            $0.contentHashHex.lowercased() == hashHex.lowercased()
        }) {
            var credits = creditRecords[index].credits
            let duplicate = credits.contains { existing in
                existing.person.caseInsensitiveCompare(person) == .orderedSame
                    && existing.role == creditRole
                    && (existing.detail ?? "") == (credit.detail ?? "")
            }
            if duplicate {
                statusMessage = "That credit is already recorded."
                return
            }
            credits.append(credit)
            creditRecords[index] = TrackCreditsRecord(
                contentHashHex: hashHex,
                title: info.displayTitle,
                artist: info.artist,
                album: info.album,
                credits: credits
            )
        } else {
            creditRecords.append(TrackCreditsRecord(
                contentHashHex: hashHex,
                title: info.displayTitle,
                artist: info.artist,
                album: info.album,
                credits: [credit]
            ))
        }

        statusMessage = "Added \(person) — \(creditRole.displayName) to \"\(info.displayTitle)\"."
        creditPerson = ""
        creditDetail = ""
        if selectedPerson == nil {
            selectedPerson = person
        }
    }
}
