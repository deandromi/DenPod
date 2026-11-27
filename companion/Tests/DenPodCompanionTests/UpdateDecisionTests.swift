// DenPod companion tests — §7.8's flow decision.
//
// Four outcomes, decided from what is newer: firmware only, bootloader only, both,
// or none. The joint flow's order is the section's, and its dangerous moment is
// carried as a named condition — the current firmware the new bootloader must
// accept — rather than assumed away.

import XCTest
@testable import DenPodCompanion

final class UpdateDecisionTests: XCTestCase {

    private func decision(firmware: DenPodVersion = UpdateFixtures.version(),
                          bootloader: DenPodVersion = UpdateFixtures.version(),
                          deviceFirmware: DenPodVersion = UpdateFixtures.version(),
                          deviceBootloader: DenPodVersion = UpdateFixtures.version(),
                          board: UInt32 = 0x6,
                          deviceBoard: UInt32 = 0x6) -> UpdateDecision {
        UpdateFixtures.manifest(board: board,
                                bootloaderVersion: bootloader,
                                firmwareVersion: firmware)
            .decision(for: UpdateFixtures.device(board: deviceBoard,
                                                 bootloader: deviceBootloader,
                                                 firmware: deviceFirmware))
    }

    // MARK: - the four outcomes

    func testNeitherNewerIsNone() {
        let result = decision(firmware: UpdateFixtures.version(),
                              bootloader: UpdateFixtures.version())
        XCTAssertEqual(result, .none)
        XCTAssertEqual(result.flow, UpdateFlow.none)
        XCTAssertTrue(result.steps.isEmpty)
        XCTAssertTrue(result.conditions.isEmpty)
    }

    func testOnlyFirmwareNewerIsFirmwareOnly() {
        let result = decision(firmware: UpdateFixtures.version(1, 0, 0))
        XCTAssertEqual(result.flow, .firmwareOnly)
        XCTAssertEqual(result.steps, [.installFirmware, .restart])
        XCTAssertTrue(result.conditions.isEmpty)
    }

    func testOnlyBootloaderNewerIsBootloaderOnly() {
        let result = decision(firmware: UpdateFixtures.version(),
                              bootloader: UpdateFixtures.version(1, 0, 0))
        XCTAssertEqual(result.flow, .bootloaderOnly)
        XCTAssertEqual(result.steps, [.dfuBootloader])
    }

    func testBothNewerIsBoth() {
        let result = decision(firmware: UpdateFixtures.version(1, 0, 0),
                              bootloader: UpdateFixtures.version(1, 0, 0))
        XCTAssertEqual(result.flow, .both)
        XCTAssertEqual(result.steps, [.dfuBootloader, .installFirmware, .restart])
    }

    // MARK: - the order is the document's

    func testTheJointFlowFlashesBeforeItInstallsAndRestartsLast() {
        let result = decision(firmware: UpdateFixtures.version(2, 0, 0),
                              bootloader: UpdateFixtures.version(2, 0, 0))
        XCTAssertEqual(result.steps, [.dfuBootloader, .installFirmware, .restart])
        XCTAssertEqual(result.steps.first, .dfuBootloader)
        XCTAssertEqual(result.steps.last, .restart)
    }

    func testABootloaderOnlyFlowDoesNotRestartAndChangesNoFirmware() {
        let result = decision(bootloader: UpdateFixtures.version(2, 0, 0))
        XCTAssertEqual(result.steps, [.dfuBootloader])
        XCTAssertFalse(result.steps.contains(.installFirmware))
        XCTAssertFalse(result.steps.contains(.restart))
    }

    func testAFirmwareOnlyFlowDoesNotTouchTheBootloader() {
        let result = decision(firmware: UpdateFixtures.version(2, 0, 0))
        XCTAssertFalse(result.steps.contains(.dfuBootloader))
    }

    // MARK: - §7.8's dangerous moment, as data

    func testTheJointFlowNamesThePreviousFirmware() {
        let previous = UpdateFixtures.version(1, 4, 0)
        let available = UpdateFixtures.version(2, 0, 0)
        let result = decision(firmware: available,
                              bootloader: UpdateFixtures.version(2, 0, 0),
                              deviceFirmware: previous)

        XCTAssertEqual(result.conditions,
                       [.bootloaderAcceptsPreviousFirmware(
                           bootloader: UpdateFixtures.version(2, 0, 0),
                           previousFirmware: previous)])
        // The condition's firmware is the one on the device now, not the one the
        // joint flow is about to install. Naming the latter would assert the very
        // thing the rule exists to check.
        XCTAssertNotEqual(result.conditions,
                          [.bootloaderAcceptsPreviousFirmware(
                              bootloader: UpdateFixtures.version(2, 0, 0),
                              previousFirmware: available)])
    }

    func testBootloaderOnlyAlsoNamesThePreviousFirmware() {
        // §7.8 says "always accepts the previous firmware version", and after a
        // bootloader-only flash the device stays in that state permanently. The
        // condition is not only for the joint flow.
        let previous = UpdateFixtures.version(1, 4, 0)
        let result = decision(bootloader: UpdateFixtures.version(2, 0, 0),
                              deviceFirmware: previous)
        XCTAssertEqual(result.conditions,
                       [.bootloaderAcceptsPreviousFirmware(
                           bootloader: UpdateFixtures.version(2, 0, 0),
                           previousFirmware: previous)])
    }

    func testAFirmwareOnlyFlowNamesNoBootloaderCondition() {
        let result = decision(firmware: UpdateFixtures.version(2, 0, 0))
        XCTAssertTrue(result.conditions.isEmpty)
    }

    // MARK: - newer only

    func testEqualVersionsAreNotAnUpdate() {
        let same = UpdateFixtures.version(1, 2, 3)
        XCTAssertEqual(decision(firmware: same, bootloader: same,
                                deviceFirmware: same, deviceBootloader: same), .none)
    }

    func testAnOlderManifestIsNotADowngrade() {
        let result = decision(firmware: UpdateFixtures.version(0, 8, 0),
                              bootloader: UpdateFixtures.version(0, 8, 0),
                              deviceFirmware: UpdateFixtures.version(0, 9, 0),
                              deviceBootloader: UpdateFixtures.version(0, 9, 0))
        XCTAssertEqual(result, .none)
    }

    func testANewerBootloaderWithAnOlderFirmwareIsStillBootloaderOnly() {
        // A device on a newer build than the feed: no downgrade of the firmware,
        // but the bootloader the feed offers is newer and stands on its own. The
        // condition names the device's own firmware, which is what the new
        // bootloader will actually run.
        let deviceFirmware = UpdateFixtures.version(1, 5, 0)
        let result = decision(firmware: UpdateFixtures.version(1, 4, 0),
                              bootloader: UpdateFixtures.version(2, 0, 0),
                              deviceFirmware: deviceFirmware)
        XCTAssertEqual(result.flow, .bootloaderOnly)
        XCTAssertEqual(result.conditions,
                       [.bootloaderAcceptsPreviousFirmware(
                           bootloader: UpdateFixtures.version(2, 0, 0),
                           previousFirmware: deviceFirmware)])
    }

    // MARK: - the board

    func testAReleaseForAnotherBoardIsRefused() {
        let result = decision(firmware: UpdateFixtures.version(2, 0, 0),
                              board: 0x6, deviceBoard: 0x7)
        XCTAssertEqual(result, .refused(.wrongBoard(manifest: 0x6, device: 0x7)))
        XCTAssertNil(result.flow)
        XCTAssertTrue(result.steps.isEmpty)
        XCTAssertTrue(result.conditions.isEmpty)
    }

    // MARK: - the vocabulary

    func testTheFlowVocabularyIsTheSections() {
        XCTAssertEqual(UpdateFlow.allCases.map(\.rawValue),
                       ["none", "firmwareOnly", "bootloaderOnly", "both"])
    }
}
