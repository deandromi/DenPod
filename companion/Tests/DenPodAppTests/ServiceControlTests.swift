import Foundation
import XCTest
@testable import DenPodHelper

final class ServiceControlTests: XCTestCase {
    private func status(_ flags: UInt8) -> Data {
        Data([0x44, 0x45, 0x4e, 0x50, 1, flags, 11, 4] + [UInt8](repeating: 0, count: 8))
    }

    func testControlProbeBeforeUnlockAndRelock() throws {
        var requests: [UInt8] = []
        let unlocked = try SCSIPassthrough.controlRequest(.unlock) {
            requests.append($0)
            return self.status($0 == 3 ? 3 : 6)
        }
        XCTAssertEqual(requests, [3, 1])
        XCTAssertFalse(unlocked.isReadOnly)
        XCTAssertEqual(unlocked.refusalCode, 0x040b)
        requests = []
        let locked = try SCSIPassthrough.controlRequest(.relock) {
            requests.append($0)
            return self.status($0 == 3 ? 6 : 7)
        }
        XCTAssertEqual(requests, [3, 2])
        XCTAssertTrue(locked.isReadOnly)
    }

    func testLegacyAndReadOnlyDevicesReceiveOnlyProbe() {
        for data in [Data(), status(1)] {
            var requests: [UInt8] = []
            XCTAssertThrowsError(try SCSIPassthrough.controlRequest(.unlock) {
                requests.append($0)
                return data
            })
            XCTAssertEqual(requests, [3])
        }
    }

    func testMissingPhysicalConfirmationIsNotSuccess() {
        XCTAssertThrowsError(try SCSIPassthrough.controlRequest(.unlock) { _ in self.status(3) }) {
            XCTAssertEqual($0 as? SCSIPassthroughError, .writeProtectedAwaitingConfirm)
        }
    }

    func testAmbiguousUnlockAttemptsBothRelockTransports() {
        let original = SCSIPassthroughError.malformedStatusResponse
        var calls: [String] = []
        let result = SCSIPassthrough.relockAfterAmbiguousUnlock(
            original: original,
            scsiRelock: { calls.append("scsi") },
            controlRelock: { calls.append("control") })
        XCTAssertEqual(calls, ["scsi", "control"])
        XCTAssertEqual(result as? SCSIPassthroughError, original)
    }

    func testAmbiguousUnlockReportsCleanupFailureAfterTryingBothTransports() {
        var calls: [String] = []
        let result = SCSIPassthrough.relockAfterAmbiguousUnlock(
            original: SCSIPassthroughError.malformedStatusResponse,
            scsiRelock: {
                calls.append("scsi")
                throw SCSIPassthroughError.taskFailed("transport lost")
            },
            controlRelock: { calls.append("control") })
        XCTAssertEqual(calls, ["scsi", "control"])
        XCTAssertTrue(result.localizedDescription.contains("SCSI relock failed"))
        XCTAssertTrue(result.localizedDescription.contains("verify read-only mode"))
    }

    /// The nonblocking confirm splits unlock errors into two disjoint
    /// classes: a definitive DATA_PROTECT refusal (the device answered and
    /// confirms it is still read-only — the app retries it inside its
    /// confirmation window) and an ambiguous transport failure (the command
    /// may have landed — relock cleanup, never a retry).
    func testDefinitiveUnlockRefusalIsDisjointFromAmbiguousFailure() {
        XCTAssertTrue(SCSIPassthrough.isDefinitiveUnlockRefusal(
            SCSIPassthroughError.writeProtectedAwaitingConfirm))
        XCTAssertFalse(SCSIPassthrough.isDefinitiveUnlockRefusal(
            SCSIPassthroughError.taskFailed("transport lost")))
        XCTAssertFalse(SCSIPassthrough.isDefinitiveUnlockRefusal(
            SCSIPassthroughError.malformedStatusResponse))
        XCTAssertFalse(SCSIPassthrough.isDefinitiveUnlockRefusal(
            SCSIPassthroughError.exclusiveAccessDenied(-536_870_715)))

        // Only the ambiguous class earns the relock cleanup; a plain refusal
        // provably left the device read-only and is thrown unwrapped so the
        // app never mistakes it for a transport failure.
        XCTAssertFalse(SCSIPassthrough.unlockErrorNeedsRelockCleanup(
            SCSIPassthroughError.writeProtectedAwaitingConfirm))
        XCTAssertTrue(SCSIPassthrough.unlockErrorNeedsRelockCleanup(
            SCSIPassthroughError.taskFailed("transport lost")))
        XCTAssertTrue(SCSIPassthrough.unlockErrorNeedsRelockCleanup(
            SCSIPassthroughError.malformedStatusResponse))
    }

    /// The refusal must still reach the app in the vocabulary
    /// `HelperServiceModeTransport` maps to `hardwareConfirmationPending`,
    /// now that it is thrown without the ambiguous-cleanup wrapper.
    func testDefinitiveRefusalKeepsTheHoldCentreVocabulary() {
        let description = SCSIPassthroughError.writeProtectedAwaitingConfirm.localizedDescription
        XCTAssertTrue(description.localizedCaseInsensitiveContains("DATA_PROTECT"))
        XCTAssertTrue(description.localizedCaseInsensitiveContains("hold Centre"))
    }
}
