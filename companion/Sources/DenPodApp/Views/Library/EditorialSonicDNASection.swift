// DenPod companion — the Sonic DNA section of the detail page.
//
// The local acoustic fingerprint is shown as an eight-band visual with
// plain-language descriptors, plus "Find Similar" when enough profiles exist.
// Everything is offline and user-initiated (§7.4).

import SwiftUI
import DenPodCompanion

struct EditorialSonicDNASection: View {
    @Environment(CompanionStore.self) private var store
    let model: EditorialDetailModel

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Sonic DNA")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            if let profile = model.sonicDNAProfile {
                sonicDNAContent(profile)
            } else {
                Text("Local acoustic fingerprint — timbre, tempo, energy and dynamics, completely offline.")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)

                HStack(spacing: 10) {
                    Button {
                        model.analyseSonicDNA(store: store)
                    } label: {
                        HStack(spacing: 6) {
                            if model.isAnalysingSonicDNA {
                                ProgressView().controlSize(.small)
                            }
                            Text(model.isAnalysingSonicDNA ? "Analysing…" : "Analyse Sonic DNA")
                                .font(DenPodTheme.infoFont)
                        }
                    }
                    .buttonStyle(.glass)
                    .disabled(model.isAnalysingSonicDNA)

                    if store.libraryTracks.count > 1 {
                        Button {
                            model.analyseLibrarySonicDNA(store: store)
                        } label: {
                            Text("Analyse Library")
                                .font(DenPodTheme.infoFont)
                        }
                        .buttonStyle(.glass)
                        .disabled(model.isAnalysingSonicDNA)
                        .help("Analyse every track so Find Similar has neighbours to compare")
                    }
                }
            }

            if let status = model.sonicDNAStatusMessage {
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

    @ViewBuilder
    private func sonicDNAContent(_ profile: SonicDNA) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .bottom, spacing: 4) {
                ForEach(Array(profile.bands.enumerated()), id: \.offset) { index, band in
                    VStack(spacing: 2) {
                        Rectangle()
                            .fill(DenPodTheme.ink)
                            .frame(width: 22,
                                   height: max(2, CGFloat(band) / 255 * 64))
                        Text(SonicDNA.bandLabels[index])
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                }
            }

            HStack(spacing: 16) {
                Text(profile.bpm > 0 ? "\(profile.bpm) BPM" : "Free")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)

                Text(profile.energyLabel)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Text(profile.dynamicsLabel)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                Text(profile.pulseLabel)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        }

        HStack(spacing: 10) {
            Button {
                model.findSimilar(store: store)
            } label: {
                HStack(spacing: 6) {
                    if model.isFindingSimilar {
                        ProgressView().controlSize(.small)
                    }
                    Text(model.isFindingSimilar ? "Finding…" : "Find Similar")
                        .font(DenPodTheme.infoFont)
                }
            }
            .buttonStyle(.glass)
            .disabled(model.isFindingSimilar)
        }

        if !model.similarTracks.isEmpty {
            VStack(alignment: .leading, spacing: 4) {
                ForEach(Array(model.similarTracks.enumerated()), id: \.offset) { _, entry in
                    HStack(spacing: 8) {
                        Text("\(entry.similarityPercent)%")
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                            .frame(width: 40, alignment: .trailing)
                        Text(denPodDisplayFilename(entry.track))
                            .font(DenPodTheme.infoFont)
                            .foregroundStyle(DenPodTheme.ink)
                            .lineLimit(1)
                    }
                }

                Button {
                    model.saveSimilarAsPlaylist(store: store)
                } label: {
                    Text("Save as Playlist")
                        .font(DenPodTheme.infoFont)
                }
                .buttonStyle(.glass)
                .padding(.top, 4)
            }
        }
    }
}
