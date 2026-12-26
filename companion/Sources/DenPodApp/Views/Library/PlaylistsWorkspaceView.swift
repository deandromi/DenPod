// DenPod companion — the playlists workspace.
//
// Playlists live on the device as `/Playlists/*.m3u`; the Mac edits and imports
// them and the sync writes them. Inputs are flat inline lines, never rounded
// boxes, so the workspace follows §5's museum wall like the rest of the
// library.

import SwiftUI
import AppKit
import UniformTypeIdentifiers
import DenPodCompanion

struct PlaylistsWorkspaceView: View {
    @Environment(CompanionStore.self) private var store
    @Binding var importError: String?
    @Binding var operationNotice: String?

    @State private var newPlaylistName = ""
    @State private var selectedPlaylistID: String?
    @State private var isRenamingPlaylist = false
    @State private var renamePlaylistText = ""

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            HStack(spacing: 10) {
                DenPodInlineField("New playlist name", text: $newPlaylistName)
                    .frame(maxWidth: 260)

                Button("Create Playlist") {
                    createPlaylist()
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(newPlaylistName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)

                Button {
                    presentImportPlaylistPanel()
                } label: {
                    Label("Import M3U…", systemImage: "square.and.arrow.down")
                }
                .buttonStyle(.glass)

                Spacer()

                if store.settingsAndPlaylistsDirty {
                    Label("Unsaved changes", systemImage: "exclamationmark.circle")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .help("Settings and playlist edits are written on the next sync.")
                }
            }
            .padding(.horizontal, 28)
            .padding(.vertical, 14)

            if store.playlists.isEmpty {
                emptyPlaylistsState
            } else {
                HStack(spacing: 0) {
                    playlistSidebar
                        .frame(width: 220)
                    Divider()
                    playlistEditor
                        .frame(maxWidth: .infinity, maxHeight: .infinity,
                               alignment: .topLeading)
                }
            }
        }
        .onAppear {
            if selectedPlaylistID == nil {
                selectedPlaylistID = store.playlists.first?.id
            }
        }
        .onChange(of: store.playlists) { _, newPlaylists in
            if !newPlaylists.contains(where: { $0.id == selectedPlaylistID }) {
                selectedPlaylistID = newPlaylists.first?.id
            }
        }
    }

    private var effectivePlaylist: DenPodPlaylist? {
        if let selectedPlaylistID,
           let selected = store.playlists.first(where: { $0.id == selectedPlaylistID }) {
            return selected
        }
        return store.playlists.first
    }

    private var emptyPlaylistsState: some View {
        VStack(spacing: 10) {
            Text("No playlists yet")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Create one above or import an .m3u file. Playlists sync to /Playlists/*.m3u on the DenPod.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .multilineTextAlignment(.center)
                .frame(maxWidth: 420)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .padding(40)
    }

    private var playlistSidebar: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 2) {
                ForEach(store.playlists) { playlist in
                    let isSelected = effectivePlaylist?.id == playlist.id
                    Button {
                        selectedPlaylistID = playlist.id
                        isRenamingPlaylist = false
                        operationNotice = nil
                    } label: {
                        HStack(spacing: 8) {
                            Rectangle()
                                .fill(isSelected ? store.accent.color : Color.clear)
                                .frame(width: 3)
                            VStack(alignment: .leading, spacing: 2) {
                                Text(playlist.name)
                                    .font(DenPodTheme.nameFont)
                                    .foregroundStyle(isSelected
                                                     ? store.accent.color
                                                     : DenPodTheme.ink)
                                    .lineLimit(1)
                                Text(denPodCountText(playlist.trackPaths.count,
                                                     singular: "track"))
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                            }
                            Spacer(minLength: 4)
                        }
                        .padding(.vertical, 6)
                        .contentShape(Rectangle())
                    }
                    .buttonStyle(.plain)
                }
            }
            .padding(.vertical, 10)
            .padding(.horizontal, 8)
        }
    }

    @ViewBuilder
    private var playlistEditor: some View {
        if let playlist = effectivePlaylist {
            playlistEditorBody(playlist)
        } else {
            Text("Select a playlist")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
        }
    }

    private func playlistEditorBody(_ playlist: DenPodPlaylist) -> some View {
        let availablePaths = availablePlaylistPaths(for: playlist)

        return VStack(alignment: .leading, spacing: 12) {
            HStack(alignment: .center, spacing: 10) {
                if isRenamingPlaylist {
                    DenPodInlineField("Playlist name", text: $renamePlaylistText)
                        .frame(maxWidth: 240)
                    Button("Save") {
                        commitPlaylistRename(playlist)
                    }
                    .buttonStyle(.glassProminent)
                    .tint(store.accent.color)
                    .disabled(renamePlaylistText.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                    Button("Cancel") {
                        isRenamingPlaylist = false
                    }
                    .buttonStyle(.glass)
                } else {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(playlist.name)
                            .font(DenPodTheme.headingFont)
                            .foregroundStyle(DenPodTheme.ink)
                        Text(denPodCountText(playlist.trackPaths.count, singular: "track"))
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                    Spacer()
                    Button("Rename") {
                        renamePlaylistText = playlist.name
                        isRenamingPlaylist = true
                    }
                    .buttonStyle(.glass)

                    Button {
                        presentExportPlaylistPanel(playlist)
                    } label: {
                        Label("Export M3U…", systemImage: "square.and.arrow.up")
                    }
                    .buttonStyle(.glass)

                    Button("Delete", role: .destructive) {
                        deletePlaylist(playlist)
                    }
                    .buttonStyle(.glass)
                }
            }

            HStack(spacing: 10) {
                Menu {
                    if availablePaths.isEmpty {
                        Text("No tracks available")
                    } else {
                        ForEach(availablePaths, id: \.self) { path in
                            Button(path) {
                                store.addTrack(path, toPlaylistID: playlist.id)
                            }
                        }
                    }
                } label: {
                    Label("Add Track", systemImage: "plus")
                }
                .buttonStyle(.glass)
                .disabled(availablePaths.isEmpty)

                Spacer()

                if store.settingsAndPlaylistsDirty {
                    Text("Unsaved edits — sync to write settings and playlists to the device.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
            }

            if playlist.trackPaths.isEmpty {
                Text("Empty playlist. Use Add Track or import an M3U file.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .padding(.top, 8)
                Spacer()
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 4) {
                        ForEach(Array(playlist.trackPaths.enumerated()), id: \.offset) { index, path in
                            playlistTrackRow(playlist: playlist, index: index, path: path)
                        }
                    }
                    .padding(.bottom, 12)
                }
            }
        }
        .padding(18)
    }

    private func availablePlaylistPaths(for playlist: DenPodPlaylist) -> [String] {
        let existing = Set(playlist.trackPaths.map { SyncPlanner.foldedDevicePath($0) })
        return Array(Set(store.libraryTracks.map(\.path)))
            .filter { !existing.contains(SyncPlanner.foldedDevicePath($0)) }
            .sorted()
    }

    private func playlistTrackRow(playlist: DenPodPlaylist, index: Int,
                                  path: String) -> some View {
        HStack(spacing: 8) {
            VStack(alignment: .leading, spacing: 2) {
                Text(URL(fileURLWithPath: path).deletingPathExtension().lastPathComponent)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)
                Text(path)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
                    .truncationMode(.middle)
            }

            Spacer(minLength: 8)

            Button {
                store.moveTrack(inPlaylistID: playlist.id, from: index, to: index - 1)
            } label: {
                Image(systemName: "arrow.up")
            }
            .buttonStyle(.plain)
            .disabled(index == 0)
            .help("Move track up")

            Button {
                store.moveTrack(inPlaylistID: playlist.id, from: index, to: index + 1)
            } label: {
                Image(systemName: "arrow.down")
            }
            .buttonStyle(.plain)
            .disabled(index >= playlist.trackPaths.count - 1)
            .help("Move track down")

            Button {
                store.removeTrack(at: index, fromPlaylistID: playlist.id)
            } label: {
                Image(systemName: "minus.circle")
            }
            .buttonStyle(.plain)
            .help("Remove track from playlist")
        }
        .padding(.vertical, 4)
    }

    private func createPlaylist() {
        let name = newPlaylistName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !name.isEmpty else { return }
        importError = nil
        operationNotice = nil
        store.addPlaylist(name: name)
        if let created = store.playlists.first(where: {
            $0.name.caseInsensitiveCompare(name) == .orderedSame
        }) {
            selectedPlaylistID = created.id
            operationNotice = "Created playlist \(created.name)."
        } else {
            importError = "A playlist named \(name) already exists or the name is invalid."
        }
        newPlaylistName = ""
    }

    private func commitPlaylistRename(_ playlist: DenPodPlaylist) {
        let newName = renamePlaylistText.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !newName.isEmpty else {
            importError = "Enter a playlist name."
            return
        }
        if newName == playlist.name {
            isRenamingPlaylist = false
            return
        }
        importError = nil
        operationNotice = nil
        let before = store.playlists
        let result = store.renamePlaylist(id: playlist.id, to: newName)
        let after = store.playlists
        if after != before {
            if let renamed = after.first(where: {
                $0.name.caseInsensitiveCompare(newName) == .orderedSame
            }) {
                selectedPlaylistID = renamed.id
            }
            isRenamingPlaylist = false
            operationNotice = "Renamed playlist to \(newName)."
        } else {
            importError = result.flatMap { $0.isEmpty ? nil : $0 }
                ?? "Could not rename playlist to \(newName)."
        }
    }

    private func deletePlaylist(_ playlist: DenPodPlaylist) {
        store.deletePlaylist(id: playlist.id)
        if selectedPlaylistID == playlist.id {
            selectedPlaylistID = store.playlists.first?.id
        }
        isRenamingPlaylist = false
        operationNotice = "Deleted playlist \(playlist.name)."
    }

    @MainActor
    private func presentImportPlaylistPanel() {
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = false
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        var types: [UTType] = []
        for ext in ["m3u", "m3u8"] {
            if let type = UTType(filenameExtension: ext) {
                types.append(type)
            }
        }
        if types.isEmpty { types = [.plainText] }
        panel.allowedContentTypes = types
        panel.prompt = "Import Playlist"
        panel.message = "Choose an .m3u or .m3u8 playlist to import."
        guard panel.runModal() == .OK, let url = panel.url else { return }
        importError = nil
        operationNotice = nil
        let before = store.playlists
        let result = store.importPlaylistM3U(from: url)
        let after = store.playlists
        let expectedName = url.deletingPathExtension().lastPathComponent
        if after != before {
            let imported = after.first(where: {
                $0.name.caseInsensitiveCompare(expectedName) == .orderedSame
            }) ?? after.first(where: { !before.contains($0) })
            if let imported {
                selectedPlaylistID = imported.id
                operationNotice = "Imported \(imported.name)."
            } else {
                operationNotice = "Imported playlist."
            }
        } else if let result, !result.isEmpty {
            importError = result
        } else {
            importError = "No playlists were imported from \(url.lastPathComponent)."
        }
    }

    @MainActor
    private func presentExportPlaylistPanel(_ playlist: DenPodPlaylist) {
        guard let content = store.exportPlaylistM3U(id: playlist.id) else {
            importError = "Could not export playlist \(playlist.name)."
            return
        }
        let panel = NSSavePanel()
        if let type = UTType(filenameExtension: "m3u") {
            panel.allowedContentTypes = [type]
        } else {
            panel.allowedContentTypes = [.plainText]
        }
        panel.nameFieldStringValue = "\(playlist.name).m3u"
        panel.prompt = "Export M3U"
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            try content.write(to: url, atomically: true, encoding: .utf8)
            operationNotice = "Exported \(url.lastPathComponent)."
        } catch {
            importError = "Could not export playlist: \(error.localizedDescription)"
        }
    }
}
