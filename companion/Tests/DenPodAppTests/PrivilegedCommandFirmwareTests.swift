// DenPod companion app tests — §7.9's firmware write, before it can run.
//
// The firmware install is the one command in the allowlist that writes sectors
// of a real disk. The claims this suite holds it to:
//
//   * the args are one executable and six argv elements, never a shell string;
//   * `disk0` — the macOS startup disk — is refused by name, in every spelling
//     whose number is zero, however well-formed it looks;
//   * an image path with `..`, a URL, a control character or an extension the
//     format does not have is refused before an argument vector exists;
//   * the seek is inside the boot-record area §9.6 defines, and nowhere else;
//   * a valid request produces exactly the `dd` the helper documents.

import XCTest
import DenPodHelper

final class PrivilegedCommandFirmwareTests: XCTestCase {

    private let image = "/Users/dean/DenPod/build/firmware/denpod-firmware.part"
    private let seek: UInt64 = 0x4000

    // MARK: - the fixed argument vector

    func testInstallFirmwareProducesTheFixedDDArgumentVector() throws {
        let argv = try PrivilegedCommand
            .installFirmwarePartition(bsdDisk: "disk4",
                                      partImagePath: image,
                                      seekSectors: seek)
            .arguments()

        XCTAssertEqual(argv, [
            "/bin/dd",
            "if=\(image)",
            "of=/dev/rdisk4",
            "bs=512",
            "seek=16384",
            "conv=sync",
        ])
        XCTAssertEqual(argv.count, 6,
                       "one executable and five arguments, no shell")
    }

    func testSeekIsDecimalInTheArgumentVector() throws {
        let argv = try PrivilegedCommand
            .installFirmwarePartition(bsdDisk: "disk9",
                                      partImagePath: image,
                                      seekSectors: 0x200000)
            .arguments()
        XCTAssertEqual(argv[4], "seek=2097152")
        XCTAssertFalse(argv.joined().contains("0x"),
                       "dd is given a decimal sector, not a Swift literal")
    }

    func testPartAndImgAreBothAccepted() throws {
        for path in ["/tmp/firmware.part", "/tmp/firmware.img"] {
            XCTAssertNoThrow(
                try PrivilegedCommand
                    .installFirmwarePartition(bsdDisk: "disk4",
                                              partImagePath: path,
                                              seekSectors: seek)
                    .arguments(),
                path)
        }
    }

    // MARK: - the startup disk

    func testDiskZeroIsRefusedByItsOwnName() {
        for disk in ["disk0", "disk00", "disk000"] {
            XCTAssertTrue(PrivilegedCommand.isSystemDisk(disk), disk)
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .installFirmwarePartition(bsdDisk: disk,
                                              partImagePath: image,
                                              seekSectors: seek)
                    .arguments(),
                disk) { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .refusedSystemDisk(disk))
            }
        }
    }

    func testDiskZeroWithOtherDigitsIsNotTheSystemDisk() {
        for disk in ["disk1", "disk4", "disk004", "disk090", "disk10"] {
            XCTAssertFalse(PrivilegedCommand.isSystemDisk(disk), disk)
            XCTAssertNoThrow(
                try PrivilegedCommand
                    .installFirmwarePartition(bsdDisk: disk,
                                              partImagePath: image,
                                              seekSectors: seek)
                    .arguments(),
                disk)
        }
    }

    // MARK: - the disk identifier

    func testOnlyABareWholeDiskIsAccepted() {
        for disk in ["/dev/disk4", "disk4s1", "disk", "disk 4", "disk4 ",
                     "disk٤", "", "disk4\n"] {
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .installFirmwarePartition(bsdDisk: disk,
                                              partImagePath: image,
                                              seekSectors: seek)
                    .arguments(),
                disk) { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .invalidBSDDisk(disk))
            }
        }
    }

    // MARK: - the image path

    func testTraversalNetworkAndNonPartImagesAreRefused() {
        let refused = [
            "",
            "/tmp/../firmware.part",
            "firmware..part",
            "https://example.com/firmware.part",
            "/tmp/firmware.txt",
            "/tmp/firmware.dfu",
            "/tmp/firmware",
            "/tmp/firmware.part\n",
        ]
        for path in refused {
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .installFirmwarePartition(bsdDisk: "disk4",
                                              partImagePath: path,
                                              seekSectors: seek)
                    .arguments(),
                path) { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .invalidImagePath(path))
            }
        }
    }

    // MARK: - the seek

    func testSeekIsHeldToTheBootRecordArea() {
        let refused: [UInt64] = [0, 1, 0x3FFF, 0x200001, UInt64.max]
        for value in refused {
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .installFirmwarePartition(bsdDisk: "disk4",
                                              partImagePath: image,
                                              seekSectors: value)
                    .arguments(),
                "\(value)") { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .invalidSeekSectors(value))
            }
        }

        for value in [UInt64(0x4000), UInt64(0x8000), UInt64(0x200000)] {
            XCTAssertNoThrow(
                try PrivilegedCommand
                    .installFirmwarePartition(bsdDisk: "disk4",
                                              partImagePath: image,
                                              seekSectors: value)
                    .arguments(),
                "\(value)")
        }
    }

    // MARK: - a path with spaces is one argument

    func testAPathWithSpacesStaysOneArgument() throws {
        let spaced = "/Users/dean/My Firmware/denpod build.part"
        let argv = try PrivilegedCommand
            .installFirmwarePartition(bsdDisk: "disk4",
                                      partImagePath: spaced,
                                      seekSectors: seek)
            .arguments()
        XCTAssertEqual(argv[1], "if=\(spaced)")
        XCTAssertEqual(argv.count, 6)
    }

    // MARK: - Service Mode SCSI 0xE0 commands

    func testServiceCommandsValidateDiskRefuseSystemDiskAndMatchCDBs() throws {
        let status = try PrivilegedCommand.serviceStatus(bsdDisk: "disk8").validatedServiceTarget()
        XCTAssertEqual(status.bsdDisk, "disk8")
        XCTAssertEqual(status.action, .status)

        let unlock = try PrivilegedCommand.serviceUnlock(bsdDisk: "disk8").validatedServiceTarget()
        XCTAssertEqual(unlock.action, .unlock)

        let relock = try PrivilegedCommand.serviceRelock(bsdDisk: "disk8").validatedServiceTarget()
        XCTAssertEqual(relock.action, .relock)

        for systemDisk in ["disk0", "disk00"] {
            XCTAssertThrowsError(
                try PrivilegedCommand.serviceUnlock(bsdDisk: systemDisk).validatedServiceTarget()
            ) { error in
                XCTAssertEqual(error as? PrivilegedCommandError, .refusedSystemDisk(systemDisk))
            }
        }

        for invalidDisk in ["/dev/disk8", "disk8s1", "disk", ""] {
            XCTAssertThrowsError(
                try PrivilegedCommand.serviceStatus(bsdDisk: invalidDisk).validatedServiceTarget()
            ) { error in
                XCTAssertEqual(error as? PrivilegedCommandError, .invalidBSDDisk(invalidDisk))
            }
        }

        XCTAssertThrowsError(try PrivilegedCommand.serviceStatus(bsdDisk: "disk8").arguments()) { error in
            XCTAssertEqual(error as? PrivilegedCommandError, .scsiExecutedInProcess("service"))
        }

        XCTAssertEqual(SCSIPassthrough.cdb(for: .unlock),
                       [0xE0, 0x44, 0x45, 0x4E, 0x50, 0x01, 0x52, 0x57, 0x4F, 0x4B])
        XCTAssertEqual(SCSIPassthrough.cdb(for: .relock),
                       [0xE0, 0x44, 0x45, 0x4E, 0x50, 0x02, 0x52, 0x4F, 0x4C, 0x4B])
        XCTAssertEqual(SCSIPassthrough.cdb(for: .status),
                       [0xE0, 0x44, 0x45, 0x4E, 0x50, 0x03, 0x00, 0x00, 0x00, 0x00])

        let statusBytes: [UInt8] = [
            0x44, 0x45, 0x4E, 0x50,
            1, 0x05,
            0x2A, 0x00,
            0, 0, 0, 0, 0, 0, 0, 0
        ]
        let decoded = try SCSIPassthrough.decodeStatusPayload(Data(statusBytes))
        XCTAssertEqual(decoded.version, 1)
        XCTAssertTrue(decoded.isReadOnly)
        XCTAssertFalse(decoded.canUnlock)
        XCTAssertTrue(decoded.unlockedOnce)
        XCTAssertEqual(decoded.refusalCode, 0x002A)
    }
}
