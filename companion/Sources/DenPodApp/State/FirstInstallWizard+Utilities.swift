// DenPod companion — FirstInstallWizardController testing helpers and pipeline utilities.

import Foundation
import DenPodCompanion

extension FirstInstallWizardController {
    // MARK: - testing helpers

    /// The current pipeline's own completion, for the suites.
    public func awaitPipelineForTesting() async {
        if let pipelineTask {
            await pipelineTask.value
        }
    }

    /// The current DFU watcher's own completion, for the suites.
    public func awaitDFUWatcherForTesting() async {
        if let dfuWatcherTask {
            await dfuWatcherTask.value
        }
    }

    // MARK: - pipeline utilities

    var transcriptText: String {
        transcriptLines.joined(separator: "\n")
    }

    /// Free space for a backup destination file, which usually does not
    /// exist yet: its containing directory is probed first, and the file
    /// path itself only when the directory answers nothing.
    func probeFreeSpace(at destination: URL) -> UInt64? {
        freeSpaceProvider(destination.deletingLastPathComponent())
            ?? freeSpaceProvider(destination)
    }

    func appendTranscript(_ text: String) {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        if !trimmed.isEmpty {
            transcriptLines.append(trimmed)
        }
    }

    /// Relocks Service Mode when this pipeline unlocked it — exactly
    /// once, on the way out whether the run finished or failed. The relock
    /// is verified against the live state before it is claimed (CC4): a
    /// device still answering writable is reported as unconfirmed, never as
    /// relocked.
    func relockServiceModeIfUnlocked() async {
        guard pipelineNeedsRelock else { return }
        pipelineNeedsRelock = false
        await relockRequester()
        let state = serviceModeStateProvider()
        if state.isReadOnly || !state.isServiceMode {
            appendTranscript("Service Mode relocked read-only.")
        } else {
            appendTranscript("Service Mode relock was not confirmed: the DenPod still reports writable.")
        }
    }

    func failPrepare(stepTitle: String, message: String) async {
        await relockServiceModeIfUnlocked()
        failure = FirstInstallFailure(
            stage: .preparing, stepTitle: stepTitle, message: message,
            detail: transcriptText.isEmpty ? message : transcriptText)
    }

    static func trimmedProof(_ text: String) -> String? {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? nil : trimmed
    }

    /// The stable identity a verified backup is kept for: the same
    /// device re-resolved keeps its backup; a different one clears it.
    static func targetKey(_ target: FirstInstallTarget) -> String {
        if let serial = target.usbSerial, !serial.isEmpty { return serial }
        if !target.bsdDisk.isEmpty { return target.bsdDisk }
        return target.deviceName
    }

    static func illegalTargetMessage(_ target: FirstInstallTarget) -> String {
        if target.isDFU {
            return "This device is in DFU mode, so it cannot be prepared "
                + "here. Skip to the DFU step to flash its bootloader."
        }
        if InstallWizardModel.isSystemDisk(target.bsdDisk) {
            return "Refusing /dev/\(target.bsdDisk): that is the macOS "
                + "startup disk, never an installation target."
        }
        if let refusal = target.rawWriteRefusalMessage {
            return refusal
        }
        return "The device's disk identifier could not be read, so no "
            + "step that writes can run."
    }

    static func isTargetRawWriteRefused(_ target: FirstInstallTarget) -> Bool {
        target.isRawWriteRefused
    }
}
