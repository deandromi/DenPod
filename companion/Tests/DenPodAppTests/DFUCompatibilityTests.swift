// DenPod companion tests — fail-closed DFU version evidence and the
// device.json writer that must not replace a device report with a manifest.

import Foundation
import XCTest
@testable import DenPodApp
@testable import DenPodCompanion

@MainActor
final class DFUCompatibilityTests: XCTestCase {

    private func version(_ major: UInt16, _ minor: UInt16, _ patch: UInt16) -> DenPodVersion {
        DenPodVersion(major: major, minor: minor, patch: patch)
    }

    private func manifest(firmware: DenPodVersion,
                          bootloader: DenPodVersion,
                          boardID: UInt32 = 6,
                          offersBootloader: Bool = true) throws -> UpdateManifest {
        let bootHash = try XCTUnwrap(ContentHash(String(
            repeating: offersBootloader ? "a" : "0", count: 64)))
        let firmwareHash = try XCTUnwrap(ContentHash(String(repeating: "b", count: 64)))
        let signature = try XCTUnwrap(Ed25519Signature([UInt8](repeating: 1, count: 64)))
        return UpdateManifest(
            boardID: boardID,
            bootloader: UpdateManifest.BootloaderRelease(
                version: bootloader,
                imageLength: offersBootloader ? 1 : 0,
                appleChecksum: 0,
                imageSHA256: bootHash),
            firmware: UpdateManifest.FirmwareRelease(
                version: firmware,
                slot: .zero,
                loadAddress: 0x0800_0000,
                imageLength: 1,
                keyID: 0,
                imageSHA256: firmwareHash,
                signature: signature))
    }

    private func device(firmware: DenPodVersion = DenPodVersion(major: 0, minor: 1, patch: 1),
                        bootloader: DenPodVersion = DenPodVersion(major: 0, minor: 1, patch: 0),
                        boardID: UInt32 = 6,
                        isServiceMode: Bool = false,
                        mountURL: URL? = nil) -> ConnectedDevice {
        ConnectedDevice(
            id: "dfu-compatibility",
            name: "DenPod Classic",
            mountURL: mountURL ?? URL(fileURLWithPath: "/tmp", isDirectory: true),
            bsdDisk: "disk99",
            totalBytes: 1_000_000,
            freeBytes: 500_000,
            version: firmware,
            bootloaderVersion: bootloader,
            boardID: boardID,
            failureCode: nil,
            isServiceMode: isServiceMode)
    }

    private func temporaryDirectory() throws -> URL {
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent("DFUCompatibilityTests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
        return url
    }

    func testMatchingFirmwareAndNewerBootloaderAreCompatible() throws {
        let release = try manifest(firmware: version(0, 1, 1),
                                   bootloader: version(0, 1, 1))
        let compatible = device(firmware: version(0, 1, 1),
                                bootloader: version(0, 1, 0))
        XCTAssertNil(DFUCompatibility.refusal(for: compatible, release: release))

        let sameBootloader = device(firmware: version(0, 1, 1),
                                    bootloader: version(0, 1, 1))
        XCTAssertEqual(
            DFUCompatibility.refusal(for: sameBootloader, release: release),
            .bootloaderNotNewer(release: version(0, 1, 1), reported: version(0, 1, 1)))
    }

    func testMissingAndZeroVersionEvidenceFailsClosed() throws {
        let release = try manifest(firmware: version(0, 1, 1),
                                   bootloader: version(0, 1, 1))
        let zero = version(0, 0, 0)

        XCTAssertEqual(DFUCompatibility.refusal(for: nil, release: release), .missingDevice)
        XCTAssertEqual(
            DFUCompatibility.refusal(for: device(firmware: zero), release: release),
            .missingFirmwareVersion)
        XCTAssertEqual(
            DFUCompatibility.refusal(for: device(bootloader: zero), release: release),
            .missingBootloaderVersion)
        XCTAssertEqual(
            DFUCompatibility.refusal(for: device(boardID: 0), release: release),
            .missingBoard)
    }

    func testStaleMismatchedAndWrongBoardEvidenceFailsClosed() throws {
        let release = try manifest(firmware: version(0, 1, 1),
                                   bootloader: version(0, 1, 1), boardID: 6)

        XCTAssertEqual(
            DFUCompatibility.refusal(
                for: device(firmware: version(0, 1, 0)), release: release),
            .firmwareMismatch(expected: version(0, 1, 1), reported: version(0, 1, 0)))
        XCTAssertEqual(
            DFUCompatibility.refusal(for: device(boardID: 7), release: release),
            .wrongBoard(expected: 6, reported: 7))
    }

    func testWithheldBootloaderAndServiceModeFailClosed() throws {
        let withheld = try manifest(firmware: version(0, 1, 1),
                                    bootloader: version(0, 1, 1),
                                    offersBootloader: false)
        XCTAssertEqual(
            DFUCompatibility.refusal(for: device(), release: withheld),
            .bootloaderWithheld)

        let release = try manifest(firmware: version(0, 1, 1),
                                   bootloader: version(0, 1, 1))
        XCTAssertEqual(
            DFUCompatibility.refusal(for: device(isServiceMode: true), release: release),
            .serviceMode)
    }

    func testGenericWriterPreservesNewerDeviceReportOverStaleManifest() async throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor, secretStore: InMemorySecretStore())
        store.updateFeedURL = ""
        let stale = try manifest(firmware: version(0, 1, 0),
                                 bootloader: version(0, 0, 9))
        store.releaseManifestProvider = { stale }
        monitor.setDevicesForTesting(
            connected: device(firmware: version(0, 1, 1),
                              bootloader: version(0, 1, 0),
                              mountURL: directory),
            attached: nil)

        await store.checkForUpdates()
        XCTAssertEqual(store.activeManifest, stale)
        store.writeDeviceJSONToConnectedDevice()

        let json = try XCTUnwrap(DeviceBootstrap.readDeviceJSON(at: directory))
        XCTAssertEqual(json.version, "0.1.1")
        XCTAssertEqual(json.effectiveBootloaderVersion, "0.1.0")
    }

    func testGenericWriterDoesNotManufactureMissingVersionEvidence() async throws {
        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor, secretStore: InMemorySecretStore())
        store.updateFeedURL = ""
        let release = try manifest(firmware: version(0, 1, 1),
                                   bootloader: version(0, 1, 1))
        store.releaseManifestProvider = { release }
        let zero = version(0, 0, 0)
        monitor.setDevicesForTesting(
            connected: device(firmware: zero, bootloader: zero, mountURL: directory),
            attached: nil)

        await store.checkForUpdates()
        XCTAssertEqual(store.activeManifest, release)
        store.writeDeviceJSONToConnectedDevice()

        let json = try XCTUnwrap(DeviceBootstrap.readDeviceJSON(at: directory))
        XCTAssertNil(json.version)
        XCTAssertNil(json.effectiveBootloaderVersion)
    }
}
