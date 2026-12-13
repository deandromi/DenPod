// DenPod companion — the one external-disk picker sheet.
//
// Used by both the manual firmware write (DeviceUpdateCard) and manual
// repair-disk selection (RepairRecoveryCard), replacing the two near-copy
// sheets this page used to carry. The candidate list is
// `FirmwareDisks.externalWholeDisks()`, which never offers `disk0`.

import SwiftUI

struct ExternalDiskPickerSheet: View {
    @Environment(CompanionStore.self) private var store
    @Environment(\.dismiss) private var dismiss

    let title: String
    let message: String
    let confirmTitle: String
    let onSelect: (String) -> Void

    @State private var candidates: [FirmwareDisks.Candidate] = []
    @State private var selected: String?
    @State private var hasScanned = false

    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            VStack(alignment: .leading, spacing: 6) {
                Text("External disk")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Text(title)
                    .font(DenPodTheme.displayFont)
                    .foregroundStyle(DenPodTheme.ink)
            }
            .padding(.bottom, 8)
            .denPodBlockHairline()

            Text(message)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .fixedSize(horizontal: false, vertical: true)

            if candidates.isEmpty {
                Text(hasScanned
                     ? "No external disk is attached. Insert the iFlash card (or the SD card reader) and press Refresh."
                     : "Looking for external disks…")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            } else {
                VStack(alignment: .leading, spacing: 0) {
                    ForEach(candidates) { candidate in
                        Button {
                            selected = candidate.bsdDisk
                        } label: {
                            HStack(alignment: .firstTextBaseline, spacing: 16) {
                                VStack(alignment: .leading, spacing: 3) {
                                    Text(candidate.name)
                                        .font(DenPodTheme.nameFont)
                                    Text(candidate.bsdDisk)
                                        .font(DenPodTheme.metaFont)
                                        .foregroundStyle(DenPodTheme.muted)
                                }
                                Spacer(minLength: 12)
                                Text(candidate.sizeText)
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                            }
                            .padding(.vertical, 8)
                            .padding(.leading, 12)
                            .contentShape(Rectangle())
                        }
                        .buttonStyle(.plain)
                        .denPodSelectionMark(isSelected: selected == candidate.bsdDisk,
                                             accent: store.accent.color)
                        .help("Select \(candidate.name)")
                    }
                }
            }

            HStack(alignment: .firstTextBaseline, spacing: 12) {
                Button("Refresh") {
                    Task { await scan() }
                }
                .buttonStyle(.glass)
                .help("Look again for external disks.")

                if selected == nil {
                    Text("Choose a disk first.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }

                Spacer()

                Button("Cancel") {
                    dismiss()
                }
                .buttonStyle(.glass)
                .keyboardShortcut(.cancelAction)
                .help("Close without choosing a disk.")

                Button(confirmTitle) {
                    guard let selected else { return }
                    onSelect(selected)
                }
                .buttonStyle(.glassProminent)
                .tint(store.accent.color)
                .disabled(selected == nil)
                .keyboardShortcut(.defaultAction)
                .help(selected == nil
                      ? "Choose a disk first."
                      : "Use the selected disk.")
            }
        }
        .padding(28)
        .frame(width: 560, alignment: .leading)
        .background(DenPodTheme.canvas)
        .task { await scan() }
    }

    private func scan() async {
        candidates = await Task.detached(priority: .userInitiated) {
            FirmwareDisks.externalWholeDisks()
        }.value
        if let selected,
           !candidates.contains(where: { $0.bsdDisk == selected }) {
            self.selected = nil
        }
        hasScanned = true
    }
}
