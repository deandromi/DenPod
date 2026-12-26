// DenPod companion — one object, read.
//
// §5.1: the detail page is the museum wall at reading distance. The cover is
// the only saturated colour, the ground stays #FFFFFF, and nothing is drawn as
// a card. §5.7 reserved a body style for credits, release notes and biography;
// that space is here, empty until a person asks for it.
//
// The root is a small composition; the state and actions live in
// `EditorialDetailModel` and each section has its own file.

import Foundation
import SwiftUI
import DenPodCompanion

public struct EditorialDetailView: View {
    public let selection: LibrarySelection

    @Environment(CompanionStore.self) private var store
    @State private var model: EditorialDetailModel

    /// - Parameters:
    ///   - selection: the track, album or artist to show.
    ///   - notesProvider: the on-request source of credits, release notes or a
    ///     biography. `nil` means this build has no metadata database, and the
    ///     button says nothing was found rather than inventing text.
    ///   - onRemove: closes the page after the staged copy is removed.
    public init(
        selection: LibrarySelection,
        notesProvider: (@Sendable (LibrarySelection) async -> String?)? = nil,
        onRemove: (@MainActor () -> Void)? = nil
    ) {
        self.selection = selection
        _model = State(initialValue: EditorialDetailModel(
            selection: selection,
            notesProvider: notesProvider,
            onRemove: onRemove))
    }

    public var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                EditorialHeaderView(model: model)

                if selection.tracks.count > 1 {
                    EditorialTrackListView(model: model)
                }

                if selection.primaryTrack != nil {
                    EditorialSonicDNASection(model: model)
                }

                if model.personalLinerNoteSubject != nil {
                    EditorialPersonalLinerNoteSection(model: model)
                }

                EditorialReadingSection(model: model)
            }
        }
        .background(DenPodTheme.canvas)
        .task(id: selection) {
            await model.load(store: store)
        }
    }
}
