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
import DenPodHelper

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
                           "service-status", "service-unlock", "service-relock"] {
            XCTAssertTrue(DenPodHelperRunner.requiresElevation(subcommand: subcommand),
                          subcommand)
        }
        for subcommand in ["unmount", "verify"] {
            XCTAssertFalse(DenPodHelperRunner.requiresElevation(subcommand: subcommand),
                           subcommand)
        }
        XCTAssertFalse(DenPodHelperRunner.requiresElevation(subcommand: nil))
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
}
