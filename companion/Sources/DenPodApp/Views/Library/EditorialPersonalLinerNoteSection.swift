// DenPod companion — the personal liner note section.
//
// A permanent story attached to the selection, saved locally and synced to
// the iPod. Inputs use the shared flat `DenPodInlineField` rather than the
// Discover-only helper, so `Views/Library/` has no upward dependency.

import SwiftUI
import DenPodCompanion

struct EditorialPersonalLinerNoteSection: View {
    @Environment(CompanionStore.self) private var store
    @Bindable var model: EditorialDetailModel

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Personal Liner Note")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("A small, permanent story attached to this selection. Personal notes are never evicted and sync to the iPod.")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            VStack(alignment: .leading, spacing: 4) {
                Text("Story")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                DenPodInlineField(
                    "Where does it come from? Why does it matter?",
                    text: $model.personalLinerNoteStory,
                    axis: .vertical,
                    lineLimit: 3...10,
                    font: DenPodTheme.bodySerifFont
                )
            }

            HStack(alignment: .top, spacing: 16) {
                VStack(alignment: .leading, spacing: 4) {
                    Text("Acquired")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    DenPodInlineField("Record shop, year…",
                                      text: $model.personalLinerNoteAcquiredAt)
                        .frame(maxWidth: 240)
                }

                VStack(alignment: .leading, spacing: 4) {
                    Text("Introduced by")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                    DenPodInlineField("Who shared it?",
                                      text: $model.personalLinerNoteIntroducedBy)
                        .frame(maxWidth: 240)
                }
            }

            HStack(spacing: 10) {
                Button {
                    model.savePersonalLinerNote(store: store)
                } label: {
                    Text("Save Liner Note")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .disabled(model.personalLinerNoteSubject == nil)
            }

            if let status = model.personalLinerNoteStatusMessage {
                Text(status)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.horizontal, 32)
        .padding(.vertical, 26)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
    }
}
