// DenPod companion — Mastering Vault alignment work.
//
// Pressing Align & Match Loudness enters here. The runner prefers the two
// reachable local audio files, then cached Sonic DNA loudness facts, then the
// saved vault records. It never runs until the person presses the button.

import Foundation
import DenPodCompanion

struct MasteringVaultAlignmentInput: Sendable {
    let reference: VaultEdition
    let candidate: VaultEdition
    let referenceURL: URL?
    let candidateURL: URL?
    let referenceInfo: DiscoverTrackInfo?
    let candidateInfo: DiscoverTrackInfo?
    let referenceDNA: SonicDNA?
    let candidateDNA: SonicDNA?
}

enum MasteringVaultAlignmentRunner {
    static let hopMS = AudioCraftEnvelopeReader.defaultHopMS
    static let maxLagSteps = 100

    static func align(_ input: MasteringVaultAlignmentInput) async -> AudioCraftAlignmentResult {
        let reference = input.reference
        let candidate = input.candidate
        let referenceDurationMS = input.referenceInfo?.durationMS ?? 0
        let candidateDurationMS = input.candidateInfo?.durationMS ?? 0
        var result: AudioCraftAlignmentResult?
        var fallbackNote: String?

        if let referenceURL = input.referenceURL,
           let candidateURL = input.candidateURL {
            let hopMS = Self.hopMS
            let maxLagSteps = Self.maxLagSteps
            do {
                let local = try await Task.detached(priority: .userInitiated) {
                    let referenceEnvelope = try AudioCraftEnvelopeReader.read(
                        url: referenceURL, hopMS: hopMS)
                    let candidateEnvelope = try AudioCraftEnvelopeReader.read(
                        url: candidateURL, hopMS: hopMS)
                    let aligned = MasteringVault.alignEnvelopes(
                        reference: referenceEnvelope.envelope,
                        candidate: candidateEnvelope.envelope,
                        hopMS: hopMS,
                        maxLagSteps: maxLagSteps
                    )
                    let gain = MasteringVault.loudnessAdjustmentDB(
                        referenceRMS: referenceEnvelope.rms,
                        candidateRMS: candidateEnvelope.rms
                    )
                    return AudioCraftLocalAlignment(
                        offsetMS: aligned.offsetMS,
                        correlation: aligned.correlation,
                        gainAdjustmentDB: gain,
                        referenceDurationMS: referenceEnvelope.durationMS,
                        candidateDurationMS: candidateEnvelope.durationMS
                    )
                }.value
                result = AudioCraftAlignmentResult.make(
                    method: .localAudio,
                    reference: reference,
                    candidate: candidate,
                    offsetMS: local.offsetMS,
                    correlation: local.correlation,
                    gainAdjustmentDB: local.gainAdjustmentDB,
                    referenceDynamics: input.referenceDNA?.dynamics ?? reference.dynamicsScore,
                    candidateDynamics: input.candidateDNA?.dynamics ?? candidate.dynamicsScore,
                    referenceEnergy: input.referenceDNA?.energy,
                    candidateEnergy: input.candidateDNA?.energy,
                    referenceDurationMS: local.referenceDurationMS,
                    candidateDurationMS: local.candidateDurationMS,
                    detail: "Compared the two local audio files in \(hopMS) ms steps; the timing shift is where B best matches A."
                )
            } catch {
                fallbackNote = "Local audio couldn’t be read (\(error.localizedDescription)); "
            }
        } else {
            fallbackNote = "A local audio file isn’t reachable for one or both editions; "
        }

        if result == nil,
           let referenceDNA = input.referenceDNA,
           let candidateDNA = input.candidateDNA {
            let offset = candidate.timeOffsetMS - reference.timeOffsetMS
            let referenceRMS = AudioCraftFormat.estimatedRMS(energyByte: referenceDNA.energy)
            let candidateRMS = AudioCraftFormat.estimatedRMS(energyByte: candidateDNA.energy)
            let gain = MasteringVault.loudnessAdjustmentDB(
                referenceRMS: referenceRMS,
                candidateRMS: candidateRMS
            )
            result = AudioCraftAlignmentResult.make(
                method: .sonicDNA,
                reference: reference,
                candidate: candidate,
                offsetMS: offset,
                correlation: nil,
                gainAdjustmentDB: gain,
                referenceDynamics: referenceDNA.dynamics,
                candidateDynamics: candidateDNA.dynamics,
                referenceEnergy: referenceDNA.energy,
                candidateEnergy: candidateDNA.energy,
                referenceDurationMS: referenceDurationMS,
                candidateDurationMS: candidateDurationMS,
                detail: "\(fallbackNote ?? "")Used cached Sonic DNA energy (\(referenceDNA.energy) vs \(candidateDNA.energy)) for loudness and dynamics (reference \(referenceDNA.dynamicsLabel), candidate \(candidateDNA.dynamicsLabel)); timing comes from the saved vault records."
            )
        }

        if result == nil {
            let offset = candidate.timeOffsetMS - reference.timeOffsetMS
            let storedGain = candidate.gainAdjustmentDB - reference.gainAdjustmentDB
            let clamped = max(-MasteringVault.gainClampDB,
                              min(MasteringVault.gainClampDB, storedGain))
            result = AudioCraftAlignmentResult.make(
                method: .vaultRecords,
                reference: reference,
                candidate: candidate,
                offsetMS: offset,
                correlation: nil,
                gainAdjustmentDB: clamped,
                referenceDynamics: reference.dynamicsScore,
                candidateDynamics: candidate.dynamicsScore,
                referenceEnergy: nil,
                candidateEnergy: nil,
                referenceDurationMS: referenceDurationMS,
                candidateDurationMS: candidateDurationMS,
                detail: "\(fallbackNote ?? "")No cached Sonic DNA for both editions; using the saved vault timing and loudness records."
            )
        }

        // The three branches above always assign a result.
        return result ?? AudioCraftAlignmentResult.make(
            method: .vaultRecords,
            reference: reference,
            candidate: candidate,
            offsetMS: candidate.timeOffsetMS - reference.timeOffsetMS,
            correlation: nil,
            gainAdjustmentDB: 0,
            referenceDynamics: reference.dynamicsScore,
            candidateDynamics: candidate.dynamicsScore,
            referenceEnergy: nil,
            candidateEnergy: nil,
            referenceDurationMS: referenceDurationMS,
            candidateDurationMS: candidateDurationMS,
            detail: "Using the saved vault records."
        )
    }
}
