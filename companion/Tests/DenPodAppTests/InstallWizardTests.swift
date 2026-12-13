// DenPod companion app tests — the install wizard's gates.
//
// The wizard (State/InstallWizard.swift) is a pure model, and these are its
// claims: the happy path walks detect → health → prepare → dfu → flash →
// verify → eject → done in that order and no other; a dirty journal stops the
// model permanently (until a reset after a repair elsewhere); the flash is
// refused before the firmware part is verified; and the eject — and every
// step past it — is refused before the flash and its verification. A refused
// call must leave the model byte-for-byte where it was.

import XCTest
@testable import DenPodApp

final class InstallWizardTests: XCTestCase {

    private let sha256 = String(repeating: "a", count: 64)

    // MARK: - builders

    private func detectedModel(reportsNoLibrary: Bool = true) -> InstallWizardModel {
        var model = InstallWizardModel()
        XCTAssertNil(model.recordDetection(deviceName: "DenPod",
                                           bsdDisk: "disk7",
                                           boardID: 0x1234,
                                           reportsNoLibrary: reportsNoLibrary))
        return model
    }

    private func modelAtHealth() -> InstallWizardModel {
        var model = detectedModel()
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .health)
        return model
    }

    private func modelAtPrepare() -> InstallWizardModel {
        var model = modelAtHealth()
        XCTAssertNil(model.recordHealthVerified(detail: "volume is OK"))
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .prepare)
        return model
    }

    private func modelAtDFU() -> InstallWizardModel {
        var model = modelAtPrepare()
        XCTAssertNil(model.recordPrepare(.allMet))
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .dfu)
        return model
    }

    private func modelAtFlash() -> InstallWizardModel {
        var model = modelAtDFU()
        XCTAssertNil(model.recordDFUConfirmed(true))
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .flash)
        return model
    }

    private func modelAtVerify() -> InstallWizardModel {
        var model = modelAtFlash()
        XCTAssertNil(model.recordFirmwarePartVerified(imageName: "firmware.part",
                                                      sha256: sha256))
        XCTAssertNil(model.recordFlashCompleted(
            readBackProof: "on-device read-back: payload SHA-256 verified"))
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .verify)
        return model
    }

    private func modelAtEject() -> InstallWizardModel {
        var model = modelAtVerify()
        XCTAssertNil(model.recordVerificationConfirmed())
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .eject)
        return model
    }

    // MARK: - happy path

    func testHappyPathAdvancesInOrderThroughEveryStep() {
        var model = InstallWizardModel()
        XCTAssertEqual(model.step, .detect)
        XCTAssertFalse(model.canAdvance)

        var visited: [InstallWizardStep] = [model.step]

        XCTAssertNil(model.recordDetection(deviceName: "DenPod",
                                           bsdDisk: "disk7",
                                           boardID: 0x1234,
                                           reportsNoLibrary: true))
        XCTAssertTrue(model.canAdvance)
        XCTAssertNil(model.advance()); visited.append(model.step)

        XCTAssertNil(model.recordHealthVerified(detail: "volume is OK"))
        XCTAssertNil(model.advance()); visited.append(model.step)

        XCTAssertNil(model.recordPrepare(.allMet))
        XCTAssertNil(model.advance()); visited.append(model.step)

        XCTAssertNil(model.recordDFUConfirmed(true))
        XCTAssertNil(model.advance()); visited.append(model.step)

        XCTAssertNil(model.recordFirmwarePartVerified(imageName: "firmware.part",
                                                      sha256: sha256))
        XCTAssertNil(model.recordFlashCompleted(
            readBackProof: "on-device read-back: payload SHA-256 verified"))
        XCTAssertNil(model.advance()); visited.append(model.step)

        // The proof captured at flash is the proof verification stands on.
        XCTAssertNil(model.recordVerificationConfirmed())
        XCTAssertNil(model.advance()); visited.append(model.step)

        XCTAssertNil(model.recordEjected())
        XCTAssertNil(model.advance()); visited.append(model.step)

        XCTAssertEqual(visited, InstallWizardStep.allCases)
        XCTAssertEqual(model.step, .done)
        XCTAssertEqual(model.firmwareImageName, "firmware.part")
        XCTAssertEqual(model.firmwareImageSHA256, sha256)
        XCTAssertTrue(model.flashCompleted)
        XCTAssertTrue(model.verificationRecorded)
        XCTAssertTrue(model.ejected)
        XCTAssertFalse(model.canAdvance)
        XCTAssertEqual(model.nextStepRefusal, .alreadyDone)
    }

    func testDoneIsTerminal() {
        var model = modelAtEject()
        XCTAssertNil(model.recordEjected())
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .done)

        let before = model
        XCTAssertEqual(model.advance(), .alreadyDone)
        XCTAssertEqual(model, before)
    }

    // MARK: - detect gate

    func testAdvanceWithoutDetectedDeviceIsRefused() {
        var model = InstallWizardModel()
        let before = model
        XCTAssertEqual(model.advance(), .noDeviceDetected)
        XCTAssertEqual(model, before)
        XCTAssertEqual(model.step, .detect)
    }

    func testDetectionRefusesSystemDisk() {
        var model = InstallWizardModel()
        XCTAssertEqual(model.recordDetection(deviceName: "DenPod",
                                             bsdDisk: "disk0",
                                             boardID: 0x1234,
                                             reportsNoLibrary: true),
                       .systemDisk("disk0"))
        XCTAssertFalse(model.hasDetectedDevice)
        XCTAssertNil(model.detectedBSDDisk)
    }

    func testDetectionRefusesMissingBSDDisk() {
        var model = InstallWizardModel()
        XCTAssertEqual(model.recordDetection(deviceName: "DenPod",
                                             bsdDisk: nil,
                                             boardID: 0x1234,
                                             reportsNoLibrary: true),
                       .missingBSDDisk)
        XCTAssertFalse(model.hasDetectedDevice)
    }

    func testSystemDiskPredicate() {
        XCTAssertTrue(InstallWizardModel.isSystemDisk("disk0"))
        XCTAssertTrue(InstallWizardModel.isSystemDisk("disk00"))
        XCTAssertFalse(InstallWizardModel.isSystemDisk("disk7"))
        XCTAssertFalse(InstallWizardModel.isSystemDisk("disk7s1"))
        XCTAssertFalse(InstallWizardModel.isSystemDisk("disk"))
    }

    func testUnmountedServiceModeDetectionTracksUSBSerial() {
        // An unmounted Service Mode device arrives by bus facts, not a
        // mount: whole disk + serial + Service Mode, library unknown
        // (reportsNoLibrary false — never a guessed-empty format).
        var model = InstallWizardModel()
        XCTAssertNil(model.recordDetection(InstallWizardDetectFacts(
            deviceName: "DenPod Service",
            bsdDisk: "disk9",
            boardID: 0,
            reportsNoLibrary: false,
            usbSerial: "SER-1234",
            isServiceMode: true)))
        XCTAssertTrue(model.hasDetectedDevice)
        XCTAssertEqual(model.detectedBSDDisk, "disk9")
        XCTAssertEqual(model.detectedUSBSerial, "SER-1234")
        XCTAssertEqual(model.usbSerial, "SER-1234")
        XCTAssertTrue(model.isServiceMode)
        XCTAssertTrue(model.detectedIsServiceMode)
        XCTAssertFalse(model.deviceReportsNoLibrary)
        XCTAssertTrue(model.canAdvance)

        // The old mounted-only spelling defaults the new facts to unknown.
        var mounted = InstallWizardModel()
        XCTAssertNil(mounted.recordDetection(deviceName: "DenPod",
                                             bsdDisk: "disk7",
                                             boardID: 0x1234,
                                             reportsNoLibrary: true))
        XCTAssertNil(mounted.usbSerial)
        XCTAssertFalse(mounted.isServiceMode)
    }

    func testLiveDiskReresolutionFollowsTheSerialNotTheStaleDisk() {
        var model = InstallWizardModel()
        XCTAssertNil(model.recordDetection(
            deviceName: "DenPod Service",
            bsdDisk: "disk7",
            boardID: 0,
            reportsNoLibrary: false,
            usbSerial: "SER-1234",
            isServiceMode: true))

        // After re-enumeration the same serial is on a new BSD name:
        // the live disk wins over the recorded one.
        XCTAssertEqual(
            model.liveBSDDisk(attachedSerial: "SER-1234",
                              attachedBSDDisks: ["disk9s1", "disk9"]),
            "disk9")
        XCTAssertNil(model.recordReresolvedDisk("disk9",
                                                usbSerial: "SER-1234",
                                                isServiceMode: true))
        XCTAssertEqual(model.detectedBSDDisk, "disk9")

        // A different serial is a different device: no live disk resolves,
        // and the startup disk is refused by name.
        XCTAssertNil(model.liveBSDDisk(attachedSerial: "OTHER-9",
                                       attachedBSDDisks: ["disk11"]))
        XCTAssertEqual(model.recordReresolvedDisk("disk0"), .systemDisk("disk0"))
        XCTAssertEqual(model.detectedBSDDisk, "disk9")
        XCTAssertEqual(InstallWizardModel.wholeDiskIdentifier("disk11s2"), "disk11")
        XCTAssertNil(InstallWizardModel.wholeDiskIdentifier("usb-thing"))
    }

    // MARK: - health gate and the dirty-journal stop

    func testAdvanceFromHealthRequiresTheCheckToHavePassed() {
        var model = modelAtHealth()
        let before = model
        XCTAssertEqual(model.advance(), .healthNotVerified)
        XCTAssertEqual(model, before)
        XCTAssertEqual(model.step, .health)
    }

    func testDirtyJournalStopsTheWizardAndRefusesEverythingAfter() {
        var model = modelAtHealth()
        XCTAssertNil(model.recordDirtyJournal(detail: "journal is dirty"))
        XCTAssertTrue(model.isBlocked)
        XCTAssertEqual(model.health, .dirtyJournal(detail: "journal is dirty"))
        XCTAssertEqual(model.step, .health)

        let guidance = InstallWizardModel.dirtyJournalGuidance
        XCTAssertTrue(guidance.localizedCaseInsensitiveContains("Stop"))
        XCTAssertTrue(guidance.localizedCaseInsensitiveContains("repair"))
        XCTAssertTrue(guidance.localizedCaseInsensitiveContains("will not format"))

        let blocked = model
        XCTAssertEqual(model.advance(),
                       .blockedByDirtyJournal(detail: "journal is dirty"))
        XCTAssertEqual(model.recordPrepare(.allMet),
                       .blockedByDirtyJournal(detail: "journal is dirty"))
        XCTAssertEqual(model.recordDFUConfirmed(true),
                       .blockedByDirtyJournal(detail: "journal is dirty"))
        XCTAssertEqual(model.recordFirmwarePartVerified(imageName: "firmware.part",
                                                        sha256: sha256),
                       .blockedByDirtyJournal(detail: "journal is dirty"))
        XCTAssertEqual(model, blocked)
    }

    func testDirtyJournalCannotBeOverwrittenByARecoveryClaim() {
        var model = modelAtHealth()
        XCTAssertNil(model.recordDirtyJournal(detail: "journal is dirty"))
        XCTAssertEqual(model.recordHealthVerified(detail: "volume is OK"),
                       .blockedByDirtyJournal(detail: "journal is dirty"))
        XCTAssertEqual(model.health, .dirtyJournal(detail: "journal is dirty"))
    }

    func testClassifyHealthCheckOnCombinedDiagnosticOutput() {
        // A helper refusal carried on stderr (while stdout is empty and
        // displayText repeats it) is a helper error, seen once.
        XCTAssertEqual(
            InstallWizardModel.combinedDiagnosticOutput(
                stdout: "  ",
                stderr: "DenPodHelper was not found beside the app.",
                displayText: "DenPodHelper was not found beside the app."),
            "DenPodHelper was not found beside the app.")
        XCTAssertEqual(
            InstallWizardModel.combinedDiagnosticOutput(
                stdout: "line one\n", stderr: "line one", displayText: "line two"),
            "line one\nline two")
        if case .helperError = InstallWizardModel.classifyHealthCheck(
            ok: false, exitCode: 1,
            stdout: "",
            stderr: "DenPodHelper was not found beside the app.",
            displayText: "DenPodHelper was not found beside the app.") {
        } else {
            XCTFail("a helper refusal on any stream must classify as helperError")
        }

        // A volume failure in the combined text is the dirty-journal stop.
        XCTAssertEqual(
            InstallWizardModel.classifyHealthCheck(
                ok: false, exitCode: 1,
                stdout: "",
                stderr: "fsck_hfs: journal is dirty",
                displayText: "fsck_hfs: journal is dirty"),
            .dirtyJournal)

        // And a passing run is verified whatever the streams say.
        XCTAssertEqual(
            InstallWizardModel.classifyHealthCheck(
                ok: true, exitCode: 0,
                stdout: "volume is OK", stderr: "", displayText: "volume is OK"),
            .verified)
    }

    func testResetAfterADirtyJournalClearsTheStop() {
        var model = modelAtHealth()
        XCTAssertNil(model.recordDirtyJournal(detail: "journal is dirty"))
        model.reset()
        XCTAssertEqual(model, InstallWizardModel())
        XCTAssertFalse(model.isBlocked)
    }

    // MARK: - prepare gate

    func testPrepareGateRequiresEveryFact() {
        let incomplete: [InstallWizardPrepareFacts] = [
            InstallWizardPrepareFacts(claimed: false, verifiedRawImage: true,
                                      understandsLoss: true, typedNameMatches: true),
            InstallWizardPrepareFacts(claimed: true, verifiedRawImage: false,
                                      understandsLoss: true, typedNameMatches: true),
            InstallWizardPrepareFacts(claimed: true, verifiedRawImage: true,
                                      understandsLoss: false, typedNameMatches: true),
            InstallWizardPrepareFacts(claimed: true, verifiedRawImage: true,
                                      understandsLoss: true, typedNameMatches: false),
            .unmet,
        ]

        for facts in incomplete {
            var model = modelAtPrepare()
            XCTAssertNil(model.recordPrepare(facts))
            XCTAssertFalse(model.prepareGateIsMet, "\(facts)")
            let before = model
            XCTAssertEqual(model.advance(), .prepareGateUnmet, "\(facts)")
            XCTAssertEqual(model, before, "\(facts)")
            XCTAssertEqual(model.step, .prepare, "\(facts)")
        }
    }

    func testPrepareGateIsMetWhenAllFactsHold() {
        var model = modelAtPrepare()
        XCTAssertNil(model.recordPrepare(.allMet))
        XCTAssertTrue(model.prepareGateIsMet)
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .dfu)
    }

    func testSkippingPrepareWhenAlreadyPreparedOpensTheGatePastIt() {
        // A guided update on an already-set-up DenPod: it reports a
        // library, so no format is ever offered — but skipping prepare
        // cleanly (recording no format facts) opens the gate to DFU.
        var model = detectedModel(reportsNoLibrary: false)
        XCTAssertEqual(model.recordPrepareSkipped(),
                       .wrongStep(expected: .prepare))
        XCTAssertNil(model.advance())
        XCTAssertNil(model.recordHealthVerified(detail: "volume is OK"))
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .prepare)
        XCTAssertFalse(model.prepareGateIsMet)

        XCTAssertNil(model.recordPrepareSkipped())
        XCTAssertTrue(model.prepareSkipped)
        XCTAssertTrue(model.skipPrepare)
        XCTAssertTrue(model.alreadyPrepared)
        XCTAssertEqual(model.prepareFacts, .unmet)
        XCTAssertTrue(model.prepareGateIsMet)
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .dfu)

        // Recording real prepare facts afterwards supersedes the skip.
        var formatted = modelAtPrepare()
        XCTAssertNil(formatted.recordPrepareSkipped(alreadyPrepared: false))
        XCTAssertFalse(formatted.prepareGateIsMet)
        XCTAssertEqual(formatted.advance(), .prepareGateUnmet)
    }

    func testDeviceReportingALibraryIsNeverPrepared() {
        var model = detectedModel(reportsNoLibrary: false)
        XCTAssertNil(model.advance())
        XCTAssertNil(model.recordHealthVerified(detail: "volume is OK"))
        XCTAssertNil(model.advance())
        XCTAssertNil(model.recordPrepare(.allMet))
        XCTAssertFalse(model.prepareGateIsMet)

        let before = model
        XCTAssertEqual(model.advance(), .deviceReportsLibrary)
        XCTAssertEqual(model, before)
        XCTAssertEqual(model.step, .prepare)
    }

    // MARK: - DFU gate

    func testAdvanceToFlashRequiresDFUConfirmation() {
        var model = modelAtDFU()
        let before = model
        XCTAssertEqual(model.advance(), .dfuNotConfirmed)
        XCTAssertEqual(model, before)
        XCTAssertEqual(model.step, .dfu)

        XCTAssertNil(model.recordDFUConfirmed(true))
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .flash)
    }

    func testWithdrawingDFUConfirmationClosesTheGateAgain() {
        var model = modelAtDFU()
        XCTAssertNil(model.recordDFUConfirmed(true))
        XCTAssertNil(model.recordDFUConfirmed(false))
        XCTAssertEqual(model.advance(), .dfuNotConfirmed)
    }

    // MARK: - flash gate (firmware part verified first)

    func testFlashBeforeFirmwareVerificationIsRefused() {
        var model = modelAtFlash()
        let before = model
        XCTAssertEqual(model.recordFlashCompleted(), .firmwareNotVerified)
        XCTAssertEqual(model, before)
        XCTAssertFalse(model.flashCompleted)

        XCTAssertEqual(model.advance(), .firmwareNotVerified)
        XCTAssertEqual(model.step, .flash)
    }

    func testFirmwareVerificationRequiresAWellFormedDigest() {
        var model = modelAtFlash()
        XCTAssertEqual(model.recordFirmwarePartVerified(imageName: "firmware.part",
                                                        sha256: "too-short"),
                       .invalidFirmwareDigest("too-short"))
        XCTAssertFalse(model.firmwarePartVerified)
        XCTAssertEqual(model.recordFlashCompleted(), .firmwareNotVerified)
    }

    func testClearingAVerificationWithdrawsTheFlashWithIt() {
        var model = modelAtFlash()
        XCTAssertNil(model.recordFirmwarePartVerified(imageName: "firmware.part",
                                                      sha256: sha256))
        XCTAssertNil(model.recordFlashCompleted())
        XCTAssertTrue(model.flashCompleted)

        XCTAssertNil(model.clearFirmwareVerification())
        XCTAssertFalse(model.firmwarePartVerified)
        XCTAssertFalse(model.flashCompleted)
        XCTAssertNil(model.firmwareImageName)
        XCTAssertNil(model.firmwareImageSHA256)
        XCTAssertEqual(model.recordFlashCompleted(), .firmwareNotVerified)
    }

    func testRecordingANewPartClearsFlashAndVerificationAgainstTheOldOne() {
        var model = modelAtFlash()
        XCTAssertNil(model.recordFirmwarePartVerified(imageName: "one.part",
                                                      sha256: sha256))
        XCTAssertNil(model.recordFlashCompleted())
        XCTAssertNil(model.recordFirmwarePartVerified(
            imageName: "two.part",
            sha256: String(repeating: "b", count: 64)))
        XCTAssertFalse(model.flashCompleted)
        XCTAssertFalse(model.verificationRecorded)
        XCTAssertEqual(model.firmwareImageName, "two.part")
    }

    // MARK: - verify and eject gates

    func testAdvanceToVerifyRequiresTheFlash() {
        var model = modelAtFlash()
        XCTAssertNil(model.recordFirmwarePartVerified(imageName: "firmware.part",
                                                      sha256: sha256))
        let before = model
        XCTAssertEqual(model.advance(), .flashNotCompleted)
        XCTAssertEqual(model, before)
        XCTAssertEqual(model.step, .flash)
    }

    func testEjectBeforeFlashAndVerificationIsRefused() {
        // At the flash step the eject recording belongs to a step not reached.
        var early = modelAtFlash()
        XCTAssertEqual(early.recordEjected(), .wrongStep(expected: .eject))
        XCTAssertFalse(early.ejected)
        XCTAssertEqual(early.step, .flash)

        // At the verify step an unrecorded verification still refuses the
        // advance to eject, and the eject recording with it.
        var model = modelAtVerify()
        let before = model
        XCTAssertEqual(model.advance(), .verificationNotCompleted)
        XCTAssertEqual(model.recordEjected(), .wrongStep(expected: .eject))
        XCTAssertEqual(model, before)
        XCTAssertFalse(model.ejected)
    }

    func testVerificationCannotBeRecordedBeforeTheFlash() {
        var model = modelAtFlash()
        XCTAssertEqual(model.recordVerificationConfirmed(),
                       .wrongStep(expected: .verify))
        XCTAssertFalse(model.verificationRecorded)
    }

    func testVerifyRequiresRealReadBackProof() {
        // A flash recorded with no proof (and no package left to check)
        // must never silently verify: the recording is refused unchanged.
        var model = modelAtFlash()
        XCTAssertNil(model.recordFirmwarePartVerified(imageName: "firmware.part",
                                                      sha256: sha256))
        XCTAssertNil(model.recordFlashCompleted())
        XCTAssertNil(model.readBackProof)
        XCTAssertFalse(model.hasReadBackProof)
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .verify)

        let before = model
        XCTAssertEqual(model.recordVerificationConfirmed(),
                       .missingReadBackProof)
        XCTAssertEqual(model, before)
        XCTAssertFalse(model.verificationRecorded)
        XCTAssertEqual(model.recordVerificationConfirmed(readBackProof: "   "),
                       .missingReadBackProof)
        XCTAssertEqual(model, before)

        // A verified staged-package proof supplied at verification counts.
        XCTAssertNil(model.recordVerificationConfirmed(
            readBackProof: "Staged .denpod package re-verified on the volume"))
        XCTAssertTrue(model.verificationRecorded)
        XCTAssertEqual(model.readBackProof,
                       "Staged .denpod package re-verified on the volume")
    }

    func testFlashCapturedProofSatisfiesVerification() {
        var model = modelAtVerify()
        XCTAssertEqual(model.readBackProof,
                       "on-device read-back: payload SHA-256 verified")
        XCTAssertTrue(model.hasReadBackProof)
        XCTAssertNil(model.recordVerificationConfirmed())
        XCTAssertTrue(model.verificationRecorded)

        // A new part clears the old part's proof with its flash.
        var reflashed = modelAtFlash()
        XCTAssertNil(reflashed.recordFirmwarePartVerified(
            imageName: "one.part", sha256: sha256))
        XCTAssertNil(reflashed.recordFlashCompleted(
            readBackProof: "on-device read-back: one"))
        XCTAssertNil(reflashed.recordFirmwarePartVerified(
            imageName: "two.part",
            sha256: String(repeating: "b", count: 64)))
        XCTAssertNil(reflashed.readBackProof)
        XCTAssertFalse(reflashed.flashCompleted)
    }

    func testAdvanceToDoneRequiresTheEject() {
        var model = modelAtEject()
        let before = model
        XCTAssertEqual(model.advance(), .ejectNotCompleted)
        XCTAssertEqual(model, before)
        XCTAssertEqual(model.step, .eject)

        XCTAssertNil(model.recordEjected())
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .done)
    }

    // MARK: - wrong-step recordings

    func testRecordingsAtTheWrongStepAreRefusedAndChangeNothing() {
        var model = InstallWizardModel()
        let before = model
        // Health additionally requires a detected device, which is named first.
        XCTAssertEqual(model.recordHealthVerified(detail: "volume is OK"),
                       .noDeviceDetected)
        XCTAssertEqual(model.recordPrepare(.allMet),
                       .wrongStep(expected: .prepare))
        XCTAssertEqual(model.recordDFUConfirmed(true),
                       .wrongStep(expected: .dfu))
        XCTAssertEqual(model.recordFlashCompleted(),
                       .wrongStep(expected: .flash))
        XCTAssertEqual(model.recordEjected(),
                       .wrongStep(expected: .eject))
        XCTAssertEqual(model, before)
    }

    func testNoStepCanBeSkipped() {
        // Even with later facts recorded out of turn — which are themselves
        // refused above — advance() moves one step at a time under its gate.
        var model = detectedModel()
        XCTAssertNil(model.advance())
        XCTAssertEqual(model.step, .health)
        XCTAssertEqual(model.advance(), .healthNotVerified)
        XCTAssertEqual(model.step, .health)
    }
}

private extension InstallWizardPrepareFacts {
    static let allMet = InstallWizardPrepareFacts(
        claimed: true,
        verifiedRawImage: true,
        understandsLoss: true,
        typedNameMatches: true)
}
