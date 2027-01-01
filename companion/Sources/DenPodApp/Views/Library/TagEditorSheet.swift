// DenPod companion — the Tag & Cover Editor sheet.
//
// A calm editorial sheet for editing one track's tags, cover art and Musical
// X-Ray credits. Every read and write goes through `TagEditor` off the main
// actor: the audio payload is verified byte-for-byte before the original file
// is replaced, so a failed edit never corrupts a single frame.
//
// §5.1: the ground stays `DenPodTheme.canvas`, headings are Playfair, the
// machine's voice is IBM Plex Sans, and hairlines close blocks — nothing is
// drawn as a rounded card.

import AppKit
import Foundation
import SwiftUI
import DenPodCompanion

// MARK: - ViewModel

/// The state of one editing session. All mutations happen on the main actor;
/// file I/O is dispatched to a detached task and the result is delivered back.
@Observable
@MainActor
final class TagEditorSheetModel: Identifiable {

    let id = UUID()

    enum Phase: Equatable, Sendable {
        case idle
        case loading
        case loaded
        case saving
        case saved(message: String)
        case failed(message: String)
    }

    let track: Track
    let fileURL: URL
    /// When non-nil and non-empty, a save also applies the same patch to these
    /// tracks (the rest of the album, for a batch edit).
    let batchTracks: [Track]
    let batchFileURLs: [ContentHash: URL]

    private(set) var phase: Phase = .idle
    private(set) var snapshot: TrackTagSnapshot?

    // Editable field state. Empty string means "clear this tag" on save.
    var title = ""
    var artist = ""
    var album = ""
    var albumArtist = ""
    var genre = ""
    var yearText = ""
    var trackNumberText = ""
    var trackTotalText = ""
    var discNumberText = ""
    var discTotalText = ""
    var composer = ""
    var comment = ""

    /// The cover as currently shown. `coverRemoved` tracks an explicit removal
    /// request that wins over `coverImageData` on save.
    var coverImageData: Data?
    var coverMimeType: String?
    var coverRemoved = false

    /// The credit list as currently edited.
    var credits: [TrackCredit] = []

    /// New-credit draft state.
    var newCreditPerson = ""
    var newCreditRole: CreditRole = .vocals
    var newCreditDetail = ""

    let onSaved: (@MainActor () -> Void)?

    init(track: Track, fileURL: URL,
         batchTracks: [Track] = [],
         batchFileURLs: [ContentHash: URL] = [:],
         onSaved: (@MainActor () -> Void)? = nil) {
        self.track = track
        self.fileURL = fileURL
        self.batchTracks = batchTracks
        self.batchFileURLs = batchFileURLs
        self.onSaved = onSaved
    }

    var isBusy: Bool {
        if case .loading = phase { return true }
        if case .saving = phase { return true }
        return false
    }

    // MARK: - Batch mode and validation (H7 + M6)

    /// True when this save also applies to other tracks. In batch mode the
    /// per-track fields (Title, Track Number/Total, Disc Number/Total) are
    /// excluded from the patch entirely — editing an album must never
    /// overwrite every song's title or track number (H7).
    var isBatchMode: Bool { !batchTracks.isEmpty }

    /// Inline validation for one numeric field. Empty text is always valid —
    /// it means "clear this tag" on save. Non-numeric or out-of-range text
    /// returns a calm error message and disables Save (M6).
    func numericError(for text: String, range: ClosedRange<Int>,
                      label: String) -> String? {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return nil }
        guard let value = Int(trimmed) else {
            return "\(label) must be a number."
        }
        guard range.contains(value) else {
            return "\(label) must be \(range.lowerBound)–\(range.upperBound)."
        }
        return nil
    }

    var yearError: String? {
        numericError(for: yearText, range: 1...9999, label: "Year")
    }
    var trackNumberError: String? {
        numericError(for: trackNumberText, range: 1...999, label: "Track number")
    }
    var trackTotalError: String? {
        numericError(for: trackTotalText, range: 1...999, label: "Track total")
    }
    var discNumberError: String? {
        numericError(for: discNumberText, range: 1...999, label: "Disc number")
    }
    var discTotalError: String? {
        numericError(for: discTotalText, range: 1...999, label: "Disc total")
    }

    /// Every current validation error, in field order. Per-track numeric
    /// fields are skipped in batch mode — they are excluded from the patch.
    var validationErrors: [String] {
        var errors: [String] = []
        if let e = yearError { errors.append(e) }
        if !isBatchMode {
            if let e = trackNumberError { errors.append(e) }
            if let e = trackTotalError { errors.append(e) }
            if let e = discNumberError { errors.append(e) }
            if let e = discTotalError { errors.append(e) }
        }
        return errors
    }

    var hasValidationErrors: Bool { !validationErrors.isEmpty }

    var canSave: Bool {
        if hasValidationErrors { return false }
        if case .loaded = phase { return true }
        if case .failed = phase { return snapshot != nil }
        if case .saved = phase { return true }
        return false
    }

    var formatLabel: String {
        snapshot?.format.rawValue.uppercased() ?? "—"
    }

    // MARK: - Load

    func load() async {
        phase = .loading
        let url = fileURL
        do {
            let snap = try await Task.detached(priority: .userInitiated) {
                try TagEditor.readTags(from: url)
            }.value
            guard !Task.isCancelled else { return }
            apply(snapshot: snap)
            phase = .loaded
        } catch {
            guard !Task.isCancelled else { return }
            phase = .failed(message: (error as? TagEditorError)?.errorDescription
                ?? error.localizedDescription)
        }
    }

    private func apply(snapshot: TrackTagSnapshot) {
        self.snapshot = snapshot
        title = snapshot.title ?? ""
        artist = snapshot.artist ?? ""
        album = snapshot.album ?? ""
        albumArtist = snapshot.albumArtist ?? ""
        genre = snapshot.genre ?? ""
        yearText = snapshot.year.map(String.init) ?? ""
        trackNumberText = snapshot.trackNumber.map(String.init) ?? ""
        trackTotalText = snapshot.trackTotal.map(String.init) ?? ""
        discNumberText = snapshot.discNumber.map(String.init) ?? ""
        discTotalText = snapshot.discTotal.map(String.init) ?? ""
        composer = snapshot.composer ?? ""
        comment = snapshot.comment ?? ""
        coverImageData = snapshot.coverImageData
        coverMimeType = snapshot.coverMimeType
        coverRemoved = false
        credits = snapshot.credits
    }

    // MARK: - Cover

    func chooseCover() {
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.allowedContentTypes = [.jpeg, .png]
        panel.message = "Choose a JPEG or PNG image for the cover art."
        panel.prompt = "Choose"
        guard panel.runModal() == .OK, let url = panel.url,
              let data = try? Data(contentsOf: url) else { return }
        coverImageData = data
        coverMimeType = url.pathExtension.lowercased() == "png"
            ? "image/png" : "image/jpeg"
        coverRemoved = false
    }

    func removeCover() {
        coverImageData = nil
        coverMimeType = nil
        coverRemoved = true
    }

    // MARK: - Credits

    func addCredit() {
        let person = newCreditPerson.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !person.isEmpty else { return }
        let detail = newCreditDetail.trimmingCharacters(in: .whitespacesAndNewlines)
        credits.append(TrackCredit(person: person, role: newCreditRole,
                                   detail: detail.isEmpty ? nil : detail))
        newCreditPerson = ""
        newCreditDetail = ""
        newCreditRole = .vocals
    }

    func removeCredit(at index: Int) {
        guard credits.indices.contains(index) else { return }
        credits.remove(at: index)
    }

    // MARK: - Save

    /// Build the patch from the current field state.
    ///
    /// `TrackTagPatch` semantics: a `nil` field leaves the existing tag
    /// untouched; a non-nil string replaces it (empty clears); a non-nil number
    /// replaces it, and a number outside 1...999 (year 1...9999) is treated as
    /// absent — so sending `0` clears a number field.
    ///
    /// In batch mode (`isBatchMode`) the per-track fields — Title, Track
    /// Number/Total, Disc Number/Total — are always `nil` in the patch, so a
    /// batch save can never overwrite every song's title or track number (H7).
    func buildPatch() -> TrackTagPatch {
        let snap = snapshot
        let batch = isBatchMode

        /// Returns `nil` when the field is unchanged (→ untouched in the
        /// patch), else the raw string (empty clears the tag).
        func text(_ current: String, _ original: String?) -> String? {
            let trimmed = current.trimmingCharacters(in: .whitespacesAndNewlines)
            if trimmed == (original ?? "") { return nil }
            return current
        }

        /// Returns `nil` when unchanged (→ untouched), `0` when explicitly
        /// cleared (→ `saneNumber` rejects it → the tag is cleared), else the
        /// parsed number. Unparseable text returns `nil` (unchanged) rather
        /// than `0` (cleared) — the inline validation prevents saving in that
        /// state, and this is the second line of defence (M6).
        func number(_ current: String, _ original: Int?) -> Int? {
            let trimmed = current.trimmingCharacters(in: .whitespacesAndNewlines)
            if trimmed == (original.map(String.init) ?? "") { return nil }
            if trimmed.isEmpty { return 0 }
            guard let value = Int(trimmed) else { return nil }
            return value
        }

        let coverData: Data?
        let coverMime: String?
        let removeCover: Bool
        if coverRemoved {
            coverData = nil
            coverMime = nil
            removeCover = snap?.coverImageData != nil
        } else if let data = coverImageData, data != snap?.coverImageData {
            coverData = data
            coverMime = coverMimeType
            removeCover = false
        } else {
            coverData = nil
            coverMime = nil
            removeCover = false
        }

        let creditsChanged = credits != (snap?.credits ?? [])

        return TrackTagPatch(
            title: batch ? nil : text(title, snap?.title),
            artist: text(artist, snap?.artist),
            album: text(album, snap?.album),
            albumArtist: text(albumArtist, snap?.albumArtist),
            genre: text(genre, snap?.genre),
            year: number(yearText, snap?.year),
            trackNumber: batch ? nil : number(trackNumberText, snap?.trackNumber),
            trackTotal: batch ? nil : number(trackTotalText, snap?.trackTotal),
            discNumber: batch ? nil : number(discNumberText, snap?.discNumber),
            discTotal: batch ? nil : number(discTotalText, snap?.discTotal),
            composer: text(composer, snap?.composer),
            comment: text(comment, snap?.comment),
            coverImageData: coverData,
            coverMimeType: coverMime,
            removeCover: removeCover,
            credits: creditsChanged ? credits : nil
        )
    }

    func save() async {
        guard canSave else { return }
        phase = .saving
        let patch = buildPatch()
        let primaryURL = fileURL
        let primaryHash = track.contentHash
        let batch = batchTracks.filter { $0.contentHash != primaryHash }
        let batchURLs = batchFileURLs

        do {
            let result = try await Task.detached(priority: .userInitiated) {
                () -> (TagEditResult, Int, Int) in
                let primary = try TagEditor.apply(patch, to: primaryURL)
                var succeeded = 0
                var failed = 0
                for track in batch {
                    guard let url = batchURLs[track.contentHash] else { continue }
                    do {
                        _ = try TagEditor.apply(patch, to: url)
                        succeeded += 1
                    } catch {
                        failed += 1
                    }
                }
                return (primary, succeeded, failed)
            }.value
            guard !Task.isCancelled else { return }

            let (editResult, batchOK, batchFailed) = result
            var message = "Audio bytes verified identical (\(editResult.preservedAudioBytes) bytes preserved)."
            if !batch.isEmpty {
                message += " Also applied to \(batchOK) of \(batch.count) album tracks"
                if batchFailed > 0 { message += " (\(batchFailed) failed)" }
                message += "."
            }
            // Reload so the sheet shows the published state, then surface the
            // confirmation.
            await load()
            phase = .saved(message: message)
            onSaved?()
        } catch {
            guard !Task.isCancelled else { return }
            let description = (error as? TagEditorError)?.errorDescription
                ?? error.localizedDescription
            phase = .failed(message: description)
        }
    }
}

// MARK: - View

struct TagEditorSheet: View {
    @Environment(\.dismiss) private var dismiss
    @State private var model: TagEditorSheetModel

    init(model: TagEditorSheetModel) {
        _model = State(initialValue: model)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            header
            Divider().background(DenPodTheme.hairline)

            ScrollView {
                VStack(alignment: .leading, spacing: 0) {
                    if case .loading = model.phase {
                        loadingBlock
                    } else if case .failed(let message) = model.phase,
                              model.snapshot == nil {
                        errorBlock(message)
                    } else {
                        fieldsBlock
                        coverBlock
                        creditsBlock
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
            }

            Divider().background(DenPodTheme.hairline)
            footer
        }
        .frame(minWidth: 560, minHeight: 640)
        .background(DenPodTheme.canvas)
        .task {
            if model.snapshot == nil {
                await model.load()
            }
        }
    }

    // MARK: - Header

    private var header: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text("Edit Tags & Cover")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text(denPodDisplayFilename(model.track) + "  ·  " + model.formatLabel)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            if !model.batchTracks.isEmpty {
                Text("Saving also applies these edits to \(model.batchTracks.count) album track\(model.batchTracks.count == 1 ? "" : "s").")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        }
        .padding(.horizontal, 28)
        .padding(.top, 22)
        .padding(.bottom, 14)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    // MARK: - Loading / error

    private var loadingBlock: some View {
        HStack(spacing: 10) {
            ProgressView().controlSize(.small)
            Text("Reading tags…")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 40)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    private func errorBlock(_ message: String) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Could not read this file")
                .font(DenPodTheme.nameFont)
                .foregroundStyle(DenPodTheme.ink)
            Text(message)
                .font(DenPodTheme.bodySerifFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 40)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    // MARK: - Fields

    private var fieldsBlock: some View {
        VStack(alignment: .leading, spacing: 0) {
            sectionHeading("Tags")

            VStack(alignment: .leading, spacing: 14) {
                // H7: in batch mode the per-track fields are shown as muted
                // labels, not editable fields — a batch save must never
                // overwrite every song's title or track number.
                if model.isBatchMode {
                    perTrackLabelRow("Title")
                } else {
                    fieldRow("Title", text: $model.title)
                }
                fieldRow("Artist", text: $model.artist)
                fieldRow("Album", text: $model.album)
                fieldRow("Album Artist", text: $model.albumArtist)
                fieldRow("Genre", text: $model.genre)
                fieldRow("Composer", text: $model.composer)

                HStack(spacing: 16) {
                    numberField("Year", text: $model.yearText,
                                error: model.yearError)
                    if model.isBatchMode {
                        perTrackNumberLabel("Track")
                        perTrackNumberLabel("of")
                        perTrackNumberLabel("Disc")
                        perTrackNumberLabel("of")
                    } else {
                        numberField("Track", text: $model.trackNumberText,
                                    error: model.trackNumberError)
                        numberField("of", text: $model.trackTotalText,
                                    error: model.trackTotalError)
                        numberField("Disc", text: $model.discNumberText,
                                    error: model.discNumberError)
                        numberField("of", text: $model.discTotalText,
                                    error: model.discTotalError)
                    }
                }

                fieldRow("Comment", text: $model.comment)
            }
            .padding(.horizontal, 28)
            .padding(.bottom, 20)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    private func sectionHeading(_ title: String) -> some View {
        Text(title)
            .font(DenPodTheme.nameFont)
            .foregroundStyle(DenPodTheme.ink)
            .padding(.horizontal, 28)
            .padding(.top, 18)
            .padding(.bottom, 10)
    }

    private func fieldRow(_ label: String, text: Binding<String>) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 100, alignment: .trailing)
            TextField("", text: text)
                .textFieldStyle(.plain)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .padding(.horizontal, 8)
                .padding(.vertical, 5)
                .background(DenPodTheme.surface)
                .overlay {
                    Rectangle()
                        .stroke(DenPodTheme.hairline, lineWidth: 1)
                }
        }
    }

    /// A muted read-only row shown in place of a per-track field during a
    /// batch edit (H7). The field is excluded from the patch entirely.
    private func perTrackLabelRow(_ label: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 100, alignment: .trailing)
            Text("Per-track field (edit single track)")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted.opacity(0.7))
                .italic()
        }
    }

    /// The compact numeric-row variant of `perTrackLabelRow`.
    private func perTrackNumberLabel(_ label: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 6) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            Text("—")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted.opacity(0.5))
                .frame(width: 48)
        }
        .help("Per-track field (edit single track)")
    }

    private func numberField(_ label: String, text: Binding<String>,
                             error: String? = nil) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            HStack(alignment: .firstTextBaseline, spacing: 6) {
                Text(label)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                TextField("", text: text)
                    .textFieldStyle(.plain)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .frame(width: 48)
                    .multilineTextAlignment(.center)
                    .padding(.horizontal, 6)
                    .padding(.vertical, 5)
                    .background(DenPodTheme.surface)
                    .overlay {
                        Rectangle()
                            .stroke(error != nil
                                ? DenPodTheme.roomEmpty
                                : DenPodTheme.hairline,
                                lineWidth: 1)
                    }
            }
            if let error {
                Text(error)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.roomEmpty)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    // MARK: - Cover

    private var coverBlock: some View {
        VStack(alignment: .leading, spacing: 0) {
            sectionHeading("Cover Art")

            HStack(alignment: .top, spacing: 20) {
                ZStack {
                    Rectangle()
                        .fill(DenPodTheme.hairline.opacity(0.12))
                    if let data = model.coverImageData,
                       let image = NSImage(data: data) {
                        Image(nsImage: image)
                            .resizable()
                            .interpolation(.high)
                            .aspectRatio(contentMode: .fill)
                    } else {
                        Image(systemName: "music.note")
                            .font(.system(size: 28, weight: .regular))
                            .foregroundStyle(DenPodTheme.muted.opacity(0.4))
                    }
                }
                .frame(width: 140, height: 140)
                .clipped()
                .overlay {
                    Rectangle()
                        .stroke(DenPodTheme.hairline, lineWidth: 1)
                }

                VStack(alignment: .leading, spacing: 10) {
                    Text(model.coverImageData != nil
                         ? "Embedded cover (JPEG or PNG)."
                         : "No cover embedded.")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .fixedSize(horizontal: false, vertical: true)

                    HStack(spacing: 14) {
                        Button("Choose Cover…") {
                            model.chooseCover()
                        }
                        .buttonStyle(.plain)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)

                        if model.coverImageData != nil {
                            Button("Remove Cover") {
                                model.removeCover()
                            }
                            .buttonStyle(.plain)
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.roomEmpty)
                        }
                    }

                    if model.coverRemoved {
                        Text("The cover will be removed when you save.")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.roomEmpty)
                    }
                }
            }
            .padding(.horizontal, 28)
            .padding(.bottom, 20)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    // MARK: - Credits

    private var creditsBlock: some View {
        VStack(alignment: .leading, spacing: 0) {
            sectionHeading("Musical X-Ray Credits")

            VStack(alignment: .leading, spacing: 8) {
                if model.credits.isEmpty {
                    Text("No credits yet. Add who played what below.")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.muted)
                        .padding(.bottom, 4)
                } else {
                    ForEach(Array(model.credits.enumerated()), id: \.offset) { index, credit in
                        HStack(alignment: .firstTextBaseline, spacing: 10) {
                            Text(credit.role.displayName)
                                .font(DenPodTheme.metaFont)
                                .foregroundStyle(DenPodTheme.muted)
                                .frame(width: 110, alignment: .trailing)

                            Text(credit.person)
                                .font(DenPodTheme.infoFont)
                                .foregroundStyle(DenPodTheme.ink)

                            if let detail = credit.detail, !detail.isEmpty {
                                Text("(\(detail))")
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                            }

                            Spacer(minLength: 8)

                            Button {
                                model.removeCredit(at: index)
                            } label: {
                                Image(systemName: "minus.circle")
                                    .font(.system(size: 13))
                                    .foregroundStyle(DenPodTheme.muted)
                            }
                            .buttonStyle(.plain)
                            .accessibilityLabel("Remove credit for \(credit.person)")
                        }
                        .padding(.vertical, 3)
                    }
                }

                Rectangle()
                    .fill(DenPodTheme.hairline)
                    .frame(height: 1)
                    .padding(.vertical, 6)

                Text("Add a credit")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                HStack(alignment: .firstTextBaseline, spacing: 10) {
                    Picker("Role", selection: $model.newCreditRole) {
                        ForEach(CreditRole.allCases, id: \.self) { role in
                            Text(role.displayName).tag(role)
                        }
                    }
                    .pickerStyle(.menu)
                    .frame(width: 140)

                    TextField("Person", text: $model.newCreditPerson)
                        .textFieldStyle(.plain)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .frame(minWidth: 140)
                        .padding(.horizontal, 8)
                        .padding(.vertical, 5)
                        .background(DenPodTheme.surface)
                        .overlay {
                            Rectangle()
                                .stroke(DenPodTheme.hairline, lineWidth: 1)
                        }

                    TextField("Detail (optional)", text: $model.newCreditDetail)
                        .textFieldStyle(.plain)
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                        .frame(minWidth: 120)
                        .padding(.horizontal, 8)
                        .padding(.vertical, 5)
                        .background(DenPodTheme.surface)
                        .overlay {
                            Rectangle()
                                .stroke(DenPodTheme.hairline, lineWidth: 1)
                        }

                    Button("Add") {
                        model.addCredit()
                    }
                    .buttonStyle(.plain)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .disabled(model.newCreditPerson.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                }
            }
            .padding(.horizontal, 28)
            .padding(.bottom, 20)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }

    // MARK: - Footer

    private var footer: some View {
        VStack(alignment: .leading, spacing: 10) {
            statusLine

            HStack(spacing: 16) {
                Button("Cancel") {
                    dismiss()
                }
                .buttonStyle(.plain)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .keyboardShortcut(.cancelAction)

                Spacer()

                Button {
                    Task { await model.save() }
                } label: {
                    Text(model.isBusy ? "Saving…" : "Save")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(!model.canSave || model.isBusy)
                .keyboardShortcut(.defaultAction)
            }
        }
        .padding(.horizontal, 28)
        .padding(.vertical, 16)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    @ViewBuilder
    private var statusLine: some View {
        switch model.phase {
        case .idle, .loading:
            EmptyView()
        case .loaded:
            Text("Changes are written losslessly — audio samples are verified byte-for-byte before the file is replaced.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        case .saving:
            HStack(spacing: 8) {
                ProgressView().controlSize(.small)
                Text("Writing and verifying…")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        case .saved(let message):
            Text(message)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.roomSync)
                .fixedSize(horizontal: false, vertical: true)
        case .failed(let message):
            Text(message)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.roomEmpty)
                .fixedSize(horizontal: false, vertical: true)
        }
    }
}
