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

import CryptoKit
import XCTest
import DenPodApp
@testable import DenPodHelper

final class PrivilegedCommandFirmwareTests: XCTestCase {

    private let image = "/Users/dean/DenPod/build/firmware/denpod-firmware.part"
    private let seek: UInt64 = 0x4000
    private var backupDir: URL!
    private var backupPath = ""
    private var backupDigest = ""

    override func setUpWithError() throws {
        backupDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodBackupGate-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: backupDir, withIntermediateDirectories: true)
        let url = backupDir.appendingPathComponent("raw-backup.img")
        let bytes = Data("denpod-verified-raw-backup-image-fixture".utf8)
        try bytes.write(to: url)
        backupPath = url.path
        backupDigest = SHA256.hash(data: bytes).map { String(format: "%02x", $0) }.joined()
    }

    override func tearDownWithError() throws {
        if let backupDir {
            try? FileManager.default.removeItem(at: backupDir)
        }
        backupDir = nil
    }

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

    func testUnmountAndRawImageRefuseTheSystemDisk() throws {
        for disk in ["disk0", "disk00", "disk000"] {
            XCTAssertThrowsError(
                try PrivilegedCommand.unmountDisk(bsdDisk: disk).arguments(),
                disk) { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .refusedSystemDisk(disk))
            }
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .rawImageDisk(bsdDisk: disk,
                                  destinationPath: "/tmp/denpod-raw.img")
                    .arguments(),
                disk) { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .refusedSystemDisk(disk))
            }
        }

        // A non-system disk is unaffected by the refusal.
        XCTAssertEqual(
            try PrivilegedCommand.unmountDisk(bsdDisk: "disk7").arguments(),
            ["/usr/sbin/diskutil", "unmountDisk", "/dev/disk7"])
        XCTAssertEqual(
            try PrivilegedCommand
                .rawImageDisk(bsdDisk: "disk7",
                              destinationPath: "/tmp/denpod-raw.img")
                .arguments(),
            ["/bin/dd", "if=/dev/rdisk7", "of=/tmp/denpod-raw.img", "bs=1m"])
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

    // MARK: - §8.8's one format: the first-install partition vector

    func testPrepareNewDeviceProducesTheFixedPartitionVector() throws {
        let argv = try PrivilegedCommand
            .prepareNewDevice(bsdDisk: "disk7",
                              volumeName: "DENPOD",
                              verifiedBackupSHA256: backupDigest,
                              verifiedBackupPath: backupPath)
            .arguments()

        XCTAssertEqual(argv, [
            "/usr/sbin/diskutil",
            "partitionDisk",
            "/dev/disk7",
            "MBR",
            "Free Space", "DENBOOT", "135M",
            "Free Space", "DENSTATE", "68M",
            "JHFS+", "DENPOD", "R",
        ])
        XCTAssertEqual(argv.count, 13,
                       "one executable and twelve arguments, no shell")
        XCTAssertEqual(argv.filter { $0 == "Free Space" }.count, 2,
                       "boot and state stay unformatted; only the music volume is JHFS+")
    }

    func testPrepareNewDeviceKeepsTheVolumeNameAsOneArgument() throws {
        let spaced = "My iPod 2"
        let argv = try PrivilegedCommand
            .prepareNewDevice(bsdDisk: "disk7",
                              volumeName: spaced,
                              verifiedBackupSHA256: backupDigest,
                              verifiedBackupPath: backupPath)
            .arguments()
        XCTAssertEqual(argv[11], spaced)
        XCTAssertEqual(argv[10], "JHFS+")
        XCTAssertEqual(argv[12], "R")
    }

    // MARK: - §8.8 refuses the startup disk and every malformed target

    func testPrepareNewDeviceRefusesTheSystemDiskInEverySpelling() {
        for disk in ["disk0", "disk00", "disk000"] {
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .prepareNewDevice(bsdDisk: disk,
                                      volumeName: "DENPOD",
                                      verifiedBackupSHA256: backupDigest,
                                      verifiedBackupPath: backupPath)
                    .arguments(),
                disk) { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .refusedSystemDisk(disk))
            }
        }
    }

    func testPrepareNewDeviceRefusesInvalidDiskIdentifiers() {
        for disk in ["/dev/disk7", "disk7s1", "disk", "disk 7", "disk7 ",
                     "disk٧", "", "disk7\n"] {
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .prepareNewDevice(bsdDisk: disk,
                                      volumeName: "DENPOD",
                                      verifiedBackupSHA256: backupDigest,
                                      verifiedBackupPath: backupPath)
                    .arguments(),
                disk) { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .invalidBSDDisk(disk))
            }
        }
    }

    func testPrepareNewDeviceRefusesUnsafeVolumeNames() {
        let refused = [
            "",
            "   ",
            String(repeating: "A", count: 32),
            "DENPOD/2",
            "DENPOD:2",
            "..",
            "DEN..POD",
            #"DFA "POD""#,
            #"DFA\POD"#,
            "DFA$POD",
            "DFA`POD`",
            "DFA;POD",
            "DFA|POD",
            "DFA&POD",
            "DFA<POD>",
            " DENPOD",
            "DENPOD ",
            "DENPOD\n",
            "DENPOD\t",
        ]
        for name in refused {
            XCTAssertFalse(PrivilegedCommand.validateVolumeName(name), name)
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .prepareNewDevice(bsdDisk: "disk7",
                                      volumeName: name,
                                      verifiedBackupSHA256: backupDigest,
                                      verifiedBackupPath: backupPath)
                    .arguments(),
                name) { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .invalidVolumeName(name))
            }
        }
    }

    /// One argv element that begins with `-` reaches `diskutil` as an option,
    /// not as the volume's name — refused before any command is built.
    func testLeadingDashVolumeNamesAreRefusedAsOptions() throws {
        for name in ["-f", "--help", "-DENPOD", "-"] {
            XCTAssertFalse(PrivilegedCommand.validateVolumeName(name), name)
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .prepareNewDeviceWithoutBackup(bsdDisk: "disk7",
                                                   volumeName: name)
                    .arguments(),
                name) { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .invalidVolumeName(name))
            }
        }
        // A dash inside the name is a name, not an option.
        XCTAssertTrue(PrivilegedCommand.validateVolumeName("Music-2026"))
    }

    func testPrepareNewDeviceAcceptsAHFSPlusLengthPrintableName() throws {
        let longest = String(repeating: "A", count: 31)
        XCTAssertTrue(PrivilegedCommand.validateVolumeName(longest))
        XCTAssertEqual(
            try PrivilegedCommand
                .prepareNewDevice(bsdDisk: "disk7",
                                  volumeName: longest,
                                  verifiedBackupSHA256: backupDigest,
                                  verifiedBackupPath: backupPath)
                .arguments()[11],
            longest)

        for name in ["DENPOD", "Music-2026", "D.E.N. Pod", "My iPod 2",
                     "DEANDRO'S IPOD", "DFA 'POD'"] {
            XCTAssertTrue(PrivilegedCommand.validateVolumeName(name), name)
            XCTAssertNoThrow(
                try PrivilegedCommand
                    .prepareNewDevice(bsdDisk: "disk7",
                                      volumeName: name,
                                      verifiedBackupSHA256: backupDigest,
                                      verifiedBackupPath: backupPath)
                    .arguments(),
                name)
        }
    }

    func testPrepareNewDeviceRefusesADigestThatIsNot64LowercaseHex() {
        XCTAssertTrue(PrivilegedCommand.validateSHA256Hex(backupDigest))

        let refused = [
            "",
            String(repeating: "a", count: 63),
            String(repeating: "a", count: 65),
            String(repeating: "A", count: 64),
            String(repeating: "g", count: 64),
            String(repeating: "a", count: 63) + " ",
            String(repeating: "a", count: 63) + "\n",
            "0x" + String(repeating: "a", count: 62),
        ]
        for digest in refused {
            XCTAssertFalse(PrivilegedCommand.validateSHA256Hex(digest), digest)
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .prepareNewDevice(bsdDisk: "disk7",
                                      volumeName: "DENPOD",
                                      verifiedBackupSHA256: digest,
                                      verifiedBackupPath: backupPath)
                    .arguments(),
                digest) { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .invalidBackupDigest(digest))
            }
        }
    }

    func testPrepareNewDeviceRefusesMissingEmptyAndTraversalBackupPaths() throws {
        let emptyURL = backupDir.appendingPathComponent("empty.img")
        try Data().write(to: emptyURL)

        let linkURL = backupDir.appendingPathComponent("symlink.img")
        try FileManager.default.createSymbolicLink(atPath: linkURL.path, withDestinationPath: backupPath)

        let badPaths = [
            "",
            "relative/backup.img",
            backupDir.appendingPathComponent("../raw-backup.img").path,
            backupDir.appendingPathComponent("does-not-exist.img").path,
            emptyURL.path,
            linkURL.path,
            backupDir.path,
        ]
        for badPath in badPaths {
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .prepareNewDevice(bsdDisk: "disk7",
                                      volumeName: "DENPOD",
                                      verifiedBackupSHA256: backupDigest,
                                      verifiedBackupPath: badPath)
                    .arguments(),
                badPath) { error in
                XCTAssertEqual(error as? PrivilegedCommandError,
                               .invalidBackupFile(badPath))
            }
        }
    }

    func testPrepareNewDeviceRefusesBackupDigestMismatch() {
        let wrongDigest = String(repeating: "a", count: 64)
        XCTAssertThrowsError(
            try PrivilegedCommand
                .prepareNewDevice(bsdDisk: "disk7",
                                  volumeName: "DENPOD",
                                  verifiedBackupSHA256: wrongDigest,
                                  verifiedBackupPath: backupPath)
                .arguments()) { error in
            XCTAssertEqual(
                error as? PrivilegedCommandError,
                .backupDigestMismatch(expected: wrongDigest, actual: backupDigest))
        }
    }

    // MARK: - the runner the app pages share

    func testRequiresElevationClassifiesEverySubcommand() {
        for subcommand in ["raw-image", "install-firmware", "dfu-flash",
                           "prepare-new-device", "repair",
                           "service-status", "service-unlock", "service-relock",
                           "journal-check"] {
            XCTAssertTrue(DenPodHelperRunner.requiresElevation(subcommand: subcommand),
                          subcommand)
        }
        for subcommand in ["unmount", "verify"] {
            XCTAssertFalse(DenPodHelperRunner.requiresElevation(subcommand: subcommand),
                           subcommand)
        }
        XCTAssertFalse(DenPodHelperRunner.requiresElevation(subcommand: nil))
    }

    // MARK: - eject

    func testEjectDiskProducesTheFixedVectorAndRefusesTheSystemDisk() throws {
        XCTAssertEqual(
            try PrivilegedCommand.ejectDisk(bsdDisk: "disk7").arguments(),
            ["/usr/sbin/diskutil", "eject", "/dev/disk7"])
        for disk in ["disk0", "disk00"] {
            XCTAssertThrowsError(
                try PrivilegedCommand.ejectDisk(bsdDisk: disk).arguments(), disk) { error in
                XCTAssertEqual(error as? PrivilegedCommandError, .refusedSystemDisk(disk))
            }
        }
        for disk in ["/dev/disk7", "disk7s1", "", "disk7 "] {
            XCTAssertThrowsError(
                try PrivilegedCommand.ejectDisk(bsdDisk: disk).arguments(), disk) { error in
                XCTAssertEqual(error as? PrivilegedCommandError, .invalidBSDDisk(disk))
            }
        }
        XCTAssertFalse(DenPodHelperRunner.requiresElevation(subcommand: "eject"),
                       "eject detaches and writes nothing; it runs unprivileged")
    }

    // MARK: - prepare-new-device (--no-backup)

    func testPrepareNewDeviceWithoutBackupProducesTheExactSamePartitionDiskVector() throws {
        let withBackup = try PrivilegedCommand
            .prepareNewDevice(bsdDisk: "disk7",
                              volumeName: "DENPOD",
                              verifiedBackupSHA256: backupDigest,
                              verifiedBackupPath: backupPath)
            .arguments()
        let withoutBackup = try PrivilegedCommand
            .prepareNewDeviceWithoutBackup(bsdDisk: "disk7",
                                           volumeName: "DENPOD")
            .arguments()

        XCTAssertEqual(withoutBackup, withBackup)
        XCTAssertEqual(withoutBackup, [
            "/usr/sbin/diskutil", "partitionDisk", "/dev/disk7", "MBR",
            "Free Space", "DENBOOT", "135M",
            "Free Space", "DENSTATE", "68M",
            "JHFS+", "DENPOD", "R",
        ])
    }

    func testPrepareNewDeviceWithoutBackupRefusesSystemDiskAndUnsafeVolumeNames() {
        for disk in ["disk0", "disk00"] {
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .prepareNewDeviceWithoutBackup(bsdDisk: disk, volumeName: "DENPOD")
                    .arguments(),
                disk) { error in
                XCTAssertEqual(error as? PrivilegedCommandError, .refusedSystemDisk(disk))
            }
        }
        for disk in ["/dev/disk7", "disk7s1", "", "disk7 "] {
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .prepareNewDeviceWithoutBackup(bsdDisk: disk, volumeName: "DENPOD")
                    .arguments(),
                disk) { error in
                XCTAssertEqual(error as? PrivilegedCommandError, .invalidBSDDisk(disk))
            }
        }
        for badName in ["", "   ", String(repeating: "A", count: 32), "Den/Pod", "Den:Pod", "Den\nPod"] {
            XCTAssertThrowsError(
                try PrivilegedCommand
                    .prepareNewDeviceWithoutBackup(bsdDisk: "disk7", volumeName: badName)
                    .arguments(),
                badName) { error in
                XCTAssertEqual(error as? PrivilegedCommandError, .invalidVolumeName(badName))
            }
        }
        XCTAssertThrowsError(
            try PrivilegedCommand
                .prepareNewDevice(bsdDisk: "disk7",
                                  volumeName: "DENPOD",
                                  verifiedBackupSHA256: "not-a-sha256",
                                  verifiedBackupPath: backupPath)
                .arguments()) { error in
            XCTAssertEqual(error as? PrivilegedCommandError,
                           .invalidBackupDigest("not-a-sha256"))
        }
    }

    // MARK: - the .ipod bootloader

    func testIPodBootloaderUsesMks5lbootBlInstAndNeverSingle() throws {
        for path in ["/tmp/bootloader-ipod6g.ipod", "/tmp/BOOTLOADER.IPOD"] {
            let argv = try PrivilegedCommand.dfuFlashBootloader(imagePath: path).arguments()
            XCTAssertEqual(argv.count, 3, path)
            XCTAssertTrue(argv[0].hasSuffix("/mks5lboot"), argv[0])
            XCTAssertEqual(argv[1], "--bl-inst", path)
            XCTAssertEqual(argv[2], path)
            XCTAssertFalse(argv.contains("--single"),
                           "--single loads once instead of installing; never for .ipod")
        }
    }

    func testDFUAndBinImagesStillUseDFUUtil() throws {
        for path in ["/tmp/denpod.dfu", "/tmp/denpod.bin", "/tmp/denpod.img"] {
            let argv = try PrivilegedCommand.dfuFlashBootloader(imagePath: path).arguments()
            XCTAssertTrue(argv[0].hasSuffix("/dfu-util"), argv[0])
            XCTAssertEqual(Array(argv.suffix(4)), ["-a", "0", "-D", path])
        }
    }

    func testResolveMks5lbootIgnoresEnvironmentOverrideAndPATH() throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodMks-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let override = dir.appendingPathComponent("custom-mks5lboot")
        try Data("#!/bin/sh\n".utf8).write(to: override)
        try FileManager.default.setAttributes(
            [.posixPermissions: 0o755], ofItemAtPath: override.path)
        let emptyBundle = dir.appendingPathComponent("Empty.app", isDirectory: true)
        let resolved = PrivilegedCommand.resolveMks5lbootPath(
            fileManager: .default,
            environment: ["DENPOD_MKS5LBOOT": override.path, "PATH": dir.path],
            bundleURL: emptyBundle)

        XCTAssertNotEqual(resolved, override.path)
        XCTAssertTrue(resolved.hasSuffix("Contents/Helpers/mks5lboot"), resolved)
        XCTAssertFalse(PrivilegedCommand.isTrustedRootExecutable(atPath: override.path))
        let dfu = PrivilegedCommand.resolveDFUUtilPath(
            environment: ["PATH": dir.path])
        XCTAssertTrue(PrivilegedCommand.dfuUtilCandidatePaths.contains(dfu), dfu)
    }

    func testTrustedExecutableWalkAcceptsSystemToolAndRefusesUserTemporaryFile() throws {
        XCTAssertTrue(PrivilegedCommand.isTrustedRootExecutable(
            atPath: PrivilegedCommand.diskutilPath))

        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodTrust-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }
        let tool = dir.appendingPathComponent("tool")
        try Data("#!/bin/sh\n".utf8).write(to: tool)
        try FileManager.default.setAttributes(
            [.posixPermissions: 0o755], ofItemAtPath: tool.path)
        XCTAssertFalse(PrivilegedCommand.isTrustedRootExecutable(atPath: tool.path))
    }

    // MARK: - the firmware image writer

    private func writerTempFile(_ data: Data, name: String = "image") throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodWriter-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let url = dir.appendingPathComponent(name)
        try data.write(to: url)
        return url
    }

    private func put16(_ value: UInt16, into block: inout [UInt8], at offset: Int) {
        block[offset] = UInt8(truncatingIfNeeded: value)
        block[offset + 1] = UInt8(truncatingIfNeeded: value >> 8)
    }

    private func put32(_ value: UInt32, into block: inout [UInt8], at offset: Int) {
        put16(UInt16(truncatingIfNeeded: value), into: &block, at: offset)
        put16(UInt16(truncatingIfNeeded: value >> 16), into: &block, at: offset + 2)
    }

    private func resealSector(_ block: inout [UInt8]) {
        block[508] = 0; block[509] = 0; block[510] = 0; block[511] = 0
        let crc = StatePartitionPatch.crc32c(block)
        put32(crc, into: &block, at: 508)
    }

    private func denpbootHeader() -> [UInt8] {
        var block = [UInt8](repeating: 0, count: 512)
        block.replaceSubrange(0..<8, with: Array("DENPBOOT".utf8))
        put16(1, into: &block, at: 8)
        put32(6, into: &block, at: 12)
        resealSector(&block)
        return block
    }

    private func slot0Manifest(payload: [UInt8]) -> [UInt8] {
        var block = [UInt8](repeating: 0, count: 512)
        block.replaceSubrange(0..<8, with: Array("DENPMANI".utf8))
        put16(1, into: &block, at: 8)
        put16(0, into: &block, at: 10)
        put32(6, into: &block, at: 12)
        put32(0x0800_0000, into: &block, at: 16)
        put32(UInt32(payload.count), into: &block, at: 20)
        put16(0x4100, into: &block, at: 24)
        put16(0x64B1, into: &block, at: 32)
        let digest = SHA256.hash(data: Data(payload))
        block.replaceSubrange(36..<68, with: digest.map { $0 })
        for i in 68..<132 { block[i] = UInt8(i &+ 1) }
        resealSector(&block)
        return block
    }

    private func signedSlot0Manifest(
        payload: [UInt8],
        keyID: UInt16,
        signingKey: Curve25519.Signing.PrivateKey) throws -> [UInt8] {
        var block = slot0Manifest(payload: payload)
        put16(keyID, into: &block, at: 32)
        for index in 68..<132 { block[index] = 0 }
        for index in 508..<512 { block[index] = 0 }
        let signature = try signingKey.signature(for: Data(block))
        block.replaceSubrange(68..<132, with: Array(signature))
        resealSector(&block)
        return block
    }

    private func recordsPart(payload: [UInt8], manifest: [UInt8]? = nil) -> Data {
        var data = Data(repeating: 0, count: 256 * 512)
        data.replaceSubrange(0..<512, with: denpbootHeader())
        data.replaceSubrange(512..<1024,
                             with: manifest ?? slot0Manifest(payload: payload))
        data.append(contentsOf: payload)
        let remainder = payload.count % 512
        if remainder != 0 {
            data.append(contentsOf: [UInt8](repeating: 0, count: 512 - remainder))
        }
        return data
    }

    private func partitionPart(payload: [UInt8]) -> Data {
        var data = Data(repeating: 0, count: 0x4000 * 512)
        data.append(recordsPart(payload: payload))
        return data
    }

    private func writerPayload() -> [UInt8] {
        (0..<704).map { UInt8(($0 * 31 + 7) & 0xFF) }
    }

    private func developmentSigningKey() throws -> Curve25519.Signing.PrivateKey {
        let seed = SHA256.hash(
            data: Data("denpod development signing key - not for release".utf8))
        return try Curve25519.Signing.PrivateKey(
            rawRepresentation: Data(seed.map { $0 }))
    }

    private func keyID(forPublicKeyBytes bytes: [UInt8]) -> UInt16 {
        let digest = Array(SHA256.hash(data: Data(bytes)))
        let identifier = (UInt16(digest[0]) << 8) | UInt16(digest[1])
        return identifier == 0 ? 1 : identifier
    }

    private func hex(_ bytes: [UInt8]) -> String {
        bytes.map { String(format: "%02x", $0) }.joined()
    }

    func testInspectPartAcceptsRecordsOrigin() throws {
        let payload = writerPayload()
        let url = try writerTempFile(recordsPart(payload: payload), name: "fw.part")
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }

        let inspected = try FirmwareImageWriter.inspectPartImage(at: url.path)
        XCTAssertEqual(inspected.origin, .records)
        XCTAssertEqual(inspected.baseOffset, 0)
        XCTAssertEqual(inspected.boardID, 6)
        XCTAssertEqual(inspected.imageLength, UInt32(payload.count))
        XCTAssertEqual(inspected.imageSHA256,
                       SHA256.hash(data: Data(payload)).map { String(format: "%02x", $0) }.joined())
    }

    func testInspectPartAcceptsPartitionOriginSkippingThePrefix() throws {
        let payload = writerPayload()
        let url = try writerTempFile(partitionPart(payload: payload), name: "fw.part")
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }

        let inspected = try FirmwareImageWriter.inspectPartImage(at: url.path)
        XCTAssertEqual(inspected.origin, .partition)
        XCTAssertEqual(inspected.baseOffset, UInt64(0x4000 * 512))
        XCTAssertEqual(inspected.residentBytes,
                       UInt64(recordsPart(payload: payload).count))
    }

    func testInspectPartRefusesTamperedPayloadAndManifest() throws {
        let payload = writerPayload()

        var tamperedPayload = recordsPart(payload: payload)
        let payloadOffset = 256 * 512
        tamperedPayload[payloadOffset + 5] ^= 0xFF
        let badPayload = try writerTempFile(tamperedPayload, name: "bad.part")
        defer { try? FileManager.default.removeItem(at: badPayload.deletingLastPathComponent()) }
        XCTAssertThrowsError(
            try FirmwareImageWriter.inspectPartImage(at: badPayload.path)) { error in
            guard case .payloadDigestMismatch = error as? FirmwareImageWriterError else {
                return XCTFail("expected payloadDigestMismatch, got \(error)")
            }
        }

        var tamperedManifest = recordsPart(payload: payload)
        tamperedManifest[512 + 12] ^= 0x01 // slot 0 board id breaks its CRC
        let badManifest = try writerTempFile(tamperedManifest, name: "bad2.part")
        defer { try? FileManager.default.removeItem(at: badManifest.deletingLastPathComponent()) }
        XCTAssertThrowsError(
            try FirmwareImageWriter.inspectPartImage(at: badManifest.path)) { error in
            guard case .manifestChecksum = error as? FirmwareImageWriterError else {
                return XCTFail("expected manifestChecksum, got \(error)")
            }
        }
    }

    func testInspectPartRefusesAnUnsignedManifestSignature() throws {
        let payload = writerPayload()
        var unsigned = recordsPart(payload: payload)
        // Zero the slot 0 signature field (bytes 68..<132 of the manifest
        // sector at offset 512) and reseal the CRC over it, so only the
        // missing signature — never a checksum — can refuse this image.
        let manifestStart = 512
        for index in (manifestStart + 68)..<(manifestStart + 132) {
            unsigned[index] = 0
        }
        var manifestBlock = Array(unsigned[manifestStart..<(manifestStart + 512)])
        resealSector(&manifestBlock)
        unsigned.replaceSubrange(manifestStart..<(manifestStart + 512),
                                   with: manifestBlock)

        let url = try writerTempFile(unsigned, name: "unsigned.part")
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }
        XCTAssertThrowsError(
            try FirmwareImageWriter.inspectPartImage(at: url.path)) { error in
            XCTAssertEqual(error as? FirmwareImageWriterError, .unsignedManifest)
        }
    }

    func testReleasePublicKeyMatchesTheExistingReleaseKeyAndID() {
        let bytes = FirmwareImageWriter.releasePublicKeyBytes
        XCTAssertEqual(
            hex(bytes),
            "8c78c7585a2a332249ab719b31e027ebba05faf150f0071be46ed5d2b582523c")
        XCTAssertEqual(FirmwareImageWriter.releaseKeyID, 0x3584)
        XCTAssertEqual(keyID(forPublicKeyBytes: bytes),
                       FirmwareImageWriter.releaseKeyID)
    }

    func testManifestSignatureValidationAcceptsValidAndRefusesTamperedManifest() throws {
        let privateKey = try Curve25519.Signing.PrivateKey(
            rawRepresentation: Data((0..<32).map { UInt8($0) }))
        let publicBytes = [UInt8](privateKey.publicKey.rawRepresentation)
        let keyID = keyID(forPublicKeyBytes: publicBytes)
        let verificationKey = try Curve25519.Signing.PublicKey(
            rawRepresentation: Data(publicBytes))
        let manifest = try signedSlot0Manifest(
            payload: writerPayload(), keyID: keyID, signingKey: privateKey)

        XCTAssertNoThrow(try FirmwareImageWriter.validateManifestSignature(
            manifest, verificationKey: verificationKey, expectedKeyID: keyID))

        var tampered = manifest
        tampered[12] ^= 0x01 // Change a signed field, then reseal only the CRC.
        resealSector(&tampered)
        XCTAssertThrowsError(try FirmwareImageWriter.validateManifestSignature(
            tampered, verificationKey: verificationKey, expectedKeyID: keyID)) { error in
            XCTAssertEqual(error as? FirmwareImageWriterError, .invalidManifestSignature)
        }
    }

    func testReleaseValidationRefusesTheDevelopmentKeyIncident() throws {
        let payload = writerPayload()
        let developmentKey = try developmentSigningKey()
        let developmentPublicBytes = [UInt8](developmentKey.publicKey.rawRepresentation)
        XCTAssertEqual(
            hex(developmentPublicBytes),
            "30a7ff998f82a193901b5e48bf216a91a3f834106db703f6ffe1439edf902a6b")
        // Use the incident's historical development label, not a newly derived one.
        let manifest = try signedSlot0Manifest(
            payload: payload, keyID: 0x64B1, signingKey: developmentKey)
        let developmentVerificationKey = try Curve25519.Signing.PublicKey(
            rawRepresentation: Data(developmentPublicBytes))
        XCTAssertNoThrow(try FirmwareImageWriter.validateManifestSignature(
            manifest,
            verificationKey: developmentVerificationKey,
            expectedKeyID: 0x64B1),
            "the incident fixture must be genuinely signed by the development key")

        let url = try writerTempFile(
            recordsPart(payload: payload, manifest: manifest), name: "development.part")
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }
        XCTAssertThrowsError(
            try FirmwareImageWriter.validateReleaseManifest(at: url.path)) { error in
            XCTAssertEqual(error as? FirmwareImageWriterError,
                           .manifestKeyID(found: 0x64B1, expected: 0x3584))
        }

        // This selector reads only the part fixture. The fake raw target proves
        // the write policy fails closed without opening /dev or a mounted volume.
        XCTAssertThrowsError(try FirmwareImageWriter.inspectPartImageForWrite(
            at: url.path, targetPath: "/dev/rdisk4")) { error in
            XCTAssertEqual(error as? FirmwareImageWriterError,
                           .manifestKeyID(found: 0x64B1, expected: 0x3584))
        }
        XCTAssertNoThrow(try FirmwareImageWriter.inspectPartImageForWrite(
            at: url.path, targetPath: "/tmp/denpod-synthetic-target.img"),
            "existing regular-file synthetic inspection remains structural")
    }

    func testReleaseValidationRefusesDevelopmentSignatureWithReleaseLabel() throws {
        let payload = writerPayload()
        let developmentKey = try developmentSigningKey()
        let developmentPublicBytes = [UInt8](developmentKey.publicKey.rawRepresentation)
        let developmentVerificationKey = try Curve25519.Signing.PublicKey(
            rawRepresentation: Data(developmentPublicBytes))
        let manifest = try signedSlot0Manifest(
            payload: payload, keyID: 0x3584, signingKey: developmentKey)
        XCTAssertNoThrow(try FirmwareImageWriter.validateManifestSignature(
            manifest,
            verificationKey: developmentVerificationKey,
            expectedKeyID: 0x3584),
            "the development key validly signed this release-labelled manifest")

        let url = try writerTempFile(
            recordsPart(payload: payload, manifest: manifest), name: "relabelled.part")
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }
        XCTAssertThrowsError(
            try FirmwareImageWriter.validateReleaseManifest(at: url.path)) { error in
            XCTAssertEqual(error as? FirmwareImageWriterError, .invalidManifestSignature)
        }
    }

    func testTargetByteCountSizesARegularFileExactly() throws {
        let url = try writerTempFile(Data(repeating: 0x5A, count: 12_345),
                                     name: "sized.img")
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }
        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }

        let size = try FirmwareImageWriter.targetByteCount(
            forPath: url.path, atFileDescriptor: handle.fileDescriptor)
        XCTAssertEqual(size, 12_345)
    }

    func testTargetByteCountRefusesAnEmptyFileAndAnInvalidDescriptor() throws {
        let emptyURL = try writerTempFile(Data(), name: "empty.img")
        defer { try? FileManager.default.removeItem(at: emptyURL.deletingLastPathComponent()) }
        let emptyHandle = try FileHandle(forReadingFrom: emptyURL)
        defer { try? emptyHandle.close() }

        XCTAssertThrowsError(
            try FirmwareImageWriter.targetByteCount(
                forPath: emptyURL.path,
                atFileDescriptor: emptyHandle.fileDescriptor)) { error in
            guard case .ioFailure = error as? FirmwareImageWriterError else {
                return XCTFail("expected ioFailure for an empty file, got \(error)")
            }
        }

        XCTAssertThrowsError(
            try FirmwareImageWriter.targetByteCount(
                forPath: emptyURL.path, atFileDescriptor: -1)) { error in
            guard case .ioFailure = error as? FirmwareImageWriterError else {
                return XCTFail("expected ioFailure for an invalid fd, got \(error)")
            }
        }
    }

    func testWriteAlignedRecordsImageVerifiesAndPreservesNeighbours() throws {
        let payload = writerPayload()
        let part = recordsPart(payload: payload)
        let partURL = try writerTempFile(part, name: "fw.part")
        let seek: UInt64 = 0x4000
        let dest = Int(seek) * 512
        let targetURL = try writerTempFile(
            Data(repeating: 0xAB, count: dest + part.count + 8192), name: "target.img")
        defer {
            try? FileManager.default.removeItem(at: partURL.deletingLastPathComponent())
            try? FileManager.default.removeItem(at: targetURL.deletingLastPathComponent())
        }

        let proof = try FirmwareImageWriter.writeAlignedAndVerify(
            partPath: partURL.path, targetPath: targetURL.path, seekSectors: seek)
        XCTAssertTrue(proof.contains("verified the full resident read-back"), proof)

        let written = try Data(contentsOf: targetURL)
        XCTAssertEqual(Array(written[dest..<(dest + 8)]), Array("DENPBOOT".utf8))
        XCTAssertEqual(Array(written[dest..<(dest + part.count)]), Array(part))
        XCTAssertEqual(written[dest - 1], 0xAB, "the sector before the write is untouched")
        XCTAssertEqual(written[dest + part.count], 0xAB,
                       "the sector after the write is untouched")
    }

    func testWriteAlignedPartitionImageSkipsItsPrefix() throws {
        let payload = writerPayload()
        let records = recordsPart(payload: payload)
        let partURL = try writerTempFile(partitionPart(payload: payload), name: "fw.part")
        let seek: UInt64 = 0x4000
        let dest = Int(seek) * 512
        let targetURL = try writerTempFile(
            Data(repeating: 0xAB, count: dest + records.count + 8192), name: "target.img")
        defer {
            try? FileManager.default.removeItem(at: partURL.deletingLastPathComponent())
            try? FileManager.default.removeItem(at: targetURL.deletingLastPathComponent())
        }

        _ = try FirmwareImageWriter.writeAlignedAndVerify(
            partPath: partURL.path, targetPath: targetURL.path, seekSectors: seek)

        let written = try Data(contentsOf: targetURL)
        XCTAssertEqual(Array(written[dest..<(dest + records.count)]), Array(records),
                       "only the record area lands; the zero prefix is never written")
        XCTAssertEqual(written[dest - 512], 0xAB,
                       "the area before the record sector (MBR/bootloader side) is untouched")
    }

    func testWriteAlignedUnalignedSeekPreservesBlockNeighbours() throws {
        let payload = writerPayload()
        let part = recordsPart(payload: payload)
        let partURL = try writerTempFile(part, name: "fw.part")
        // One sector into a 4 KiB block: the leading sector of the first
        // block and whatever follows the image in the last block are the
        // neighbours the read-modify-write must preserve.
        let seek: UInt64 = 0x4001
        let dest = Int(seek) * 512
        let targetURL = try writerTempFile(
            Data(repeating: 0xAB, count: dest + part.count + 8192), name: "target.img")
        defer {
            try? FileManager.default.removeItem(at: partURL.deletingLastPathComponent())
            try? FileManager.default.removeItem(at: targetURL.deletingLastPathComponent())
        }

        _ = try FirmwareImageWriter.writeAlignedAndVerify(
            partPath: partURL.path, targetPath: targetURL.path, seekSectors: seek)

        let written = try Data(contentsOf: targetURL)
        XCTAssertTrue(written[(dest - 512)..<dest].allSatisfy { $0 == 0xAB },
                      "leading neighbour sector in the first 4 KiB block preserved")
        XCTAssertEqual(Array(written[dest..<(dest + part.count)]), Array(part))
        let end = dest + part.count
        let blockEnd = ((end + 4095) / 4096) * 4096
        XCTAssertLessThan(end, blockEnd, "the fixture must leave a trailing neighbour")
        XCTAssertTrue(written[end..<blockEnd].allSatisfy { $0 == 0xAB },
                      "trailing neighbour bytes in the last 4 KiB block preserved")
    }

    func testRawRepairPreservesConfirmedSpareInSecondRecord() throws {
        let partURL = try writerTempFile(recordsPart(payload: writerPayload()), name: "fw.part")
        var disk = Data(repeating: 0, count: 0x4000 * 512 + 4096)
        var record = [UInt8](repeating: 0, count: 512)
        record.replaceSubrange(0..<8, with: "DENPSTAT".utf8)
        record[8] = 1
        record[22] = 2
        let crc = StatePartitionPatch.crc32c(record)
        for i in 0..<4 { record[508+i] = UInt8(truncatingIfNeeded: crc >> (8*i)) }
        let start = (0x4000 + 4) * 512
        disk.replaceSubrange(start..<(start + 512), with: record)
        let target = try writerTempFile(disk, name: "target.img")
        defer {
            try? FileManager.default.removeItem(at: partURL.deletingLastPathComponent())
            try? FileManager.default.removeItem(at: target.deletingLastPathComponent())
        }
        XCTAssertThrowsError(try FirmwareImageWriter.writeAlignedAndVerify(
            partPath: partURL.path, targetPath: target.path, seekSectors: 0x4000)) {
            XCTAssertTrue($0.localizedDescription.contains("confirmed firmware slot"))
        }
        XCTAssertEqual(try Data(contentsOf: target), disk)
    }

    func testWriteAlignedRefusesADigestMismatchBeforeWriting() throws {
        var bad = recordsPart(payload: writerPayload())
        bad[256 * 512 + 3] ^= 0xFF
        let partURL = try writerTempFile(bad, name: "fw.part")
        let targetURL = try writerTempFile(
            Data(repeating: 0xAB, count: 0x4000 * 512 + 4096), name: "target.img")
        defer {
            try? FileManager.default.removeItem(at: partURL.deletingLastPathComponent())
            try? FileManager.default.removeItem(at: targetURL.deletingLastPathComponent())
        }

        XCTAssertThrowsError(try FirmwareImageWriter.writeAlignedAndVerify(
            partPath: partURL.path, targetPath: targetURL.path, seekSectors: 0x4000))
        let untouched = try Data(contentsOf: targetURL)
        XCTAssertTrue(untouched.allSatisfy { $0 == 0xAB },
                      "a refused image writes nothing at all")
    }

    func testWriteAlignedRefusesUnauthenticatedTrailingBytesBeforeWriting() throws {
        let clean = recordsPart(payload: writerPayload())
        var withTail = clean
        withTail.append(contentsOf: [0xDE, 0xAD, 0xBE, 0xEF])
        let partURL = try writerTempFile(withTail, name: "tail.part")
        let targetURL = try writerTempFile(
            Data(repeating: 0xAB, count: 0x4000 * 512 + 8192), name: "target.img")
        defer {
            try? FileManager.default.removeItem(at: partURL.deletingLastPathComponent())
            try? FileManager.default.removeItem(at: targetURL.deletingLastPathComponent())
        }

        XCTAssertThrowsError(try FirmwareImageWriter.writeAlignedAndVerify(
            partPath: partURL.path, targetPath: targetURL.path, seekSectors: 0x4000)) { error in
            guard case .invalidPartLength = error as? FirmwareImageWriterError else {
                return XCTFail("expected invalidPartLength, got \(error)")
            }
        }
        let untouched = try Data(contentsOf: targetURL)
        XCTAssertTrue(untouched.allSatisfy { $0 == 0xAB },
                      "unauthenticated trailing bytes must not reach the target")
    }

    func testVerifyWrittenImageDetectsReadBackCorruption() throws {
        let payload = writerPayload()
        let partURL = try writerTempFile(recordsPart(payload: payload), name: "fw.part")
        let seek: UInt64 = 0x4000
        let dest = Int(seek) * 512
        let targetURL = try writerTempFile(
            Data(repeating: 0xAB, count: dest + 256 * 512 + 4096), name: "target.img")
        defer {
            try? FileManager.default.removeItem(at: partURL.deletingLastPathComponent())
            try? FileManager.default.removeItem(at: targetURL.deletingLastPathComponent())
        }
        _ = try FirmwareImageWriter.writeAlignedAndVerify(
            partPath: partURL.path, targetPath: targetURL.path, seekSectors: seek)

        var corrupted = try Data(contentsOf: targetURL)
        corrupted[dest + 256 * 512 + 10] ^= 0xFF
        try corrupted.write(to: targetURL)
        XCTAssertThrowsError(try FirmwareImageWriter.verifyWrittenImage(
            partPath: partURL.path, targetPath: targetURL.path, seekSectors: seek)) { error in
            guard case .readBackMismatch = error as? FirmwareImageWriterError else {
                return XCTFail("expected readBackMismatch, got \(error)")
            }
        }
    }

    func testVerifyWrittenImageDetectsStateRecordCorruption() throws {
        let partURL = try writerTempFile(
            recordsPart(payload: writerPayload()), name: "fw.part")
        let seek: UInt64 = 0x4000
        let dest = Int(seek) * 512
        let targetURL = try writerTempFile(
            Data(repeating: 0xAB, count: dest + 256 * 512 + 4096), name: "target.img")
        defer {
            try? FileManager.default.removeItem(at: partURL.deletingLastPathComponent())
            try? FileManager.default.removeItem(at: targetURL.deletingLastPathComponent())
        }
        _ = try FirmwareImageWriter.writeAlignedAndVerify(
            partPath: partURL.path, targetPath: targetURL.path, seekSectors: seek)

        var corrupted = try Data(contentsOf: targetURL)
        corrupted[dest + 3 * 512 + 12] ^= 0xFF // DENPSTAT generation, not magic/payload
        try corrupted.write(to: targetURL)
        XCTAssertThrowsError(try FirmwareImageWriter.verifyWrittenImage(
            partPath: partURL.path, targetPath: targetURL.path, seekSectors: seek)) { error in
            guard case .readBackMismatch = error as? FirmwareImageWriterError else {
                return XCTFail("expected full read-back mismatch, got \(error)")
            }
        }
    }

    // MARK: - the MBR overlap check in both unit readings

    private func mbrTarget(entries: [(type: UInt8, start: UInt32, count: UInt32)],
                           signatures: [(offset: Int, bytes: [UInt8])],
                           size: Int) throws -> URL {
        var data = Data(repeating: 0, count: size)
        for (index, entry) in entries.enumerated() {
            let at = 446 + index * 16
            data[at + 4] = entry.type
            var startBytes = [UInt8](repeating: 0, count: 4)
            var countBytes = [UInt8](repeating: 0, count: 4)
            put32(entry.start, into: &startBytes, at: 0)
            put32(entry.count, into: &countBytes, at: 0)
            data.replaceSubrange((at + 8)..<(at + 12), with: startBytes)
            data.replaceSubrange((at + 12)..<(at + 16), with: countBytes)
        }
        data[510] = 0x55
        data[511] = 0xAA
        for patch in signatures {
            data.replaceSubrange(patch.offset..<(patch.offset + patch.bytes.count),
                                 with: patch.bytes)
        }
        return try writerTempFile(data, name: "target-mbr.img")
    }

    func testCheckMBROverlapRefusesA512UnitHFSPlusOverlap() throws {
        // HFS+ at 512-unit word 0x100 (byte 131,072), signature at +1024.
        let url = try mbrTarget(
            entries: [(0xAF, 0x100, 0x100)],
            signatures: [(offset: 0x100 * 512 + 1024, bytes: Array("H+".utf8))],
            size: 0x40000)
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }

        XCTAssertThrowsError(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x80, writeSectors: 0x100)) { error in
            guard case .mbrOverlap = error as? FirmwareImageWriterError else {
                return XCTFail("expected mbrOverlap, got \(error)")
            }
        }
        XCTAssertNoThrow(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x40, writeSectors: 0x40))
    }

    func testCheckMBROverlapRefusesA512UnitStateOverlap() throws {
        // DENSTATE at 512-unit word 0x80, DNB1 bank header at its base.
        let url = try mbrTarget(
            entries: [(0xDF, 0x80, 0x40)],
            signatures: [(offset: 0x80 * 512, bytes: Array("DNB1".utf8))],
            size: 0x40000)
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }

        XCTAssertThrowsError(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x90, writeSectors: 0x10)) { error in
            guard case .mbrOverlap = error as? FirmwareImageWriterError else {
                return XCTFail("expected mbrOverlap, got \(error)")
            }
        }
        XCTAssertNoThrow(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x4000, writeSectors: 0x100))
    }

    func testCheckMBROverlapRefusesA4KUnitHFSPlusOverlap() throws {
        // HFS+ at 4 KiB-unit word 2048 (byte 8,388,608, sector 0x4000),
        // signature at +1024 — validates under the 4 KiB reading only.
        let base = 2048 * 4096
        let url = try mbrTarget(
            entries: [(0xAF, 2048, 16)],
            signatures: [(offset: base + 1024, bytes: Array("H+".utf8))],
            size: base + 64 * 1024)
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }

        XCTAssertThrowsError(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x4000, writeSectors: 8)) { error in
            guard case .mbrOverlap = error as? FirmwareImageWriterError else {
                return XCTFail("expected mbrOverlap, got \(error)")
            }
        }
        XCTAssertNoThrow(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x3FF0, writeSectors: 8))
    }

    func testCheckMBROverlapIncludesNonAFDFPartitionTypes() throws {
        let url = try mbrTarget(
            entries: [(0x83, 0x80, 0x40)], signatures: [], size: 0x40000)
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }

        XCTAssertThrowsError(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x90, writeSectors: 0x10)) { error in
            guard case .mbrOverlap = error as? FirmwareImageWriterError else {
                return XCTFail("expected mbrOverlap for a Linux-type entry, got \(error)")
            }
        }
        XCTAssertNoThrow(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x4000, writeSectors: 8))
    }

    func testCheckMBROverlapChecksBothUnitsWhenNoSignatureValidates() throws {
        let url = try mbrTarget(
            entries: [(0xAF, 0x100, 0x100)], signatures: [], size: 0x200000)
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }

        // This overlaps only the 512-byte reading. Defaulting to 4 KiB would
        // move the partition to 0x800 and incorrectly allow the write.
        XCTAssertThrowsError(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x180, writeSectors: 0x10)) { error in
            guard case .mbrOverlap = error as? FirmwareImageWriterError else {
                return XCTFail("expected the 512-byte overlap to be refused, got \(error)")
            }
        }
        XCTAssertNoThrow(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x4000, writeSectors: 8))
    }

    func testCheckMBROverlapRefusesAnAmbiguousMBR() throws {
        // Word 8 validates under both readings: H+ at 8*512+1024 and at
        // 8*4096+1024. Either reading is guessable; guessing is refused.
        let url = try mbrTarget(
            entries: [(0xAF, 8, 4)],
            signatures: [
                (offset: 8 * 512 + 1024, bytes: Array("H+".utf8)),
                (offset: 8 * 4096 + 1024, bytes: Array("HX".utf8)),
            ],
            size: 64 * 1024)
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }

        XCTAssertThrowsError(try FirmwareImageWriter.checkMBROverlap(
            in: url, seekSectors: 0x4000, writeSectors: 8)) { error in
            XCTAssertEqual(error as? FirmwareImageWriterError, .ambiguousMBR)
        }
    }

    func testShellQuoteMakesOneWordOfAnything() {
        XCTAssertEqual(DenPodHelperRunner.shellQuote(""), "''")
        XCTAssertEqual(DenPodHelperRunner.shellQuote("DENPOD"), "'DENPOD'")
        XCTAssertEqual(DenPodHelperRunner.shellQuote("/Users/dean/My Music"),
                       "'/Users/dean/My Music'")
        XCTAssertEqual(DenPodHelperRunner.shellQuote("$HOME; `id`"),
                       "'$HOME; `id`'")
        XCTAssertEqual(DenPodHelperRunner.shellQuote("it's"),
                       "'it'\\''s'")
        XCTAssertEqual(DenPodHelperRunner.shellQuote(#"say "hi""#),
                       #"'say "hi"'"#)
    }

    func testAppleScriptCommandQuotesTheWholeCommandLine() {
        let script = DenPodHelperRunner.appleScriptCommand(
            helperPath: "/Applications/DenPod.app/Contents/Helpers/DenPodHelper",
            arguments: ["repair", "disk7s2"])

        XCTAssertEqual(script,
                       #"do shell script "'/Applications/DenPod.app/Contents/Helpers/DenPodHelper' 'repair' 'disk7s2'" with administrator privileges"#)
    }

    func testAppleScriptCommandEscapesTheTwoCharactersAppleScriptParses() {
        // `'` becomes the shell's `'\''`; every `\` in that spelling and every
        // `"` in the argument then has to be escaped once more for AppleScript.
        let script = DenPodHelperRunner.appleScriptCommand(
            helperPath: "/bin/echo",
            arguments: [#"Dean's "Pod""#])

        XCTAssertEqual(script,
                       #"do shell script "'/bin/echo' 'Dean'\\''s \"Pod\"'" with administrator privileges"#)
    }

    // MARK: - decoding a helper run

    func testDecodeOutcomeReadsTheHelperEnvelope() {
        let reply = #"{"arguments":["unmountDisk","/dev/disk7"],"error":null,"executable":"/usr/sbin/diskutil","exitCode":0,"ok":true,"stderr":"","stdout":"Unmounting disk7\n"}"#
        let outcome = DenPodHelperRunner.decodeOutcome(
            outData: Data(reply.utf8),
            errData: Data(),
            terminationStatus: 0)

        XCTAssertTrue(outcome.ok)
        XCTAssertEqual(outcome.stdout, "Unmounting disk7\n")
        XCTAssertEqual(outcome.stderr, "")
        XCTAssertNil(outcome.error)
        XCTAssertEqual(outcome.exitCode, 0)
        XCTAssertEqual(outcome.displayText, "Unmounting disk7")
    }

    func testDecodeOutcomeKeepsTheHelpersRefusal() {
        let reply = #"{"arguments":null,"error":"refusing to write the macOS startup disk: /dev/disk0","executable":null,"exitCode":null,"ok":false,"stderr":null,"stdout":null}"#
        let outcome = DenPodHelperRunner.decodeOutcome(
            outData: Data(reply.utf8),
            errData: Data(),
            terminationStatus: 64)

        XCTAssertFalse(outcome.ok)
        XCTAssertEqual(outcome.error,
                       "refusing to write the macOS startup disk: /dev/disk0")
        XCTAssertEqual(outcome.displayText,
                       "refusing to write the macOS startup disk: /dev/disk0")
        XCTAssertEqual(outcome.exitCode, 64)
    }

    func testDecodeOutcomeNamesACancelledAuthorisation() {
        for message in ["execution error: User canceled. (-128)",
                        "execution error: (-128)"] {
            let outcome = DenPodHelperRunner.decodeOutcome(
                outData: Data(),
                errData: Data(message.utf8),
                terminationStatus: 1)

            XCTAssertFalse(outcome.ok)
            XCTAssertEqual(outcome.error,
                           "Administrator authorization was cancelled.")
            XCTAssertEqual(outcome.displayText,
                           "Administrator authorization was cancelled.")
        }
    }

    func testDecodeOutcomeFallsBackToTheRawStreams() {
        let succeeded = DenPodHelperRunner.decodeOutcome(
            outData: Data("PONG\n".utf8),
            errData: Data(),
            terminationStatus: 0)
        XCTAssertTrue(succeeded.ok)
        XCTAssertEqual(succeeded.stdout, "PONG\n")
        XCTAssertNil(succeeded.error)
        XCTAssertEqual(succeeded.exitCode, 0)
        XCTAssertEqual(succeeded.displayText, "PONG")

        let failed = DenPodHelperRunner.decodeOutcome(
            outData: Data(),
            errData: Data("required executable is not installed\n".utf8),
            terminationStatus: 69)
        XCTAssertFalse(failed.ok)
        XCTAssertEqual(failed.error, "required executable is not installed")
        XCTAssertEqual(failed.exitCode, 69)
        XCTAssertEqual(failed.displayText, "required executable is not installed")
    }

    func testOutcomeDisplayTextPrefersTheNamedError() {
        let named = DenPodHelperRunner.Outcome(ok: false,
                                               stdout: "out",
                                               stderr: "err",
                                               error: "why",
                                               exitCode: 1)
        XCTAssertEqual(named.displayText, "why")

        let quietSuccess = DenPodHelperRunner.Outcome(ok: true,
                                                      stdout: "",
                                                      stderr: "",
                                                      error: nil,
                                                      exitCode: 0)
        XCTAssertEqual(quietSuccess.displayText, "Done.")

        let silentFailure = DenPodHelperRunner.Outcome(ok: false,
                                                       stdout: "",
                                                       stderr: "",
                                                       error: nil,
                                                       exitCode: 1)
        XCTAssertEqual(silentFailure.displayText, "The helper failed.")
    }

    func testDecodeOutcomeUnwrapsHelperJSONFromOsascriptExecutionError() {
        let reply = #"{"arguments":["repairVolume","/dev/disk4s2"],"error":"command exited with status 124","executable":"/usr/sbin/diskutil","exitCode":124,"ok":false,"stderr":"Timed out after 1200s.\n","stdout":"Step A: diskutil repairVolume /dev/disk4s2\nChecking extended attributes file\n","subcommand":"repair"}"#
        let wrapped = "0:172: execution error: \(reply) (124)\n"
        let outcome = DenPodHelperRunner.decodeOutcome(
            outData: Data(),
            errData: Data(wrapped.utf8),
            terminationStatus: 1)

        XCTAssertFalse(outcome.ok)
        XCTAssertEqual(outcome.exitCode, 124)
        XCTAssertEqual(outcome.subcommand, "repair")
        XCTAssertEqual(outcome.executable, "/usr/sbin/diskutil")
        XCTAssertEqual(outcome.arguments, ["repairVolume", "/dev/disk4s2"])
        XCTAssertTrue(outcome.stdout.contains("Checking extended attributes file"))
        XCTAssertTrue(outcome.stderr.contains("Timed out after 1200s."))
        XCTAssertFalse(outcome.displayText.contains("execution error"))
        XCTAssertFalse(outcome.displayText.contains("0:172"))
        XCTAssertTrue(outcome.displayText.contains("Timed out after 1200s."))
    }
}
