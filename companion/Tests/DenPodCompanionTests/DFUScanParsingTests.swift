// DenPod companion tests — DFU scan parsing (`DFUScanParsing.swift`).
//
// The fixtures are the exact lines `tools/mks5lboot/ipoddfu.c` and
// `main.c` print: the `[vid:pid]` found line, the
// `iPod <desc>, mode: <mode>` line and `DFU device state: <int>` on
// success; `no DFU devices found` / `DFU device not found` when nothing
// is there; and `Could not open USB device` with an IOKit return code
// when another process holds the device.

import XCTest
@testable import DenPodCompanion

final class DFUScanParsingTests: XCTestCase {

    // MARK: - detected

    func testClassicDFUOutputParsesToDetectedDevice() {
        let stdout = """
            [INFO] IOKit: found [05ac:1223] release: 0
            [INFO] iPod Nano 3G / Classic, mode: DFU
            [INFO] DFU device state: 2
            """
        let result = DFUScanParser.parse(stdout: stdout, stderr: "", exitCode: 0)

        guard case .detected(let device) = result else {
            return XCTFail("expected .detected, got \(result)")
        }
        XCTAssertEqual(device.vendorID, 0x05AC)
        XCTAssertEqual(device.productID, 0x1223)
        XCTAssertEqual(device.modelName, "iPod Nano 3G / Classic")
        XCTAssertEqual(device.mode, "DFU")
        XCTAssertEqual(device.dfuState, 2)
        XCTAssertEqual(device.usbIdentifierText, "0x05AC:0x1223")
        XCTAssertEqual(device.rawOutput, stdout)
    }

    func testWTFModeOutputParsesToDetectedDevice() {
        let stdout = """
            [INFO] IOKit: found [05ac:1245] release: 0
            [INFO] iPod Classic 2G, mode: WTF
            [INFO] DFU device state: 2
            """
        let result = DFUScanParser.parse(stdout: stdout, stderr: "", exitCode: 0)

        guard case .detected(let device) = result else {
            return XCTFail("expected .detected, got \(result)")
        }
        XCTAssertEqual(device.vendorID, 0x05AC)
        XCTAssertEqual(device.productID, 0x1245)
        XCTAssertEqual(device.modelName, "iPod Classic 2G")
        XCTAssertEqual(device.mode, "WTF")
        XCTAssertEqual(device.dfuState, 2)
        XCTAssertEqual(device.usbIdentifierText, "0x05AC:0x1245")
    }

    func testDetectedParsesUppercaseHexAndStderrDiagnostics() {
        let result = DFUScanParser.parse(
            stdout: "[INFO] IOKit: found [05AC:1223] release: 0\n"
                + "[INFO] iPod Nano 3G / Classic, mode: DFU\n"
                + "[INFO] DFU device state: 2",
            stderr: "  probe note  ",
            exitCode: 0)

        guard case .detected(let device) = result else {
            return XCTFail("expected .detected, got \(result)")
        }
        XCTAssertEqual(device.usbIdentifierText, "0x05AC:0x1223")
        XCTAssertTrue(device.rawOutput.hasSuffix("\nprobe note"))
    }

    func testDetectedDefaultsWhenLinesAreAbsent() {
        let result = DFUScanParser.parse(
            stdout: "[INFO] IOKit: found something\n",
            stderr: "",
            exitCode: 0)

        guard case .detected(let device) = result else {
            return XCTFail("expected .detected, got \(result)")
        }
        XCTAssertEqual(device.vendorID, 0x05AC)
        XCTAssertEqual(device.productID, 0)
        XCTAssertEqual(device.modelName, "Apple DFU Device")
        XCTAssertEqual(device.mode, "DFU")
        XCTAssertNil(device.dfuState)
    }

    // MARK: - not found

    func testNoDeviceOutputIsNotFound() {
        let result = DFUScanParser.parse(
            stdout: "[INFO] IOKit: no DFU devices found\n",
            stderr: "[ERR] DFU device not found\n",
            exitCode: 1)

        guard case .notFound(let text) = result else {
            return XCTFail("expected .notFound, got \(result)")
        }
        XCTAssertEqual(text, "[INFO] IOKit: no DFU devices found\n[ERR] DFU device not found")
    }

    // MARK: - busy / access denied

    func testCouldNotOpenUSBDeviceIsBusyOrAccessDenied() {
        let result = DFUScanParser.parse(
            stdout: "",
            stderr: "[ERR] Could not open USB device (0xe00002c5)\n",
            exitCode: 1)

        guard case .busyOrAccessDenied(let text) = result else {
            return XCTFail("expected .busyOrAccessDenied, got \(result)")
        }
        XCTAssertEqual(text, "[ERR] Could not open USB device (0xe00002c5)")
    }

    func testAccessErrorSpellingsAreBusyOrAccessDenied() {
        for text in [
            "[ERR] Could not open USB device (0xe00002c1)",
            "kIOReturnExclusiveAccess",
            "kIOReturnNotPrivileged",
            "IOKit returned kIOReturnExclusiveAccess (0xe00002c5)",
            "IOKit returned kIOReturnNotPrivileged (0xe00002c1)",
            "not privileged",
            "Permission denied",
            "operation not permitted",
        ] {
            let result = DFUScanParser.parse(stdout: text, stderr: "", exitCode: 1)
            guard case .busyOrAccessDenied = result else {
                return XCTFail("expected .busyOrAccessDenied for \(text), got \(result)")
            }
        }
    }

    // MARK: - isPrivilegeOrAccessError matrix

    func testPrivilegeOrAccessErrorTrueForAccessSpellings() {
        for text in [
            "Could not open USB device",
            "could not open usb device (0xe00002c5)",
            "not privileged",
            "Not Privileged",
            "exclusive access",
            "kIOReturnExclusiveAccess",
            "kioreturnexclusiveaccess",
            "permission denied",
            "Permission Denied",
            "operation not permitted",
            "0xe00002c1",
            "0xe00002c5",
            "kIOReturnNotPrivileged",
            "kioreturnnotprivileged",
            "kIORunNotPrivileged",
        ] {
            XCTAssertTrue(DFUScanParser.isPrivilegeOrAccessError(text), text)
        }
    }

    func testPrivilegeOrAccessErrorFalseForNonAccessFailures() {
        for text in [
            "DFU device not found",
            "dfu device not found",
            "no DFU devices found",
            "No DFU Devices Found",
            "bad dfu image",
            "Bad DFU Image",
            "corrupt firmware",
            "Corrupt Firmware",
            "user canceled",
            "User canceled",
            "administrator authorization was cancelled",
            "Administrator Authorization Was Cancelled",
            "",
        ] {
            XCTAssertFalse(DFUScanParser.isPrivilegeOrAccessError(text), text)
        }
    }
}
