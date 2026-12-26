// DenPod companion — Intelligent Transitions planning work.
//
// The planner only runs when the person presses Plan Transitions. It reads
// the edges of reachable local files through IntelligentTransitions, falling
// back to cached Sonic DNA or the tracks' own metadata.

import Foundation
import DenPodCompanion

struct TransitionPlanEntry: Sendable {
    let hash: ContentHash
    let track: Track
    let title: String
}

struct TransitionPlanBuildResult: Sendable {
    let transitions: [AudioCraftPlannedTransition]
    let message: String
}

enum TransitionPlanBuilder {
    @MainActor
    static func build(entries: [TransitionPlanEntry],
                      infos: [ContentHash: DiscoverTrackInfo],
                      profiles: [ContentHash: SonicDNA],
                      deviceRoot: URL?) async -> TransitionPlanBuildResult {
        var built: [ContentHash: (profile: TrackEdgeProfile,
                                 source: AudioCraftEdgeSource)] = [:]
        var audioCount = 0
        var dnaCount = 0
        var metadataCount = 0

        for item in entries {
            if Task.isCancelled {
                return TransitionPlanBuildResult(transitions: [], message: "")
            }
            let dna = profiles[item.hash]
            let hash = dna?.hash ?? item.hash.contentHashLow
            let info = infos[item.hash]
            let url = LibraryMedia.fileURL(for: item.track, deviceRoot: deviceRoot)

            if let url {
                do {
                    let profile = try await Task.detached(priority: .userInitiated) {
                        try IntelligentTransitions.analyseEdges(
                            url: url,
                            hash: hash,
                            dna: dna
                        )
                    }.value
                    built[item.hash] = (profile, .localAudio)
                    audioCount += 1
                    continue
                } catch {
                    // Fall through to cached DNA or metadata below.
                }
            }

            let fallbackProfile = TrackEdgeProfile(
                hash: hash,
                leadingSilenceMS: 0,
                trailingSilenceMS: 0,
                introEnergy: dna?.energy ?? 0,
                outroEnergy: dna?.energy ?? 0,
                bpm: dna?.bpm ?? 0,
                pulse: dna?.pulse ?? 0,
                durationMS: info?.durationMS ?? 0
            )
            built[item.hash] = (fallbackProfile,
                                dna != nil ? .cachedDNA : .metadata)
            if dna != nil {
                dnaCount += 1
            } else {
                metadataCount += 1
            }
        }

        var planned: [AudioCraftPlannedTransition] = []
        if entries.count >= 2 {
            for index in 0..<(entries.count - 1) {
                let fromEntry = entries[index]
                let toEntry = entries[index + 1]
                guard let from = built[fromEntry.hash],
                      let to = built[toEntry.hash] else { continue }
                let cue = IntelligentTransitions.planTransition(
                    from: from.profile,
                    to: to.profile
                )
                planned.append(AudioCraftPlannedTransition(
                    id: index,
                    cue: cue,
                    fromTitle: fromEntry.title,
                    toTitle: toEntry.title,
                    fromProfile: from.profile,
                    toProfile: to.profile,
                    fromSource: from.source,
                    toSource: to.source
                ))
            }
        }

        let edgeSummary = [
            "\(audioCount) from local audio",
            "\(dnaCount) from cached Sonic DNA",
            "\(metadataCount) from metadata only"
        ].joined(separator: ", ")
        let message = "Planned \(DiscoverFormat.countText(planned.count, singular: "transition")). Edges: \(edgeSummary)."
        return TransitionPlanBuildResult(transitions: planned, message: message)
    }
}
