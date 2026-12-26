// DenPod companion — Memory Pins.
//
// A pin is a place in a track a listener asked to keep. Device pins arrive in
// the state log; the companion keeps the richer copy (track facts, caption and
// timestamp) in `MemoryPinStore`. This view browses, searches, captions and
// deletes those pins, and can add a pin from the current library.

import Foundation
import SwiftUI
import DenPodCompanion

private struct MemoryPinRow: View {
    let pin: MemoryPin
    let accent: Color
    let onSaveCaption: (String?) -> Void
    let onDelete: () -> Void

    @State private var draftCaption: String

    init(pin: MemoryPin,
         accent: Color,
         onSaveCaption: @escaping (String?) -> Void,
         onDelete: @escaping () -> Void) {
        self.pin = pin
        self.accent = accent
        self.onSaveCaption = onSaveCaption
        self.onDelete = onDelete
        _draftCaption = State(initialValue: pin.caption ?? "")
    }

    private var normalizedDraft: String? {
        let trimmed = draftCaption.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? nil : trimmed
    }

    private var originalCaption: String? {
        let trimmed = (pin.caption ?? "").trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? nil : trimmed
    }

    private var hasChanges: Bool {
        normalizedDraft != originalCaption
    }

    private var subtitle: String {
        var parts: [String] = []
        let artist = pin.artist.trimmingCharacters(in: .whitespacesAndNewlines)
        if !artist.isEmpty { parts.append(artist) }
        if let album = pin.album?.trimmingCharacters(in: .whitespacesAndNewlines),
           !album.isEmpty {
            parts.append(album)
        }
        if pin.isSpoken { parts.append("Spoken") }
        return parts.joined(separator: " — ")
    }

    var body: some View {
        HStack(alignment: .top, spacing: 14) {
            Text(pin.formattedPosition)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(accent)
                .monospacedDigit()
                .frame(width: 54, alignment: .trailing)

            VStack(alignment: .leading, spacing: 4) {
                Text(pin.trackTitle)
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(1)

                if !subtitle.isEmpty {
                    Text(subtitle)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .lineLimit(1)
                }

                HStack(spacing: 8) {
                    TextField("Add a caption…", text: $draftCaption)
                        .discoverInputField()
                        .frame(maxWidth: 360)
                        .onSubmit {
                            if hasChanges { onSaveCaption(normalizedDraft) }
                        }

                    Button {
                        onSaveCaption(normalizedDraft)
                    } label: {
                        Text("Save")
                            .font(DenPodTheme.infoFont)
                    }
                    .buttonStyle(.glass)
                    .controlSize(.small)
                    .disabled(!hasChanges)
                }

                Text("Kept \(DiscoverFormat.shortDate(unixSeconds: pin.createdAtUnixSeconds))")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }

            Spacer(minLength: 12)

            Button {
                onDelete()
            } label: {
                Text("Delete")
                    .font(DenPodTheme.infoFont)
            }
            .buttonStyle(.glass)
            .controlSize(.small)
            .help("Delete this memory pin")
            .accessibilityLabel("Delete pin at \(pin.formattedPosition)")
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 10)
        .onChange(of: pin.caption) { _, newValue in
            draftCaption = newValue ?? ""
        }
    }
}

public struct MemoryPinsView: View {
    @Environment(CompanionStore.self) private var store

    private var pinStore: MemoryPinStore { store.memoryPinStore }

    @State private var pins: [MemoryPin] = []
    @State private var infos: [ContentHash: DiscoverTrackInfo] = [:]
    @State private var searchText = ""
    @State private var selectedTrackHash: ContentHash?
    @State private var positionText = "0:00"
    @State private var captionText = ""
    @State private var isSpoken = false
    @State private var statusMessage: String?
    @State private var isLoadingPins = true

    public init() {}

    public var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                intro
                addPinSection
                pinsSection
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .background(DenPodTheme.canvas)
        .task {
            loadPins()
        }
        .task(id: store.libraryTracks) {
            await loadLibrary()
        }
    }

    // MARK: - Sections

    private var intro: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Memory Pins")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Places in a track you asked to keep. Pins stay on this Mac in a permanent store, with formatted timestamps and captions you can edit inline.")
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.top, 20)
        .padding(.bottom, 14)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private var orderedTracks: [DiscoverTrackInfo] {
        DiscoverLibrary.orderedTracks(store.libraryTracks, infos: infos)
    }

    private var addPinSection: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Add a Memory Pin")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)

            if orderedTracks.isEmpty {
                Text("Add music to your library to pin a moment from one of its tracks.")
                    .font(DenPodTheme.infoFont)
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

                HStack(alignment: .bottom, spacing: 12) {
                    VStack(alignment: .leading, spacing: 4) {
                        Text("Position (m:ss)")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                        TextField("3:42", text: $positionText)
                            .discoverInputField()
                            .frame(width: 110)
                            .accessibilityLabel("Pin position in minutes and seconds")
                    }

                    Toggle("Spoken track", isOn: $isSpoken)
                        .toggleStyle(.checkbox)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)

                    Spacer(minLength: 12)
                }

                VStack(alignment: .leading, spacing: 4) {
                    Text("Caption (optional)")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    TextField("Why this moment matters…", text: $captionText)
                        .discoverInputField()
                        .frame(maxWidth: 460)
                }

                Button {
                    addPin()
                } label: {
                    Text("Add Pin")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(selectedTrackHash == nil)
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

    private var pinsSection: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .firstTextBaseline) {
                Text("Kept Moments")
                    .font(DenPodTheme.nameFont)
                    .foregroundStyle(DenPodTheme.ink)

                Spacer(minLength: 12)

                Text(DiscoverFormat.countText(pins.count, singular: "pin"))
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
            .padding(.horizontal, 28)

            if !pins.isEmpty {
                searchField
            }

            if isLoadingPins {
                Text("Reading saved pins…")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .padding(.horizontal, 28)
                    .padding(.vertical, 10)
            } else if pins.isEmpty {
                Text("No memory pins yet. Mark a moment on your DenPod, or add one above from your library.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
                    .padding(.horizontal, 28)
                    .padding(.vertical, 10)
            } else if filteredPins.isEmpty {
                Text("No pins match that search. Clearing it brings every pin back.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .padding(.horizontal, 28)
                    .padding(.vertical, 10)
            } else {
                ForEach(filteredPins) { pin in
                    MemoryPinRow(
                        pin: pin,
                        accent: store.accent.color,
                        onSaveCaption: { caption in
                            saveCaption(for: pin, caption: caption)
                        },
                        onDelete: {
                            deletePin(pin)
                        }
                    )
                }
            }
        }
        .padding(.top, 18)
        .padding(.bottom, 24)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    private var searchField: some View {
        HStack(spacing: 8) {
            Image(systemName: "magnifyingglass")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .accessibilityHidden(true)

            TextField("Search pins", text: $searchText)
                .textFieldStyle(.plain)
                .font(DenPodTheme.infoFont)
                .accessibilityLabel("Search memory pins")

            if !searchText.isEmpty {
                Button {
                    searchText = ""
                } label: {
                    Image(systemName: "xmark.circle.fill")
                        .foregroundStyle(DenPodTheme.muted)
                }
                .buttonStyle(.plain)
                .accessibilityLabel("Clear search")
                .help("Clear search")
            }
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 7)
        .frame(maxWidth: 420, alignment: .leading)
        .background(DenPodTheme.surface, in: RoundedRectangle(cornerRadius: 8))
        .overlay {
            RoundedRectangle(cornerRadius: 8)
                .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
        }
        .padding(.horizontal, 28)
        .padding(.bottom, 4)
    }

    private var filteredPins: [MemoryPin] {
        guard !LibrarySearch.tokens(searchText).isEmpty else { return pins }
        return pins.filter { pin in
            let haystack = LibrarySearch.haystack(
                title: pin.trackTitle,
                artist: pin.artist,
                album: pin.album,
                filename: pin.caption
            )
            return LibrarySearch.matches(query: searchText, haystack: haystack)
        }
    }

    private func trackLabel(_ info: DiscoverTrackInfo) -> String {
        let title = info.displayTitle
        let artist = info.artist.trimmingCharacters(in: .whitespacesAndNewlines)
        return artist.isEmpty ? title : "\(title) — \(artist)"
    }

    // MARK: - Actions

    private func loadPins() {
        pins = pinStore.loadAll()
        isLoadingPins = false
    }

    @MainActor
    private func loadLibrary() async {
        let tracks = store.libraryTracks
        let root = store.monitor.connectedDevice?.mountURL
        let loaded = await DiscoverLibrary.loadInfos(for: tracks, deviceRoot: root)
        guard !Task.isCancelled else { return }
        infos = loaded

        if let selectedTrackHash,
           !tracks.contains(where: { $0.contentHash == selectedTrackHash }) {
            self.selectedTrackHash = nil
        }
        if selectedTrackHash == nil {
            selectedTrackHash = tracks.first?.contentHash
        }
    }

    private func addPin() {
        guard let hash = selectedTrackHash, let info = infos[hash] else {
            statusMessage = "Choose a track first."
            return
        }
        guard let positionMS = DiscoverFormat.parsePositionMilliseconds(positionText) else {
            statusMessage = "Enter a position like 1:23 or 45."
            return
        }

        let low = info.track.contentHash.contentHashLow
        let identifier = MemoryPin.identifier(
            contentHashLow: low,
            positionMS: positionMS,
            sequence: nil
        )
        let caption = captionText.trimmingCharacters(in: .whitespacesAndNewlines)
        let pin = MemoryPin(
            id: identifier,
            contentHashLow: low,
            trackTitle: info.displayTitle,
            artist: info.artist,
            album: info.albumValue,
            positionMS: positionMS,
            sequence: nil,
            isSpoken: isSpoken,
            caption: caption.isEmpty ? nil : caption,
            createdAtUnixSeconds: UInt64(Date().timeIntervalSince1970)
        )
        let existed = pins.contains(where: { $0.id == identifier })
        do {
            try pinStore.add(pin)
            pins = pinStore.loadAll()
            statusMessage = existed
                ? "Updated the pin at \(pin.formattedPosition)."
                : "Pinned \(info.displayTitle) at \(pin.formattedPosition)."
            captionText = ""
            positionText = "0:00"
            isSpoken = false
        } catch {
            statusMessage = "Could not save the pin: \(error.localizedDescription)"
        }
    }

    private func saveCaption(for pin: MemoryPin, caption: String?) {
        do {
            try pinStore.updateCaption(id: pin.id, caption: caption)
            pins = pinStore.loadAll()
            statusMessage = caption == nil ? "Caption removed." : "Caption saved."
        } catch {
            statusMessage = "Could not save the caption: \(error.localizedDescription)"
        }
    }

    private func deletePin(_ pin: MemoryPin) {
        do {
            try pinStore.delete(id: pin.id)
            pins = pinStore.loadAll()
            statusMessage = "Deleted the pin at \(pin.formattedPosition)."
        } catch {
            statusMessage = "Could not delete the pin: \(error.localizedDescription)"
        }
    }
}
