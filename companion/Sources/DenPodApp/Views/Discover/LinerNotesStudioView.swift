// DenPod companion — Personal Liner Notes.
//
// A small, permanent story attached to an album or a track: where it was
// bought, who introduced it, or why it matters. Notes are never evicted and
// only live in the companion's local store.

import Foundation
import SwiftUI
import DenPodCompanion

struct LinerNotesStudioView: View {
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
    let isLoadingLibrary: Bool

    private var noteStore: PersonalLinerNotesStore { store.personalLinerNotesStore }

    @State private var subjectKind: SubjectKind = .track
    @State private var selectedTrackHash: ContentHash?
    @State private var selectedAlbumID: String?
    @State private var story = ""
    @State private var acquiredAt = ""
    @State private var introducedBy = ""
    @State private var notes: [PersonalLinerNote] = []
    @State private var statusMessage: String?
    /// DJ3: the subject whose note is loaded in the editor. Reloads only when
    /// the subject identity changes, so an infos refresh never overwrites an
    /// unsaved draft.
    @State private var loadedSubject: LinerNoteSubject?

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
                DiscoverIntro(
                    title: "Personal Liner Notes",
                    subtitle: "A permanent story attached to an album or a track: where it was bought, who introduced it, or why it matters. Notes are never evicted."
                )
                editor
                savedNotes
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .task(id: infos.count) {
            // DJ3: refresh the list and selections only — never reload the
            // editor behind the person's back on an infos-only change.
            reloadNotes()
            ensureSelections()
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

    private var editor: some View {
        DiscoverBlock(spacing: 12) {
            DiscoverBlockHeader(title: "Write a Note")

            Picker("Note subject", selection: $subjectKind) {
                ForEach(SubjectKind.allCases) { kind in
                    Text(kind.title).tag(kind)
                }
            }
            .pickerStyle(.segmented)
            .labelsHidden()
            .frame(maxWidth: 220, alignment: .leading)
            .accessibilityLabel("Note subject")

            if subjectKind == .track {
                if orderedTracks.isEmpty {
                    DiscoverStatusNote(message: "Add music to your library to choose a track.")
                } else {
                    DiscoverTrackPicker(
                        label: "Track",
                        selection: $selectedTrackHash,
                        tracks: orderedTracks,
                        maxWidth: 460,
                        filterable: true
                    )
                }
            } else {
                if isLoadingLibrary {
                    DiscoverStatusNote(message: "Reading your library’s tags and durations…")
                } else if albums.isEmpty {
                    DiscoverStatusNote(message: "No tagged albums in your library yet.")
                } else {
                    DiscoverField("Album") {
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
                        .accessibilityLabel("Album")
                    }
                }
            }

            DiscoverField("Story") {
                DiscoverTextArea(
                    placeholder: "Where does it come from? Why does it matter?",
                    text: $story
                )
            }

            HStack(alignment: .top, spacing: 16) {
                DiscoverField("Acquired") {
                    TextField("Record shop, year…", text: $acquiredAt)
                        .discoverInputField()
                        .frame(maxWidth: 240)
                }
                DiscoverField("Introduced by") {
                    TextField("Who shared it?", text: $introducedBy)
                        .discoverInputField()
                        .frame(maxWidth: 240)
                }
            }

            DiscoverActionFooter(note: statusMessage) {
                DiscoverActionButton(title: "Save Liner Note",
                                     systemImage: "square.and.pencil",
                                     action: saveNote)
                    .disabled(currentSubject == nil)
            }
        }
    }

    private var savedNotes: some View {
        DiscoverBlock(spacing: 12) {
            DiscoverBlockHeader(title: "Saved Notes") {
                DiscoverMetaText(DiscoverFormat.countText(notes.count, singular: "note"))
            }

            if notes.isEmpty {
                DiscoverEmptyState(
                    title: "No liner notes yet",
                    message: "Choose a track or album above and write its story."
                )
            } else {
                ForEach(notes, id: \.subject) { note in
                    noteRow(note)
                }
            }
        }
    }

    private func noteRow(_ note: PersonalLinerNote) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack(alignment: .firstTextBaseline) {
                Text(subjectTitle(note.subject))
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)

                Spacer(minLength: 12)

                DiscoverActionButton(title: "Delete", small: true) {
                    deleteNote(note)
                }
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

    private func loadSelectedNote(force: Bool = false) {
        guard let subject = currentSubject else {
            loadedSubject = nil
            story = ""
            acquiredAt = ""
            introducedBy = ""
            return
        }
        // DJ3: same subject already loaded — keep the person's draft untouched.
        guard force || subject != loadedSubject else { return }
        loadedSubject = subject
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
            statusMessage = "Couldn’t save the note: \(error.localizedDescription)"
        }
    }

    private func deleteNote(_ note: PersonalLinerNote) {
        if noteStore.delete(for: note.subject) {
            notes = noteStore.allNotes()
            if currentSubject == note.subject {
                loadSelectedNote(force: true)
            }
            statusMessage = "Deleted the liner note."
        } else {
            statusMessage = "That note was already gone."
        }
    }
}
