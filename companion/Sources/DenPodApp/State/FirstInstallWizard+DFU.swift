// DenPod companion — FirstInstallWizardController DFU transition and watcher.

import Foundation
import Observation
import DenPodCompanion

extension FirstInstallWizardController {
    /// Retries after a failure: a failed prepare restarts the pipeline
    /// (reusing any verified backup), a DFU step asks its controller to
    /// scan again and re-arms the watcher when that watcher's run ended
    /// at the failure.
    public func retry() {
        switch stage {
        case .preparing:
            guard failure != nil, let target else { return }
            if case .none = preparedStep { startPrepare() }
            else { launchPreparation(target, volume: volumeName) }
        case .dfu:
            dfuController.retry()
            if !dfuWatcherIsArmed {
                armDFUWatcher(startSession: !dfuController.isSessionActive)
            }
        case .welcome, .setup, .complete:
            break
        }
    }

    /// Cancels every task this wizard owns and ends the DFU session.
    public func endSession() {
        pipelineTask?.cancel()
        resolveTask?.cancel()
        dfuWatcherTask?.cancel()
        dfuWatcherGeneration &+= 1
        dfuWatcherIsArmed = false
        dfuController.endSession()
    }

    // MARK: - DFU transition and watcher

    /// The automatic pipeline supplies read-back proof directly. A resume
    /// may instead stand on its unexpired, manifest-matching `.ejected`
    /// checkpoint, which is written only after those same steps succeeded.
    private var hasVerifiedFirstInstallPrepare: Bool {
        if let proof = prepareSummary?.firmwareReadBackProof,
           !proof.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            return true
        }
        guard stage == .setup, case .ejected = checkpoint?.step else { return false }
        return recoveryBlock == nil
    }

    /// Enters DFU only after verified firmware preparation. The DFU
    /// controller owns the flash itself, through the helper's DFU subcommand.
    func enterDFUStage() {
        guard hasVerifiedFirstInstallPrepare else {
            let message = "First Install requires verified firmware read-back and a safe eject before DFU. No bootloader flash was started."
            failure = FirstInstallFailure(stage: stage, stepTitle: "Verify Firmware",
                                          message: message, detail: message)
            return
        }
        stage = .dfu
        failure = nil
        armDFUWatcher(startSession: true)
    }

    private func armDFUWatcher(startSession shouldStartSession: Bool) {
        dfuWatcherTask?.cancel()
        dfuWatcherGeneration &+= 1
        let generation = dfuWatcherGeneration
        dfuWatcherIsArmed = true
        let bundled = storedBundledManifest
        let active = storedActiveManifest
        let artifacts = discoveredArtifacts
        dfuWatcherTask = Task { @MainActor [weak self] in
            guard let self else { return }
            if shouldStartSession {
                await dfuController.startVerifiedFirstInstallSession(
                    bundledManifest: bundled, activeManifest: active,
                    prediscoveredArtifacts: artifacts)
                if Task.isCancelled || generation != dfuWatcherGeneration {
                    dfuController.endSession()
                    return
                }
            }
            var sawActivePhase = false
            while !Task.isCancelled {
                switch dfuController.phase {
                case let .succeeded(success) where sawActivePhase:
                    _ = success
                    try? await Task.sleep(
                        nanoseconds: dfuSuccessHoldNanoseconds)
                    guard !Task.isCancelled,
                          generation == dfuWatcherGeneration else { return }
                    dfuController.endSession()
                    if case .ejected = checkpoint?.step {
                        recoveryDefaults?.removeObject(forKey: Self.recoveryKey)
                        checkpoint = nil
                    }
                    stage = .complete
                    if generation == dfuWatcherGeneration {
                        dfuWatcherIsArmed = false
                    }
                    return
                case .failed where sawActivePhase:
                    if generation == dfuWatcherGeneration {
                        dfuWatcherIsArmed = false
                    }
                    return
                case .scanning, .detected, .flashing:
                    sawActivePhase = true
                case .succeeded, .failed:
                    // A terminal verdict from a previous session, seen
                    // before this session's scanner has run: wait for
                    // the phase to move on rather than ending on it.
                    break
                }
                await waitForDFUPhaseChange()
            }
            if generation == dfuWatcherGeneration {
                dfuWatcherIsArmed = false
            }
        }
    }

    /// Waits for the DFU controller's phase to change, with a 25 ms
    /// fallback poll so a missed observation can never wedge the watcher.
    private func waitForDFUPhaseChange() async {
        await withCheckedContinuation {
            (continuation: CheckedContinuation<Void, Never>) in
            let box = DFUPhaseWaitBox(continuation)
            withObservationTracking {
                _ = dfuController.phase
            } onChange: {
                box.resumeOnce()
            }
            Task {
                try? await Task.sleep(nanoseconds: 25_000_000)
                box.resumeOnce()
            }
        }
    }
}
