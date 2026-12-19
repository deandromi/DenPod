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
}
