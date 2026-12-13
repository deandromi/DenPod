// DenPod companion app — the installation wizard's step model, with no UI.
//
// `InstallWizardView` draws this model; it does not re-derive it. The point of
// keeping the gates here, as pure values, is that an illegal transition is
// refused by the model itself rather than merely hidden behind a disabled
// button: `advance()` only ever moves to the immediate next step, and only
// when that step's gate predicate holds. A caller that asks out of order —
// flash before the firmware part is verified, eject before the flash — gets a
// named `InstallWizardRefusal` and the model is unchanged.
//
// The order is the owner's end-to-end sequence:
//
//   detect → health → prepare → dfu → flash → verify → eject → done
//
// Gates, in one place:
//
//   * detect: a named device on a whole, non-system disk (`disk0`, the macOS
//     startup disk, is refused by name — the same refusal the helper's
//     `PrivilegedCommand` makes for the write commands).
//   * health: `diskutil verifyVolume` through the helper, read-only, before
//     any write. A dirty or invalid journal is a STOP (AGENTS.md §7): the
//     model records it, blocks every further recording and advance, and offers
//     repair guidance. It never repairs, formats or erases anything.
//   * prepare: claimed && verified raw image && understands-loss &&
//     typed-name-matches — the four facts `PrepareNewDeviceSheet` enforces
//     before its Format button enables — plus the first-install condition the
//     Updates page already applies: the device reports no library.
//   * dfu: an explicit confirmation that the device is in DFU mode.
//   * flash: the firmware part has been verified (the packer's record/hash
//     check, and `UpdatesAndRepairView.verifyFirmwarePart` against the active
//     release manifest when one is present — the mandatory SHA-256 check the
//     Updates page runs before writing sectors).
//   * verify: the flash completed, the verified part is the one recorded, and
//     real proof is held — the helper's on-device read-back captured at flash,
//     or a verified staged `.denpod` — never a silent pass with no check.
//   * eject: the verification was recorded, then the helper unmounts.
//   * done: terminal; the model's image name and SHA-256 are the summary.

import Foundation

/// One step of the guided installation, in the only order it may be walked.
public enum InstallWizardStep: Int, CaseIterable, Identifiable, Sendable {
    case detect
    case health
    case prepare
    case dfu
    case flash
    case verify
    case eject
    case done

    public var id: Int { rawValue }

    /// The step after this one, or nil at `done`.
    public var next: InstallWizardStep? {
        InstallWizardStep(rawValue: rawValue + 1)
    }

    public var title: String {
        switch self {
        case .detect: return "Detect device"
        case .health: return "Check journal"
        case .prepare: return "Prepare new device (format HFS+)"
        case .dfu: return "DFU"
        case .flash: return "Flash firmware"
        case .verify: return "Verify firmware part"
        case .eject: return "Eject"
        case .done: return "Done"
        }
    }
}

/// Why a recording or an advance was refused. Nil means the call succeeded;
/// a refusal value means the model did not change.
public enum InstallWizardRefusal: Equatable, Sendable {
    /// A recording was made at the wrong step; the named step owns it.
    case wrongStep(expected: InstallWizardStep)
    case noDeviceDetected
    case missingBSDDisk
    case systemDisk(String)
    /// The volume check failed (a dirty or invalid journal): terminal until
    /// the wizard is reset. Carries the helper's detail for the guidance.
    case blockedByDirtyJournal(detail: String)
    case healthNotVerified
    case prepareGateUnmet
    case deviceReportsLibrary
    case dfuNotConfirmed
    case firmwareNotVerified
    case invalidFirmwareDigest(String)
    case flashNotCompleted
    /// Verification was asked for with no proof of what landed on the
    /// device: neither the helper's on-device read-back nor a verified
    /// staged `.denpod` package. Nothing is marked verified on no check.
    case missingReadBackProof
    case verificationNotCompleted
    case ejectNotCompleted
    case alreadyDone

    /// The one sentence a page shows for this refusal.
    public var message: String {
        switch self {
        case let .wrongStep(expected):
            return "This belongs to the “\(expected.title)” step."
        case .noDeviceDetected:
            return "No device has been detected yet. Connect a DenPod with a cable."
        case .missingBSDDisk:
            return "The device's disk identifier could not be read, so no step that writes can run."
        case let .systemDisk(disk):
            return "Refusing /dev/\(disk): that is the macOS startup disk, never an installation target."
        case let .blockedByDirtyJournal(detail):
            return detail.isEmpty
                ? InstallWizardModel.dirtyJournalGuidance
                : "\(InstallWizardModel.dirtyJournalGuidance) Check output: \(detail)"
        case .healthNotVerified:
            return "The journal check has not passed yet. Run it before anything is written."
        case .prepareGateUnmet:
            return "The prepare gates are not all met: the disk must be claimed, a verified raw image taken, the loss confirmed, and the device's name typed exactly."
        case .deviceReportsLibrary:
            return "This device reports library items, so it is never formatted here. The first-install format is only for a device that has never been set up."
        case .dfuNotConfirmed:
            return "Confirm that the device is in DFU mode before continuing."
        case .firmwareNotVerified:
            return "The firmware part has not been verified yet. Verify it (SHA-256) before any flash."
        case let .invalidFirmwareDigest(digest):
            return "Refusing firmware digest “\(digest)” — expected a 64-character SHA-256 hex string."
        case .flashNotCompleted:
            return "The firmware has not been flashed yet."
        case .missingReadBackProof:
            return "Verification needs real proof — the helper's on-device read-back, or a verified staged .denpod package. Nothing is marked verified without a check."
        case .verificationNotCompleted:
            return "The firmware verification has not been recorded yet."
        case .ejectNotCompleted:
            return "The device has not been ejected yet."
        case .alreadyDone:
            return "The installation wizard is already done."
        }
    }
}

/// The volume check's verdict. `.dirtyJournal` is the stop state: there is no
/// transition out of it inside the model except `reset()` after the volume has
/// been repaired elsewhere (the Repair flow, never this wizard).
public enum InstallWizardHealth: Equatable, Sendable {
    case unchecked
    case verified(detail: String)
    case dirtyJournal(detail: String)
}

/// §8.8's four prepare facts, as the first-install sheet enforces them before
/// its Format button enables: the disk is claimed (unmounted), a verified raw
/// image exists, the loss is understood, and the device name was typed exactly.
public struct InstallWizardPrepareFacts: Equatable, Sendable {
    public var claimed: Bool
    public var verifiedRawImage: Bool
    public var understandsLoss: Bool
    public var typedNameMatches: Bool

    public init(claimed: Bool = false,
                verifiedRawImage: Bool = false,
                understandsLoss: Bool = false,
                typedNameMatches: Bool = false) {
        self.claimed = claimed
        self.verifiedRawImage = verifiedRawImage
        self.understandsLoss = understandsLoss
        self.typedNameMatches = typedNameMatches
    }

    public static let unmet = InstallWizardPrepareFacts()

    /// All four facts. This is `PrepareNewDeviceSheet.gatesAreMet` with the
    /// claim stated explicitly: the sheet only lets a raw image be taken after
    /// the claim, so a verified image already implies it — here it is a
    /// conjunct in its own right so the gate reads as the sheet behaves.
    public var isMet: Bool {
        claimed && verifiedRawImage && understandsLoss && typedNameMatches
    }
}

/// What detection found, as one value — including the USB serial and
/// Service Mode facts that let a later step re-find the same physical
/// device after a DFU reboot or re-enumeration moved its BSD name, instead
/// of trusting a stale `diskN`. An unmounted Service Mode device reports
/// its serial and whole disk from the bus; `reportsNoLibrary` stays false
/// there because an unmounted volume's library is unknown, not empty.
public struct InstallWizardDetectFacts: Equatable, Sendable {
    public var deviceName: String
    public var bsdDisk: String?
    public var boardID: UInt32
    public var reportsNoLibrary: Bool
    public var usbSerial: String?
    public var isServiceMode: Bool

    public init(deviceName: String,
                bsdDisk: String?,
                boardID: UInt32,
                reportsNoLibrary: Bool,
                usbSerial: String? = nil,
                isServiceMode: Bool = false) {
        self.deviceName = deviceName
        self.bsdDisk = bsdDisk
        self.boardID = boardID
        self.reportsNoLibrary = reportsNoLibrary
        self.usbSerial = usbSerial
        self.isServiceMode = isServiceMode
    }
}

/// The wizard's whole state. A value type with no UI and no I/O: the view
/// performs the helper runs and file work, and records their outcomes here.
public struct InstallWizardModel: Equatable, Sendable {

    public private(set) var step: InstallWizardStep = .detect
    public private(set) var health: InstallWizardHealth = .unchecked

    // Detection facts, recorded once the monitor and a device read agree.
    public private(set) var detectedDeviceName: String?
    public private(set) var detectedBSDDisk: String?
    public private(set) var detectedBoardID: UInt32?
    /// The USB serial reported at detection, when the bus gave one. This is
    /// the identity a live disk is re-resolved against after re-enumeration;
    /// a different serial is a different device, however similar its name.
    public private(set) var detectedUSBSerial: String?
    public private(set) var detectedIsServiceMode = false
    /// The first-install condition: the read snapshot holds no entries.
    public private(set) var deviceReportsNoLibrary = false

    public private(set) var prepareFacts = InstallWizardPrepareFacts.unmet
    /// Prepare was deliberately skipped because the device is already set
    /// up (a guided firmware update on a prepared DenPod is not the
    /// first-install format). Skipping records no prepare facts; it only
    /// opens the gate past prepare, for the later steps' own gates.
    public private(set) var prepareSkipped = false
    public private(set) var alreadyPrepared = false
    public private(set) var dfuConfirmed = false

    // The verified firmware part. Name and digest are what the Done step
    // summarises; they are recorded together, set only by a verification, and
    // cleared together when a different image is chosen.
    public private(set) var firmwareImageName: String?
    public private(set) var firmwareImageSHA256: String?
    public private(set) var firmwarePartVerified = false

    public private(set) var flashCompleted = false
    /// The proof of what landed, captured at flash: the helper's on-device
    /// read-back sentence for a raw write, or the verified staged-package
    /// sentence for a Sync Mode `.denpod`. Verification requires it (or a
    /// proof supplied at verification, from re-verifying the staged
    /// package) — never a silent pass.
    public private(set) var readBackProof: String?
    public private(set) var verificationRecorded = false
    public private(set) var ejected = false

    public init() {}

    /// What a dirty journal is met with: a stop, and the way out is the Repair
    /// flow — never a format, erase or repair attempted from here.
    public static let dirtyJournalGuidance =
        "Stop: the volume check reported a dirty or invalid journal. "
        + "This wizard will not format, erase or repair anything. Close the "
        + "wizard, take a verified raw image and repair the volume with "
        + "Repair & Service Mode on this page, then run the installation again."

    public var hasDetectedDevice: Bool { detectedDeviceName != nil }

    /// Short spellings of the recorded detection facts.
    public var usbSerial: String? { detectedUSBSerial }
    public var isServiceMode: Bool { detectedIsServiceMode }
    public var skipPrepare: Bool { prepareSkipped }

    public var hasReadBackProof: Bool { Self.normalizedProof(readBackProof) != nil }

    public var isBlocked: Bool {
        if case .dirtyJournal = health { return true }
        return false
    }

    /// The prepare step's full gate: §8.8's four facts, and a device that
    /// reports no library (the condition the Updates page's own Prepare
    /// button requires before its sheet may open).
    public var prepareGateIsMet: Bool {
        (prepareFacts.isMet && deviceReportsNoLibrary)
            || (prepareSkipped && alreadyPrepared)
    }

    public var nextStep: InstallWizardStep? { step.next }

    /// Why the advance to `nextStep` would be refused right now, or nil when
    /// it would succeed. The view disables Continue on this and shows its
    /// message; the model still enforces it in `advance()`.
    public var nextStepRefusal: InstallWizardRefusal? {
        if isBlocked {
            if case let .dirtyJournal(detail) = health {
                return .blockedByDirtyJournal(detail: detail)
            }
        }
        guard let next = step.next else { return .alreadyDone }
        switch next {
        case .detect:
            return nil // Unreachable: no step precedes detect.
        case .health:
            return hasDetectedDevice ? nil : .noDeviceDetected
        case .prepare:
            return healthIsVerified ? nil : .healthNotVerified
        case .dfu:
            // An already-prepared device skips the first-install format
            // cleanly: it may well report a library, which is exactly why
            // the format is not offered — not a reason to dead-end here.
            if prepareSkipped && alreadyPrepared { return nil }
            if !prepareFacts.isMet { return .prepareGateUnmet }
            return deviceReportsNoLibrary ? nil : .deviceReportsLibrary
        case .flash:
            if !healthIsVerified { return .healthNotVerified }
            return dfuConfirmed ? nil : .dfuNotConfirmed
        case .verify:
            if !firmwarePartVerified { return .firmwareNotVerified }
            return flashCompleted ? nil : .flashNotCompleted
        case .eject:
            return verificationRecorded ? nil : .verificationNotCompleted
        case .done:
            return ejected ? nil : .ejectNotCompleted
        }
    }

    public var canAdvance: Bool { nextStepRefusal == nil }

    private var healthIsVerified: Bool {
        if case .verified = health { return true }
        return false
    }

    // MARK: - recordings

    /// Records the detected device. Only at the detect step, only for a named
    /// device on a named, non-system whole disk. The serial and Service
    /// Mode facts default to unknown so a mounted-only detection (and every
    /// existing caller) keeps its meaning.
    @discardableResult
    public mutating func recordDetection(deviceName: String,
                                         bsdDisk: String?,
                                         boardID: UInt32,
                                         reportsNoLibrary: Bool,
                                         usbSerial: String? = nil,
                                         isServiceMode: Bool = false) -> InstallWizardRefusal? {
        recordDetection(InstallWizardDetectFacts(
            deviceName: deviceName,
            bsdDisk: bsdDisk,
            boardID: boardID,
            reportsNoLibrary: reportsNoLibrary,
            usbSerial: usbSerial,
            isServiceMode: isServiceMode))
    }

    /// Records detection from one facts value — the mounted volume's facts,
    /// or an unmounted Service Mode device's bus facts (serial, whole disk,
    /// `reportsNoLibrary == false` because its library is unknown).
    @discardableResult
    public mutating func recordDetection(_ facts: InstallWizardDetectFacts) -> InstallWizardRefusal? {
        if let refusal = blockedRefusal() { return refusal }
        guard step == .detect else { return .wrongStep(expected: .detect) }
        let name = facts.deviceName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !name.isEmpty else { return .noDeviceDetected }
        guard let disk = facts.bsdDisk, !disk.isEmpty else { return .missingBSDDisk }
        guard !Self.isSystemDisk(disk) else { return .systemDisk(disk) }

        detectedDeviceName = name
        detectedBSDDisk = disk
        detectedBoardID = facts.boardID
        deviceReportsNoLibrary = facts.reportsNoLibrary
        detectedUSBSerial = Self.normalizedSerial(facts.usbSerial)
        detectedIsServiceMode = facts.isServiceMode
        return nil
    }

    /// The whole disk the recorded device is on *now*, from live bus facts:
    /// the first non-system whole disk the attached device with the
    /// recorded serial currently claims. A serial mismatch is a different
    /// device and resolves to nil rather than the stale recorded disk; with
    /// no live disk (or no serial ever recorded) the recorded disk stands.
    public func liveBSDDisk(attachedSerial: String?,
                            attachedBSDDisks: [String]) -> String? {
        if let detectedUSBSerial, let attachedSerial,
           Self.normalizedSerial(attachedSerial) != detectedUSBSerial {
            return nil
        }
        if let whole = attachedBSDDisks
            .compactMap(Self.wholeDiskIdentifier)
            .first(where: { !Self.isSystemDisk($0) }) {
            return whole
        }
        return detectedBSDDisk
    }

    /// Records a re-resolved disk once a later step has re-found the device
    /// by serial (the flash step, after DFU/re-enumeration moved the BSD
    /// name). Refuses the startup disk here as detection does.
    @discardableResult
    public mutating func recordReresolvedDisk(_ disk: String,
                                              usbSerial: String? = nil,
                                              isServiceMode: Bool? = nil) -> InstallWizardRefusal? {
        if let refusal = blockedRefusal() { return refusal }
        guard step != .done else { return .alreadyDone }
        let disk = disk.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !disk.isEmpty else { return .missingBSDDisk }
        guard !Self.isSystemDisk(disk) else { return .systemDisk(disk) }
        detectedBSDDisk = disk
        if let usbSerial {
            detectedUSBSerial = Self.normalizedSerial(usbSerial)
        }
        if let isServiceMode {
            detectedIsServiceMode = isServiceMode
        }
        return nil
    }

    /// Records a passing read-only volume check (helper `verify`).
    @discardableResult
    public mutating func recordHealthVerified(detail: String) -> InstallWizardRefusal? {
        if let refusal = refuseUnlessStep(.health) { return refusal }
        health = .verified(detail: detail)
        return nil
    }

    /// Records a failing volume check. This is the stop: from here every
    /// recording and advance is refused until `reset()`, and no step in the
    /// wizard writes anything.
    @discardableResult
    public mutating func recordDirtyJournal(detail: String) -> InstallWizardRefusal? {
        if let refusal = refuseUnlessStep(.health) { return refusal }
        health = .dirtyJournal(detail: detail)
        return nil
    }

    /// Records the prepare facts. The view supplies them from the
    /// first-install sheet's own gates; a partial set is stored honestly and
    /// simply does not open the gate.
    @discardableResult
    public mutating func recordPrepare(_ facts: InstallWizardPrepareFacts) -> InstallWizardRefusal? {
        if let refusal = refuseUnlessStep(.prepare) { return refusal }
        prepareFacts = facts
        // Formatting for real supersedes an earlier skip: the gate must
        // then stand on the facts, not on the stale skip.
        prepareSkipped = false
        alreadyPrepared = false
        return nil
    }

    /// Records that prepare is skipped because the device is already set
    /// up — a guided update, not a first install. No format facts are
    /// claimed; the skip opens the gate past prepare only, and every later
    /// step keeps its own gate (journal, DFU choice, verified part, proof).
    @discardableResult
    public mutating func recordPrepareSkipped(alreadyPrepared: Bool = true) -> InstallWizardRefusal? {
        if let refusal = refuseUnlessStep(.prepare) { return refusal }
        prepareSkipped = true
        self.alreadyPrepared = alreadyPrepared
        return nil
    }

    /// Records (or withdraws) the explicit DFU confirmation.
    @discardableResult
    public mutating func recordDFUConfirmed(_ confirmed: Bool) -> InstallWizardRefusal? {
        if let refusal = refuseUnlessStep(.dfu) { return refusal }
        dfuConfirmed = confirmed
        return nil
    }

    /// Records a verified firmware part: its source name and the SHA-256 that
    /// was checked. Only at the flash step, only for a well-formed digest.
    /// Recording a new part replaces the old facts and clears any flash or
    /// verification recorded against them.
    @discardableResult
    public mutating func recordFirmwarePartVerified(imageName: String,
                                                    sha256: String) -> InstallWizardRefusal? {
        if let refusal = refuseUnlessStep(.flash) { return refusal }
        let name = imageName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !name.isEmpty else { return .firmwareNotVerified }
        guard Self.isSHA256Hex(sha256) else { return .invalidFirmwareDigest(sha256) }

        firmwareImageName = name
        firmwareImageSHA256 = sha256.lowercased()
        firmwarePartVerified = true
        flashCompleted = false
        readBackProof = nil
        verificationRecorded = false
        ejected = false
        return nil
    }

    /// Withdraws a firmware verification — the image changed, or its check
    /// failed after all. Flash and verification recorded against the old part
    /// go with it.
    @discardableResult
    public mutating func clearFirmwareVerification() -> InstallWizardRefusal? {
        if let refusal = refuseUnlessStep(.flash) { return refusal }
        firmwareImageName = nil
        firmwareImageSHA256 = nil
        firmwarePartVerified = false
        flashCompleted = false
        readBackProof = nil
        verificationRecorded = false
        ejected = false
        return nil
    }

    /// Records that the verified part was written, with the proof of what
    /// landed when the write produced one: the helper's on-device read-back
    /// sentence (`outcome.stdout`) for a raw write, or the staged-package
    /// sentence for a Sync Mode `.denpod`. Refused — the flash-before-verify
    /// refusal — until `recordFirmwarePartVerified` has succeeded. A flash
    /// recorded without proof may still stand as *attempted*; verification
    /// is the step that refuses to pass without proof.
    @discardableResult
    public mutating func recordFlashCompleted(
        readBackProof suppliedProof: String? = nil
    ) -> InstallWizardRefusal? {
        if let refusal = refuseUnlessStep(.flash) { return refusal }
        guard firmwarePartVerified else { return .firmwareNotVerified }
        guard dfuConfirmed else { return .dfuNotConfirmed }
        flashCompleted = true
        if let proof = Self.normalizedProof(suppliedProof) {
            readBackProof = proof
        }
        return nil
    }

    /// Records the post-flash verification of the part that was written: the
    /// same named part, verified, with the flash behind it — and real proof.
    /// The proof is the one supplied here (a staged `.denpod` re-verified
    /// against the manifest at this step) or the one captured at flash (the
    /// helper's read-back). With neither, the recording is refused as
    /// `.missingReadBackProof` and the model is unchanged: verification is
    /// never recorded on no check, least of all when no package remains.
    @discardableResult
    public mutating func recordVerificationConfirmed(
        readBackProof suppliedProof: String? = nil
    ) -> InstallWizardRefusal? {
        if let refusal = refuseUnlessStep(.verify) { return refusal }
        guard firmwarePartVerified else { return .firmwareNotVerified }
        guard flashCompleted else { return .flashNotCompleted }
        guard let proof = Self.normalizedProof(suppliedProof)
            ?? Self.normalizedProof(readBackProof) else {
            return .missingReadBackProof
        }
        readBackProof = proof
        verificationRecorded = true
        return nil
    }

    /// Records the eject. Refused at any earlier step by position, and at the
    /// eject step itself until the verification has been recorded — the
    /// eject-before-flash refusal in both spellings.
    @discardableResult
    public mutating func recordEjected() -> InstallWizardRefusal? {
        if let refusal = refuseUnlessStep(.eject) { return refusal }
        guard verificationRecorded else { return .verificationNotCompleted }
        ejected = true
        return nil
    }

    // MARK: - advancing

    /// Moves to the immediate next step if its gate holds. There is no
    /// skipping, no going back, and no leaving the blocked state this way.
    @discardableResult
    public mutating func advance() -> InstallWizardRefusal? {
        if let refusal = nextStepRefusal { return refusal }
        guard let next = step.next else { return .alreadyDone }
        step = next
        return nil
    }

    /// Back to the first step with nothing recorded. For a wizard reopened
    /// after the volume was repaired elsewhere; the view starts from a fresh
    /// model in the common case.
    public mutating func reset() {
        self = InstallWizardModel()
    }

    // MARK: - reading a health-check failure honestly

    /// What a failed read-only `verifyVolume` run actually says. A helper
    /// refusal (a malformed identifier, a missing `diskutil`, a cancelled
    /// authorisation) is not a dirty journal, and treating it as one
    /// trapped the wizard in the stop state forever — most visibly for a
    /// whole-disk superfloppy volume the helper once rejected by spelling.
    public enum HealthCheckVerdict: Equatable, Sendable {
        case verified
        case dirtyJournal
        case helperError(detail: String)
    }

    /// Classify one helper `verify` outcome. Exit codes 64 (usage and
    /// validation), 69 (the fixed executable is not installed) and 70
    /// (it could not be started) are the helper's own refusals per its
    /// header; anything else that failed is `diskutil`/`fsck_hfs`
    /// reporting the volume itself, which is the dirty-journal stop.
    public static func classifyHealthCheck(ok: Bool,
                                           exitCode: Int32?,
                                           output: String) -> HealthCheckVerdict {
        if ok { return .verified }
        if let exitCode, [64, 69, 70].contains(exitCode) {
            return .helperError(detail: output)
        }
        let lowered = output.lowercased()
        let helperRefusals = [
            "not a bsd", "not a validated", "not an acceptable",
            "denpodhelper was not found", "not found beside the app",
            "required executable is not installed",
            "could not start", "administrator authorization was cancelled",
            "usage:", "unknown command", "refusing to write",
            "no such file or directory",
        ]
        if helperRefusals.contains(where: { lowered.contains($0) }) {
            return .helperError(detail: output)
        }
        return .dirtyJournal
    }

    /// Classify one helper `verify` outcome from all three of its texts at
    /// once: `stdout`, `stderr` and the runner's `displayText` (which is
    /// itself stdout/stderr/error precedence-merged, so a refusal carried
    /// on any one stream is still seen — and seen once).
    public static func classifyHealthCheck(ok: Bool,
                                           exitCode: Int32?,
                                           stdout: String,
                                           stderr: String,
                                           displayText: String) -> HealthCheckVerdict {
        classifyHealthCheck(
            ok: ok, exitCode: exitCode,
            output: combinedDiagnosticOutput(stdout: stdout,
                                             stderr: stderr,
                                             displayText: displayText))
    }

    /// The three diagnostic texts, trimmed, de-duplicated in first-seen
    /// order, and joined — the one string a health verdict is read from
    /// and the one a page can show under Technical details.
    public static func combinedDiagnosticOutput(stdout: String,
                                                stderr: String,
                                                displayText: String) -> String {
        var seen: Set<String> = []
        var parts: [String] = []
        for raw in [stdout, stderr, displayText] {
            let text = raw.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !text.isEmpty, seen.insert(text).inserted else { continue }
            parts.append(text)
        }
        return parts.joined(separator: "\n")
    }

    // MARK: - facts the model states plainly

    /// The startup-disk refusal, stated for a whole-disk identifier: `disk0`
    /// (with any leading zeros) and nothing shorter. The helper's
    /// `PrivilegedCommand` makes the same refusal for its write commands; the
    /// model refuses earlier, at detection, so no later step can be armed
    /// against it. A slice (`disk7s1`) is not a whole disk and is not this
    /// predicate's question.
    public static func isSystemDisk(_ disk: String) -> Bool {
        guard disk.hasPrefix("disk") else { return false }
        let digits = disk.dropFirst(4)
        guard !digits.isEmpty,
              digits.allSatisfy({ $0 >= "0" && $0 <= "9" }) else { return false }
        return digits.drop(while: { $0 == "0" }).isEmpty
    }

    /// The whole-disk identifier inside a BSD name: `disk7s1` → `disk7`,
    /// `disk7` → itself, anything not starting `disk<digits>` → nil.
    public static func wholeDiskIdentifier(_ value: String) -> String? {
        guard value.hasPrefix("disk") else { return nil }
        let digits = value.dropFirst(4).prefix(while: { $0 >= "0" && $0 <= "9" })
        guard !digits.isEmpty else { return nil }
        return "disk\(digits)"
    }

    /// A proof or serial with surrounding whitespace removed, or nil when
    /// nothing but whitespace was supplied — empty proof is no proof.
    static func normalizedProof(_ value: String?) -> String? {
        guard let value else { return nil }
        let trimmed = value.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? nil : trimmed
    }

    static func normalizedSerial(_ value: String?) -> String? {
        normalizedProof(value)
    }

    /// A SHA-256 hex digest: exactly 64 hexadecimal characters.
    public static func isSHA256Hex(_ value: String) -> Bool {
        guard value.count == 64 else { return false }
        return value.allSatisfy { character in
            guard let byte = character.asciiValue else { return false }
            return (48...57).contains(byte)      // 0-9
                || (97...102).contains(byte)     // a-f
                || (65...70).contains(byte)      // A-F
        }
    }

    // MARK: - shared guards

    private func blockedRefusal() -> InstallWizardRefusal? {
        if case let .dirtyJournal(detail) = health {
            return .blockedByDirtyJournal(detail: detail)
        }
        return nil
    }

    private func refuseUnlessStep(_ expected: InstallWizardStep) -> InstallWizardRefusal? {
        if let refusal = blockedRefusal() { return refusal }
        if expected == .health, !hasDetectedDevice { return .noDeviceDetected }
        guard step == expected else { return .wrongStep(expected: expected) }
        return nil
    }
}
