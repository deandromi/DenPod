// DenPod companion app tests — Wave 2A's app- and helper-level fixes.
//
// DFU visibility (Apple `05AC:1227` without an "ipod" product string), the
// whole-disk `diskN` verify/repair spelling, `DEANDRO'S IPOD` as a volume
// name, the helper's MBR 0xDF/DNB1 mirror, the Service Mode SCSI timeout,
// `Presence` sensitivity to serial/BSD changes, the wizard's honest
// health-check classification, and the empty sync that now writes
// `/denpod-index` instead of booting E-09.

import CryptoKit
import XCTest
@testable import DenPodApp
import DenPodCompanion
import DenPodHelper

@MainActor
final class Wave2AFixesTests: XCTestCase {

    // MARK: - DFU visibility

    func testAppleDFUPIDIsRecognisedWithoutAnIPodProductString() {
        for pid in [UInt16(0x1227), 0x1222, 0x1223, 0x1224, 0x1225, 0x1281] {
            let dfu = USBIdentity(vendorID: 0x05AC, productID: pid,
                                  vendorName: "Apple Inc.",
                                  productName: "Apple Mobile Device (DFU Mode)")
            XCTAssertTrue(DeviceSignature.isDFU(dfu), String(pid, radix: 16))
            XCTAssertTrue(DeviceSignature.isDevice(dfu))
        }

        let bare = USBIdentity(vendorID: 0x05AC, productID: 0x1227,
                               vendorName: "Apple Inc.", productName: nil)
        XCTAssertTrue(DeviceSignature.isDFU(bare),
                      "the PID alone is the evidence in DFU")
    }

    func testNonDFUAppleAccessoriesAndNormalDenPodsAreNotDFU() {
        let keyboard = USBIdentity(vendorID: 0x05AC, productID: 0x0261,
                                   vendorName: "Apple Inc.",
                                   productName: "Apple Internal Keyboard / Trackpad")
        XCTAssertFalse(DeviceSignature.isDFU(keyboard))
        XCTAssertFalse(DeviceSignature.isDevice(keyboard))

        let denpod = USBIdentity(vendorID: 0x1209, productID: 0x0001,
                                 vendorName: "DenPod", productName: "DenPod Classic")
        XCTAssertFalse(DeviceSignature.isDFU(denpod))
        XCTAssertTrue(DeviceSignature.isDevice(denpod))
    }

    func testDFUUtilResolvesToAFixedCandidate() {
        let resolved = PrivilegedCommand.resolveDFUUtilPath(
            environment: ["PATH": "/usr/bin:/bin"])
        XCTAssertTrue(
            PrivilegedCommand.dfuUtilCandidatePaths.contains(resolved)
                || resolved.hasSuffix("/dfu-util"),
            resolved)
    }

    // MARK: - whole-disk verify/repair

    func testWholeDiskVerifyAndRepairAreAccepted() throws {
        XCTAssertTrue(PrivilegedCommand.validateBSDVolume("disk7"))
        XCTAssertTrue(PrivilegedCommand.validateBSDVolume("disk7s2"))
        XCTAssertFalse(PrivilegedCommand.validateBSDVolume("disk0"))
        XCTAssertFalse(PrivilegedCommand.validateBSDVolume("disk0s1"),
                       "a slice of the startup disk is refused too")
        XCTAssertFalse(PrivilegedCommand.validateBSDVolume("/dev/disk7"))
        XCTAssertFalse(PrivilegedCommand.validateBSDVolume("disk7x"))

        XCTAssertEqual(try PrivilegedCommand.verifyVolume(bsdSlice: "disk7").arguments(),
                       ["/usr/sbin/diskutil", "verifyVolume", "/dev/disk7"])
        XCTAssertEqual(try PrivilegedCommand.repairVolume(bsdSlice: "disk7").arguments(),
                       ["/usr/sbin/diskutil", "repairVolume", "/dev/disk7"])
        XCTAssertThrowsError(
            try PrivilegedCommand.verifyVolume(bsdSlice: "disk0").arguments()) { error in
            XCTAssertEqual(error as? PrivilegedCommandError, .refusedSystemDisk("disk0"))
        }
    }

    // MARK: - DEANDRO'S IPOD

    func testApostropheVolumeNamePassesValidationAndStaysOneArgument() throws {
        XCTAssertTrue(PrivilegedCommand.validateVolumeName("DEANDRO'S IPOD"))
        XCTAssertTrue(VolumeNameValidator.isValid("DEANDRO'S IPOD"))

        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodWave2AName-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let backup = dir.appendingPathComponent("raw-backup.img")
        let bytes = Data("wave2a-backup-fixture".utf8)
        try bytes.write(to: backup)
        let digest = SHA256.hash(data: bytes).map { String(format: "%02x", $0) }.joined()

        let argv = try PrivilegedCommand
            .prepareNewDevice(bsdDisk: "disk7",
                              volumeName: "DEANDRO'S IPOD",
                              verifiedBackupSHA256: digest,
                              verifiedBackupPath: backup.path)
            .arguments()
        XCTAssertEqual(argv[11], "DEANDRO'S IPOD",
                       "one argv element, never shell syntax")
    }

    // MARK: - the helper's 0xDF/DNB1 mirror

    func testHelperStatePartitionPatchMatchesTheLayout() throws {
        var mbr = [UInt8](repeating: 0, count: 512)
        mbr[446 + 16 + 8] = 0x00
        mbr[446 + 16 + 10] = 0x04
        mbr[510] = 0x55
        mbr[511] = 0xAA

        let patched = try XCTUnwrap(StatePartitionPatch.patchedMBR(Data(mbr)))
        XCTAssertEqual(patched[446 + 16 + 4], 0xDF)
        XCTAssertEqual(StatePartitionPatch.stateStartSector(in: patched), 0x0004_0000)
        XCTAssertNil(StatePartitionPatch.patchedMBR(Data(repeating: 0, count: 512)))

        let bank0 = StatePartitionPatch.bankHeaderSector(sequence: 1)
        XCTAssertEqual([UInt8](bank0.prefix(4)), Array("DNB1".utf8))
        let header = [UInt8](bank0)
        let stored = UInt32(header[16]) | (UInt32(header[17]) << 8)
            | (UInt32(header[18]) << 16) | (UInt32(header[19]) << 24)
        XCTAssertEqual(stored, StatePartitionPatch.crc32c(Array(header[0..<16])))

        // The published CRC-32C check value both implementations pin to.
        XCTAssertEqual(StatePartitionPatch.crc32c(Array("123456789".utf8)), 0xE306_9283)
        XCTAssertEqual(Array(bank0)[0..<20],
                     Array(StatePartitionLayout.bankHeaderSector(sequence: 1))[0..<20],
                     "helper and library mirrors agree byte for byte")
    }

    func testHelperShroudedDecisionMatchesTheLibrary() {
        let sync = ShroudedLUNFacts(usbProductName: "DenPod Classic",
                                    usbVendorID: 0x1209, usbProductID: 0x0001,
                                    wholeDiskLayoutKnown: true)
        XCTAssertEqual(ShroudedLUNDecision.assess(sync), .shroudedSyncLUN)

        let service = ShroudedLUNFacts(usbProductName: "DenPod Service",
                                       usbVendorID: 0x1209, usbProductID: 0x0001)
        XCTAssertEqual(ShroudedLUNDecision.assess(service), .unshroudedWholeDisk)

        XCTAssertEqual(ShroudedLUNDecision.assess(ShroudedLUNFacts()), .unknown)
    }

    // MARK: - Service Mode timeout

    func testServiceUnlockTimeoutCoversTheConfirmationWindow() {
        XCTAssertGreaterThanOrEqual(SCSIPassthrough.taskTimeoutMilliseconds, 15000,
                                    "the device confirmation window exceeds 10 s")
    }

    // MARK: - Presence sensitivity

    func testPresenceChangesTriggerOnDeviceChange() {
        let monitor = DeviceMonitor()
        var changes = 0
        monitor.onDeviceChange = { changes += 1 }

        let attached = AttachedDevice(name: "DenPod Classic",
                                      vendorID: 0x1209, productID: 0x0001,
                                      bsdDisks: ["disk7"], isMounted: false,
                                      serial: "SERIAL-1")
        monitor.setDevicesForTesting(connected: nil, attached: attached)
        XCTAssertEqual(changes, 1)

        monitor.setDevicesForTesting(connected: nil, attached: attached)
        XCTAssertEqual(changes, 1, "the same device again is not a change")

        let swapped = AttachedDevice(name: "DenPod Classic",
                                     vendorID: 0x1209, productID: 0x0001,
                                     bsdDisks: ["disk7"], isMounted: false,
                                     serial: "SERIAL-2")
        monitor.setDevicesForTesting(connected: nil, attached: swapped)
        XCTAssertEqual(changes, 2, "a serial swap on the same cable is a change")

        let redisked = AttachedDevice(name: "DenPod Classic",
                                      vendorID: 0x1209, productID: 0x0001,
                                      bsdDisks: ["disk9"], isMounted: false,
                                      serial: "SERIAL-2")
        monitor.setDevicesForTesting(connected: nil, attached: redisked)
        XCTAssertEqual(changes, 3, "a BSD-node transition is a change")

        let dfu = AttachedDevice(name: "Apple Mobile Device (DFU Mode)",
                                 vendorID: 0x05AC, productID: 0x1227,
                                 bsdDisks: [], isMounted: false, isDFU: true)
        monitor.setDevicesForTesting(connected: nil, attached: dfu)
        XCTAssertEqual(changes, 4, "entering DFU is a change")
    }

    // MARK: - the wizard's health verdict

    func testHealthCheckClassificationSeparatesHelperErrorsFromDirtyJournals() {
        XCTAssertEqual(InstallWizardModel.classifyHealthCheck(
            ok: true, exitCode: 0, output: "volume is OK"), .verified)

        XCTAssertEqual(InstallWizardModel.classifyHealthCheck(
            ok: false, exitCode: 64,
            output: "not a BSD slice identifier (disk<digits>s<digits>): disk7"),
            .helperError(detail: "not a BSD slice identifier (disk<digits>s<digits>): disk7"))

        XCTAssertEqual(InstallWizardModel.classifyHealthCheck(
            ok: false, exitCode: 69,
            output: "required executable is not installed: /usr/sbin/diskutil"),
            .helperError(detail: "required executable is not installed: /usr/sbin/diskutil"))

        XCTAssertEqual(InstallWizardModel.classifyHealthCheck(
            ok: false, exitCode: 1,
            output: "The journal is dirty; fsck_hfs found errors"),
            .dirtyJournal)
    }

    // MARK: - an empty sync writes the index (E-09)

    func testEmptySyncWritesIndexAndDeviceJSON() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodWave2AEmptySync-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor, secretStore: InMemorySecretStore())
        store.updateFeedURL = ""
        let device = ConnectedDevice(
            id: "mock-wave2a",
            name: "DEANDRO'S IPOD",
            mountURL: dir,
            bsdDisk: "disk21",
            totalBytes: 100_000_000,
            freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 2, patch: 1),
            bootloaderVersion: DenPodVersion(major: 1, minor: 4, patch: 0),
            boardID: 0x3647_0001,
            failureCode: nil)
        monitor.setDevicesForTesting(connected: device, attached: nil)
        await store.refreshFromDevice()
        XCTAssertTrue(store.currentPlan?.isEmpty == true)
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: dir.appendingPathComponent(DenPodIndexWriter.fileName).path))

        await store.startSync()

        let indexURL = dir.appendingPathComponent(DenPodIndexWriter.fileName)
        XCTAssertTrue(FileManager.default.fileExists(atPath: indexURL.path),
                      "an empty-plan sync must still leave /denpod-index")
        XCTAssertEqual(try DenPodIndexWriter.readTracks(at: indexURL), [])
        XCTAssertFalse(store.statusMessage?.contains("failed") ?? true,
                       "status: \(store.statusMessage ?? "nil")")

        let json = try XCTUnwrap(DeviceBootstrap.readDeviceJSON(at: dir))
        XCTAssertEqual(json.effectiveBoardID, 0x3647_0001)
        XCTAssertEqual(json.name, "DEANDRO'S IPOD")
    }

    func testBootstrapHelperViaStoreWritesBothFiles() throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodWave2ABootstrap-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let store = CompanionStore(secretStore: InMemorySecretStore())
        try store.writeDeviceBootstrapFiles(at: dir,
                                            deviceName: "DENPOD",
                                            version: "0.1.0",
                                            bootloader: "1.0.0",
                                            boardID: 0x3647_0001)
        XCTAssertTrue(FileManager.default.fileExists(
            atPath: dir.appendingPathComponent(DenPodIndexWriter.fileName).path))
        let json = try XCTUnwrap(DeviceBootstrap.readDeviceJSON(at: dir))
        XCTAssertEqual(json.effectiveBoardID, 0x3647_0001)
        XCTAssertEqual(json.effectiveBootloaderVersion, "1.0.0")
    }
}
