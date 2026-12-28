// DenPod companion app — the automatic Journal Repair wizard's state machine.
//
// Claim the disk, probe the journal, optionally take a verified raw backup,
// unlock Service Mode when it is held read-only, repair, relock and eject —
// in that order, and only in that order. Every dependency that touches a
// process, a disk or the hardware-confirm transport is injectable, so the
// suites drive the whole pipeline with doubles and await it deterministically
// through `awaitPipelineForTesting()`.
//
// A clean journal (the probe's own success) skips backup and repair unless a
// full repair is forced. A helper-level refusal at the probe (cancelled
// authorisation, a missing helper, a timeout) is never read as a dirty
// journal: it fails the pipeline before anything writes.

import Darwin
import Foundation
import Observation
import DenPodCompanion

/// One repair target, as the wizard names it. Distinct from the still-live
/// `RepairTarget` of the manual page so the two never collide in one target.
public struct RepairWizardTarget: Equatable, Sendable {
    public let id: String
    public let name: String
    public let bsdDisk: String?
    public let bsdSlice: String?
    public let isMounted: Bool
    public let failureCode: String?
    public let usbSerial: String?

    public init(id: String, name: String, bsdDisk: String?, bsdSlice: String?,
                isMounted: Bool, failureCode: String? = nil, usbSerial: String? = nil) {
        self.id = id
        self.name = name
        self.bsdDisk = bsdDisk
        self.bsdSlice = bsdSlice
        self.isMounted = isMounted
        self.failureCode = failureCode
        self.usbSerial = usbSerial
    }

    public init(resolved: ResolvedRepairTarget) {
        self.init(id: resolved.id, name: resolved.name, bsdDisk: resolved.bsdDisk,
                  bsdSlice: resolved.bsdSlice, isMounted: resolved.isMounted,
                  failureCode: resolved.failureCode, usbSerial: resolved.usbSerial)
    }

    /// The stable identity a verified backup is kept for: the same device
    /// re-resolved keeps its backup; a different device clears it.
    public var key: String { usbSerial ?? bsdDisk ?? id }
}

/// A raw-image backup the helper proved with its own SHA-256.
public struct RepairVerifiedBackup: Equatable, Sendable {
    public let path: String
    public let sha256: String
    public let bytes: UInt64
    public let verifiedAt: Date

    public init(path: String, sha256: String, bytes: UInt64, verifiedAt: Date) {
        self.path = path
        self.sha256 = sha256
        self.bytes = bytes
        self.verifiedAt = verifiedAt
    }
}

/// Whether the wizard takes a verified raw backup before repairing.
public enum RepairBackupChoice: String, Equatable, Sendable, CaseIterable {
    case skip
    case create
}

/// A completed automatic repair, as the wizard reports it.
public struct RepairWizardSuccess: Equatable, Sendable {
    public let targetName: String
    public let bsdDisk: String
    public let bsdSlice: String
    public let journalWasClean: Bool
    public let ranRepair: Bool
    public let backup: RepairVerifiedBackup?
    public let lostAndFound: [String]
    public let relockedServiceMode: Bool
    public let ejected: Bool
    public let transcript: String
    public let finishedAt: Date

    public init(targetName: String, bsdDisk: String, bsdSlice: String,
                journalWasClean: Bool, ranRepair: Bool,
                backup: RepairVerifiedBackup?, lostAndFound: [String],
                relockedServiceMode: Bool, ejected: Bool,
                transcript: String, finishedAt: Date) {
        self.targetName = targetName
        self.bsdDisk = bsdDisk
        self.bsdSlice = bsdSlice
        self.journalWasClean = journalWasClean
        self.ranRepair = ranRepair
        self.backup = backup
        self.lostAndFound = lostAndFound
        self.relockedServiceMode = relockedServiceMode
        self.ejected = ejected
        self.transcript = transcript
        self.finishedAt = finishedAt
    }
}

/// A refused or failed automatic repair, as the wizard reports it.
public struct RepairWizardFailure: Equatable, Sendable {
    public let stage: String
    public let message: String
    public let detail: String
    public let backup: RepairVerifiedBackup?

    public init(stage: String, message: String, detail: String,
                backup: RepairVerifiedBackup?) {
        self.stage = stage
        self.message = message
        self.detail = detail
        self.backup = backup
    }
}

/// Where the wizard is: idle, or one step of the pipeline, or a verdict.
public enum RepairWizardPhase: Equatable, Sendable {
    case preStart
    case claiming
    case probing
    case backingUp(fraction: Double?, bytesWritten: UInt64, totalBytes: UInt64?)
    case awaitingUnlock(attempt: Int)
    case repairing
    case ejecting
    case succeeded(RepairWizardSuccess)
    case failed(RepairWizardFailure)
}

@Observable
@MainActor
public final class RepairWizardController {

    public typealias HelperRunner = @Sendable ([String], TimeInterval?) async -> DenPodHelperRunner.Outcome
    public typealias TargetResolver = @Sendable () async -> ResolvedRepairTarget?
    public typealias DiskSizeProvider = @Sendable (String) async -> UInt64?
    public typealias FreeSpaceProvider = @Sendable (URL) -> UInt64?
    public typealias FileSizeProvider = @Sendable (URL) -> UInt64?
    public typealias ServiceModeStateProvider = @MainActor () -> (isServiceMode: Bool, isReadOnly: Bool)
    public typealias UnlockRequester = @MainActor () async -> ServiceUnlockOutcome
    public typealias RelockRequester = @MainActor () async -> Void

    public private(set) var phase: RepairWizardPhase = .preStart
    public private(set) var target: RepairWizardTarget?
    public private(set) var isManualTarget: Bool = false
    public private(set) var isResolvingTarget: Bool = false
    public var backupChoice: RepairBackupChoice = .skip
    public private(set) var backupDestinationURL: URL?
    public private(set) var targetDiskBytes: UInt64?
    public private(set) var destinationFreeBytes: UInt64?
    public private(set) var verifiedBackup: RepairVerifiedBackup?
    public private(set) var transcriptLines: [String] = []

    @ObservationIgnored private let targetResolver: TargetResolver
    @ObservationIgnored private let helperRunner: HelperRunner
    @ObservationIgnored private let manualSlice: @Sendable (String) async -> String?
    @ObservationIgnored private let diskSizeProvider: DiskSizeProvider
    @ObservationIgnored private let freeSpaceProvider: FreeSpaceProvider
    @ObservationIgnored private let fileSizeProvider: FileSizeProvider
    @ObservationIgnored private let serviceModeStateProvider: ServiceModeStateProvider
    @ObservationIgnored private let unlockRequester: UnlockRequester
    @ObservationIgnored private let relockRequester: RelockRequester
    @ObservationIgnored private let unlockRetryDelayNanoseconds: UInt64
    @ObservationIgnored private let maxUnlockAttempts: Int
    /// The existing 10-second confirmation window a Centre hold gets. The
    /// bootloader's confirm is nonblocking — it samples the physical hold
    /// and refuses immediately with DATA_PROTECT until Centre has been held
    /// continuously for its confirm interval — so this window, not a
    /// device-side wait, is what a retry loop may spend.
    @ObservationIgnored private let unlockConfirmationWindowNanoseconds: UInt64
    @ObservationIgnored private let backupPollIntervalNanoseconds: UInt64

    @ObservationIgnored private var pipelineTask: Task<Void, Never>?
    @ObservationIgnored private var resolveTask: Task<Void, Never>?
    @ObservationIgnored private var resolveGeneration: UInt64 = 0
    @ObservationIgnored private var lastForceRepair: Bool = false

    public init(
        targetResolver: @escaping TargetResolver = { nil },
        helperRunner: @escaping HelperRunner = { args, timeout in
            await DenPodHelperRunner.run(args, timeoutSeconds: timeout)
        },
        diskSizeProvider: @escaping DiskSizeProvider = { _ in nil },
        manualSlice: @escaping @Sendable (String) async -> String? = { disk in
            let plist = RepairWizardController.safeDiskutilListPlist(wholeDisk: disk)
            return RepairTargetResolver.findHFSSlice(inPlist: plist, wholeDisk: disk)
        },
        freeSpaceProvider: @escaping FreeSpaceProvider = { url in
            let attrs = try? FileManager.default.attributesOfFileSystem(forPath: url.path)
            return (attrs?[.systemFreeSize] as? NSNumber)?.uint64Value
        },
        fileSizeProvider: @escaping FileSizeProvider = { url in
            let attrs = try? FileManager.default.attributesOfItem(atPath: url.path)
            return (attrs?[.size] as? NSNumber)?.uint64Value
        },
        serviceModeStateProvider: @escaping ServiceModeStateProvider = {
            (isServiceMode: false, isReadOnly: false)
        },
        unlockRequester: @escaping UnlockRequester = {
            ServiceUnlockOutcome.failed("Service Mode unlock is not available.")
        },
        relockRequester: @escaping RelockRequester = {},
        unlockRetryDelayNanoseconds: UInt64 = 250_000_000,
        maxUnlockAttempts: Int = 40,
        unlockConfirmationWindowNanoseconds: UInt64 = 10_000_000_000,
        backupPollIntervalNanoseconds: UInt64 = 500_000_000
    ) {
        self.targetResolver = targetResolver
        self.helperRunner = helperRunner
        self.manualSlice = manualSlice
        self.diskSizeProvider = diskSizeProvider
        self.freeSpaceProvider = freeSpaceProvider
        self.fileSizeProvider = fileSizeProvider
        self.serviceModeStateProvider = serviceModeStateProvider
        self.unlockRequester = unlockRequester
        self.relockRequester = relockRequester
        self.unlockRetryDelayNanoseconds = unlockRetryDelayNanoseconds
        self.maxUnlockAttempts = maxUnlockAttempts
        self.unlockConfirmationWindowNanoseconds = unlockConfirmationWindowNanoseconds
        self.backupPollIntervalNanoseconds = backupPollIntervalNanoseconds
    }

    // MARK: - computed state

    public var insufficientFreeSpace: Bool {
        guard backupChoice == .create, verifiedBackup == nil,
              let required = targetDiskBytes, let free = destinationFreeBytes else {
            return false
        }
        return required > 0 && free < required
    }

    public var canStart: Bool {
        guard phase == .preStart, !isResolvingTarget,
              target?.bsdDisk != nil,
              target?.bsdSlice != nil else {
            return false
        }
        if backupChoice == .create {
            return verifiedBackup != nil
                || (backupDestinationURL != nil && !insufficientFreeSpace)
        }
        return true
    }

    public var startBlockedReason: String? {
        if canStart { return nil }
        guard let currentTarget = target else {
            return "Connect a DenPod to repair."
        }
        if phase != .preStart {
            return "A repair is already in progress."
        }
        if currentTarget.bsdDisk == nil || currentTarget.bsdSlice == nil {
            return "No HFS+ volume was found on the connected device."
        }
        if backupChoice == .create && verifiedBackup == nil {
            if backupDestinationURL == nil {
                return "Choose where to save the verified raw backup, or skip the backup."
            }
            if insufficientFreeSpace {
                let required = targetDiskBytes.map(Self.formatBytes) ?? "the whole disk"
                let free = destinationFreeBytes.map(Self.formatBytes) ?? "an unknown amount"
                return "Not enough free space at the backup destination (needs \(required), \(free) free)."
            }
        }
        return nil
    }

    public var isActivePipeline: Bool {
        switch phase {
        case .claiming, .probing, .backingUp, .awaitingUnlock, .repairing, .ejecting:
            return true
        case .preStart, .succeeded, .failed:
            return false
        }
    }

    public var canDismiss: Bool {
        switch phase {
        case .backingUp, .repairing, .ejecting:
            return false
        case .preStart, .claiming, .probing, .awaitingUnlock, .succeeded, .failed:
            return true
        }
    }

    // MARK: - target resolution (single-flight by generation)

    /// Resolves the repair target once. Each call supersedes the last by
    /// generation, so a slow earlier resolve can never overwrite a fresher
    /// result. A verified backup survives only while the target's key does.
    public func refreshTarget() async {
        guard !isActivePipeline else { return }
        resolveGeneration &+= 1
        let generation = resolveGeneration
        isResolvingTarget = true
        let task = Task { @MainActor [weak self] in
            guard let self else { return }
            let resolved = await targetResolver()
            guard generation == resolveGeneration else { return }
            guard let resolved else {
                target = nil
                isManualTarget = false
                verifiedBackup = nil
                targetDiskBytes = nil
                isResolvingTarget = false
                return
            }
            let newTarget = RepairWizardTarget(resolved: resolved)
            if target?.key != newTarget.key || target?.bsdDisk != newTarget.bsdDisk {
                verifiedBackup = nil
            }
            target = newTarget
            isManualTarget = false
            if let disk = newTarget.bsdDisk {
                let size = await diskSizeProvider(disk)
                guard generation == resolveGeneration else { return }
                targetDiskBytes = size
            } else {
                targetDiskBytes = nil
            }
            if let destination = backupDestinationURL {
                destinationFreeBytes = freeSpaceProvider(destination.deletingLastPathComponent())
            }
            isResolvingTarget = false
        }
        resolveTask = task
        await task.value
        if generation == resolveGeneration {
            isResolvingTarget = false
        }
    }

    /// Only a confirmed HFS volume can be repaired, including a superfloppy.
    public func selectManualDisk(_ disk: String) async {
        guard !isActivePipeline, !InstallWizardModel.isSystemDisk(disk),
              InstallWizardModel.wholeDiskIdentifier(disk) == disk else { return }
        resolveGeneration &+= 1
        let generation = resolveGeneration
        isResolvingTarget = true
        let size = await diskSizeProvider(disk)
        let slice = await manualSlice(disk)
        guard generation == resolveGeneration else { return }
        isResolvingTarget = false
        target = RepairWizardTarget(id: disk, name: disk, bsdDisk: disk,
                                    bsdSlice: slice, isMounted: false,
                                    failureCode: nil, usbSerial: nil)
        isManualTarget = true
        verifiedBackup = nil
        targetDiskBytes = size
    }

    /// Chooses the backup destination, which selects the create-backup path.
    public func selectBackupDestination(_ url: URL) {
        backupDestinationURL = url
        backupChoice = .create
        destinationFreeBytes = freeSpaceProvider(url.deletingLastPathComponent())
    }

    // MARK: - the automatic pipeline

    /// Starts the one automatic pipeline. A previous run is cancelled first;
    /// a verified backup already held for this target is reused, not redone.
    public func startRepair(forceRepair: Bool = false) {
        guard !isActivePipeline, !isResolvingTarget, let currentTarget = target,
              let disk = currentTarget.bsdDisk,
              let slice = currentTarget.bsdSlice else {
            return
        }
        if backupChoice == .create && verifiedBackup == nil {
            guard backupDestinationURL != nil && !insufficientFreeSpace else {
                return
            }
        }
        lastForceRepair = forceRepair
        pipelineTask?.cancel()
        transcriptLines = []
        phase = .claiming
        pipelineTask = Task {
            await runPipeline(target: currentTarget, disk: disk, slice: slice,
                              forceRepair: forceRepair)
        }
    }

    /// The deterministic completion await for tests: the current pipeline's
    /// own value, not a sleep guessed at its length.
    public func awaitPipelineForTesting() async {
        if let pipelineTask {
            await pipelineTask.value
        }
    }

    /// Repairs even when the journal check reports clean.
    public func runFullRepairAnyway() {
        startRepair(forceRepair: true)
    }

    /// Restarts the pipeline as last run, reusing any verified backup.
    public func retry() {
        startRepair(forceRepair: lastForceRepair)
    }

    public func resetToPreStart() {
        guard !isActivePipeline else { return }
        phase = .preStart
    }

    public func cancel() {
        guard canDismiss else { return }
        pipelineTask?.cancel()
        resolveTask?.cancel()
        if canDismiss && isActivePipeline {
            phase = .preStart
        }
    }

    public func endSession() {
        cancel()
    }

    private var transcriptText: String {
        transcriptLines.joined(separator: "\n")
    }

    private func appendTranscript(_ text: String) {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        if !trimmed.isEmpty {
            transcriptLines.append(trimmed)
        }
    }

    private func fail(stage: String, message: String, backup: RepairVerifiedBackup?) {
        phase = .failed(RepairWizardFailure(stage: stage, message: message,
                                            detail: transcriptText, backup: backup))
    }

    private func targetStillMatches(_ selected: RepairWizardTarget) async -> Bool {
        guard let disk = selected.bsdDisk else { return false }
        if isManualTarget {
            guard let size = await diskSizeProvider(disk) else { return false }
            guard size > 0, size == targetDiskBytes else { return false }
            return await manualSlice(disk) == selected.bsdSlice
        }
        guard let resolved = await targetResolver() else { return false }
        let live = RepairWizardTarget(resolved: resolved)
        return live.key == selected.key && live.bsdDisk == disk && live.bsdSlice == selected.bsdSlice
    }

    private func runPipeline(target currentTarget: RepairWizardTarget,
                             disk: String, slice: String,
                             forceRepair: Bool) async {
        var didUnlock = false
        let matches = await targetStillMatches(currentTarget)
        if Task.isCancelled { return }
        guard matches else {
            fail(stage: "Check Device", message: "The selected volume changed. Reopen Repair with the original iPod connected.", backup: verifiedBackup)
            return
        }

        // 1. Claim: unmount so nothing else writes under the repair.
        phase = .claiming
        let claim = await helperRunner(["unmount", disk], 45)
        appendTranscript(claim.displayText)
        if Task.isCancelled { return }
        guard claim.ok else {
            fail(stage: "Claim Disk", message: claim.displayText, backup: verifiedBackup)
            return
        }

        // 2. Probe: a clean journal needs no backup and no repair. A
        // helper-level refusal is not a dirty journal and fails here.
        phase = .probing
        let probe = await helperRunner(["journal-check", slice], 60)
        appendTranscript(probe.displayText)
        if Task.isCancelled { return }
        let probeCombined = [probe.error, probe.stderr, probe.stdout, probe.displayText]
            .compactMap { $0 }
            .joined(separator: "\n")
        let isTCCBlockedProbe = !probe.ok
            && probeCombined.localizedCaseInsensitiveContains("operation not permitted")
        if isTCCBlockedProbe {
            appendTranscript("Quick raw-device journal check unavailable under macOS TCC without Full Disk Access; continuing directly to macOS Disk Utility repair.")
        } else if Self.isHelperLevelFailure(probe) {
            fail(stage: "Journal Check", message: probe.displayText, backup: verifiedBackup)
            return
        }
        if probe.ok && !forceRepair {
            phase = .ejecting
            let eject = await helperRunner(["eject", disk], 45)
            appendTranscript(eject.displayText)
            if Task.isCancelled { return }
            phase = .succeeded(RepairWizardSuccess(
                targetName: currentTarget.name, bsdDisk: disk, bsdSlice: slice,
                journalWasClean: true, ranRepair: false, backup: verifiedBackup,
                lostAndFound: [], relockedServiceMode: false, ejected: eject.ok,
                transcript: transcriptText, finishedAt: Date()))
            return
        }

        // 3. Backup, only when asked for one and none is verified yet.
        if backupChoice == .create && verifiedBackup == nil {
            guard let destination = backupDestinationURL else {
                fail(stage: "Verified Raw Backup",
                     message: "Choose where to save the verified raw backup.",
                     backup: nil)
                return
            }
            phase = .backingUp(fraction: targetDiskBytes.map { _ in 0.0 },
                               bytesWritten: 0, totalBytes: targetDiskBytes)
            let progressTask = Task { @MainActor [weak self] in
                guard let self else { return }
                while !Task.isCancelled {
                    try? await Task.sleep(nanoseconds: backupPollIntervalNanoseconds)
                    if Task.isCancelled { return }
                    let written = fileSizeProvider(destination) ?? 0
                    let total = targetDiskBytes
                    let fraction: Double? = total.flatMap { sum in
                        sum > 0 ? min(1.0, max(0.0, Double(written) / Double(sum))) : nil
                    }
                    phase = .backingUp(fraction: fraction, bytesWritten: written,
                                       totalBytes: total)
                }
            }
            let backupOutcome = await helperRunner(["raw-image", disk, destination.path], nil)
            progressTask.cancel()
            appendTranscript(backupOutcome.displayText)
            if Task.isCancelled { return }
            guard backupOutcome.ok else {
                fail(stage: "Verified Raw Backup", message: backupOutcome.displayText, backup: nil)
                return
            }
            guard let parsed = Self.parseRawImageResult(stdout: backupOutcome.stdout,
                                                        destinationPath: destination.path) else {
                fail(stage: "Verified Raw Backup",
                     message: "The backup finished without a verified SHA-256 proof.",
                     backup: nil)
                return
            }
            verifiedBackup = parsed
        }

        // 4. Service Mode held read-only must be unlocked by a Centre hold
        // before anything writes. The bootloader's confirm is nonblocking: it
        // samples the physical Centre hold and refuses immediately with
        // DATA_PROTECT until Centre has been held continuously for its
        // confirm interval, so the confirmation window lives here. Only a
        // definitive refusal (`.awaitingHardwareConfirm`) is retried, with a
        // short delay, inside the existing 10-second window and the attempt
        // backstop — never forever, and never an ambiguous transport failure,
        // which the helper has already answered with relock cleanup.
        let serviceState = serviceModeStateProvider()
        if serviceState.isServiceMode && serviceState.isReadOnly {
            let windowStart = Date()
            let windowSeconds = Double(unlockConfirmationWindowNanoseconds) / 1_000_000_000
            var attempt = 0
            while attempt < max(1, maxUnlockAttempts) {
                attempt += 1
                if Task.isCancelled { return }
                phase = .awaitingUnlock(attempt: attempt)
                let unlock = await unlockRequester()
                let state = serviceModeStateProvider()
                if Task.isCancelled {
                    if unlock == .unlocked { await relockRequester() }
                    return
                }
                if unlock == .unlocked || (state.isServiceMode && !state.isReadOnly) {
                    didUnlock = true
                    appendTranscript("Service Mode unlocked on attempt \(attempt).")
                    break
                }
                if case .failed(let message) = unlock {
                    // A failed request is not a Centre refusal. An ambiguous
                    // transport failure may have reached the device — the
                    // helper runs its relock cleanup for exactly those — so
                    // it fails here instead of being retried as a plain
                    // refusal. A cancelled authorization fails too.
                    appendTranscript("Service Mode unlock error: \(message)")
                    fail(stage: "Service Mode Unlock", message: message, backup: verifiedBackup)
                    return
                }
                // `.awaitingHardwareConfirm`: a definitive DATA_PROTECT
                // refusal. Keep holding Centre; retry inside the window.
                appendTranscript("Waiting for Centre hold on DenPod (attempt \(attempt)/\(maxUnlockAttempts))…")
                if attempt >= maxUnlockAttempts { break }
                if Date().timeIntervalSince(windowStart) >= windowSeconds { break }
                try? await Task.sleep(nanoseconds: unlockRetryDelayNanoseconds)
            }
            guard didUnlock else {
                fail(stage: "Service Mode Unlock",
                     message: "Still waiting for Centre confirmation on your DenPod. Nothing was repaired — hold Centre and try again.",
                     backup: verifiedBackup)
                return
            }
            // Verify the status the unlock reported before anything writes:
            // an unlock claim the device still answers read-only is not an
            // unlock, and no repair may run against it.
            let verifiedState = serviceModeStateProvider()
            if verifiedState.isServiceMode && verifiedState.isReadOnly {
                await relockRequester()
                fail(stage: "Service Mode Unlock",
                     message: "The DenPod still reports read-only after the unlock. Nothing was repaired — hold Centre and try again.",
                     backup: verifiedBackup)
                return
            }
        }

        // 5. Repair the journal on the slice.
        let sameDevice = await targetStillMatches(currentTarget)
        guard sameDevice && !Task.isCancelled else {
            if didUnlock { await relockRequester() }
            if !Task.isCancelled {
                fail(stage: "Check Device", message: "The selected volume changed. No repair was started.", backup: verifiedBackup)
            }
            return
        }
        phase = .repairing
        let repair = await helperRunner(["repair", slice], 1260)
        appendTranscript(repair.displayText)
        if Task.isCancelled {
            if didUnlock { await relockRequester() }
            return
        }
        guard repair.ok else {
            if didUnlock {
                await relockRequester()
            }
            fail(stage: "Journal Repair", message: repair.displayText, backup: verifiedBackup)
            return
        }
        let combined = repair.stdout + "\n" + repair.stderr
        // The helper may be unable to run its final raw check under TCC.
        // Verify via Disk Utility in that case, then leave the disk unmounted.
        if combined.contains("Step C: direct raw-device check skipped") {
            let check = await helperRunner(["verify", slice], 1260)
            appendTranscript(check.displayText)
            let unmount = await helperRunner(["unmount", disk], 45)
            appendTranscript(unmount.displayText)
            guard check.ok && unmount.ok else {
                if didUnlock { await relockRequester() }
                fail(stage: "Verify Repair", message: check.ok ? unmount.displayText : check.displayText,
                     backup: verifiedBackup)
                return
            }
        }
        let lost = combined
            .components(separatedBy: .newlines)
            .map { $0.trimmingCharacters(in: .whitespaces) }
            .filter { !$0.isEmpty && $0.localizedCaseInsensitiveContains("lost+found") }

        // 6. Relock what we unlocked, then eject. The relock is verified
        // against the live Service Mode state before it is recorded as
        // success (CC4): a requester that returned without the device
        // actually answering read-only must not be reported as relocked.
        phase = .ejecting
        var relocked = false
        if didUnlock {
            await relockRequester()
            let state = serviceModeStateProvider()
            if state.isReadOnly || !state.isServiceMode {
                relocked = true
                appendTranscript("Service Mode relocked read-only.")
            } else {
                appendTranscript("Service Mode relock was not confirmed: the DenPod still reports writable. Do not disconnect it until it relocks.")
            }
        }
        let eject = await helperRunner(["eject", disk], 45)
        appendTranscript(eject.displayText)
        if Task.isCancelled { return }
        phase = .succeeded(RepairWizardSuccess(
            targetName: currentTarget.name, bsdDisk: disk, bsdSlice: slice,
            journalWasClean: false, ranRepair: true, backup: verifiedBackup,
            lostAndFound: lost, relockedServiceMode: relocked, ejected: eject.ok,
            transcript: transcriptText, finishedAt: Date()))
    }

    /// A probe refusal that is about the helper, not the journal: a named
    /// sysexits code, or a message that says authorisation, installation,
    /// timeout or refusal — never a dirty journal.
    private static func isHelperLevelFailure(_ outcome: DenPodHelperRunner.Outcome) -> Bool {
        guard !outcome.ok else { return false }
        if [64, 69, 70, 124].contains(outcome.exitCode ?? 0) {
            return true
        }
        let text = outcome.displayText
        let needles = ["authorization was cancelled", "user canceled", "not found beside",
                       "not installed", "timed out", "did not respond", "refusing to write"]
        return needles.contains { text.localizedCaseInsensitiveContains($0) }
    }

    private static func formatBytes(_ bytes: UInt64) -> String {
        ByteCountFormatter.string(fromByteCount: Int64(min(bytes, UInt64(Int64.max))),
                                  countStyle: .file)
    }

    // MARK: - static helpers

    /// `diskutil list -plist /dev/<wholeDisk>` with stderr discarded (never
    /// an undrained pipe), stdout drained in the background, and a hard
    /// deadline: SIGTERM, one second, then SIGKILL. Empty on any failure.
    public nonisolated static func safeDiskutilListPlist(wholeDisk: String,
                                                         timeoutSeconds: TimeInterval = 15) -> Data {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/sbin/diskutil")
        process.arguments = ["list", "-plist", "/dev/\(wholeDisk)"]
        process.standardError = FileHandle.nullDevice
        let pipe = Pipe()
        process.standardOutput = pipe

        final class DataBox: @unchecked Sendable {
            var data = Data()
        }
        let box = DataBox()
        let readerDone = DispatchSemaphore(value: 0)
        let processDone = DispatchSemaphore(value: 0)

        do {
            try process.run()
        } catch {
            return Data()
        }
        DispatchQueue.global(qos: .utility).async {
            box.data = pipe.fileHandleForReading.readDataToEndOfFile()
            readerDone.signal()
        }
        DispatchQueue.global(qos: .utility).async {
            process.waitUntilExit()
            processDone.signal()
        }

        if processDone.wait(timeout: .now() + timeoutSeconds) == .timedOut {
            if process.isRunning {
                process.terminate()
            }
            if processDone.wait(timeout: .now() + 1) == .timedOut {
                kill(process.processIdentifier, SIGKILL)
                _ = processDone.wait(timeout: .now() + 1)
            }
            return Data()
        }
        guard process.terminationStatus == 0 else { return Data() }
        if readerDone.wait(timeout: .now() + 2) == .timedOut {
            return Data()
        }
        return box.data
    }

    /// The proof `DenPodHelper raw-image` prints: `bytes=<n> sha256=<hex>`.
    /// Zero bytes or a non-lowercase-hex digest is no proof at all.
    public nonisolated static func parseRawImageResult(stdout: String,
                                                      destinationPath: String) -> RepairVerifiedBackup? {
        func value(for key: String) -> String? {
            for token in stdout.components(separatedBy: .whitespacesAndNewlines) {
                if token.hasPrefix("\(key)=") {
                    return String(token.dropFirst(key.count + 1))
                }
            }
            return nil
        }
        guard let bytesText = value(for: "bytes"), let bytes = UInt64(bytesText), bytes > 0,
              let sha = value(for: "sha256"), sha.count == 64,
              sha.allSatisfy({ ("0"..."9").contains($0) || ("a"..."f").contains($0) }) else {
            return nil
        }
        return RepairVerifiedBackup(path: destinationPath, sha256: sha,
                                    bytes: bytes, verifiedAt: Date())
    }
}

/// Results refer only to files the scanner could actually hash.
struct RepairFileReport: Equatable, Sendable {
    let readable: Int
    let unchanged: Int?
    let changed: [String]
    let missing: [String]
    let complete: Bool

    init(before: [String: ContentHash]?, after: DeviceSnapshot) {
        var current = [String: ContentHash]()
        for entry in after.entries { current[entry.path] = entry.sourceHash }
        for entry in after.lyricsEntries { current[entry.path] = entry.sourceHash }
        readable = current.count
        complete = after.readWasClean
        var same = 0, differences = [String](), absent = [String]()
        for (path, hash) in before ?? [:] {
            if let actual = current[path] {
                if hash == actual { same += 1 } else { differences.append(path) }
            } else if after.readWasClean { absent.append(path) }
        }
        unchanged = before == nil ? nil : same
        changed = differences.sorted()
        missing = absent.sorted()
    }
}
