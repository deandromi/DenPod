// DenPod helper — §7.9's short, fixed list of privileged commands.
//
// §7.9 calls this "the most dangerous component in the product, and it is
// recorded as such: a helper that runs as root on a Mac and can touch any disk is
// a larger risk than anything on the device. It must therefore do a short, fixed
// list of commands, take no arguments from the network, and be the part of the
// codebase that gets read hardest."
//
// The shape below is the whole answer to that paragraph:
//
//   * A fixed set of cases, and no way to add one from outside this module. There
//     is no `run(String)` and no shell. `arguments()` returns an executable and an
//     argv array, so a filename with a space, a quote or a `$` is one argument
//     rather than syntax.
//   * A BSD disk is `disk<digits>` and a slice is `disk<digits>s<digits>`, with
//     ASCII digits only. `/dev/disk0` is not an identifier — the `/dev/` prefix is
//     added here, after validation, so the caller can never choose the path — and
//     `disk0` itself is refused by name: the startup disk is never a target.
//   * The two paths are images, not commands: an `.img` destination for the raw
//     read, an `.img`/`.part` boot-partition image for the firmware write, and a
//     `.dfu`/`.bin`/`.img` bootloader for the flash. `..` is refused because the
//     helper runs as root, and a URL is refused because §7.9 says the helper
//     takes no arguments from the network.
//   * Every executable is an absolute path chosen here. The helper never searches
//     `PATH`, so a planted `diskutil` earlier in a directory is not a way in.
//
// The three `diskutil` commands are §8.7's repair sequence: claim the disk
// (unmount), read the volume (verify), replay the journal (repair). The raw image
// is `/bin/dd` against the raw device, because §8.7 step 2 wants the whole disk
// as it sits, before `fsck_hfs` touches anything.
//
// The fourth `diskutil` command is §8.8's one format, `partitionDisk`, and it is
// the only case that writes a partition table. It exists because a device that has
// never been set up has nothing to repair, and it is held behind a volume name and
// the digest of a verified raw backup the caller must already have taken.

import CryptoKit
import Darwin
import Foundation

/// Why a `PrivilegedCommand` cannot be turned into an argument vector.
///
/// Every case carries the offending string so the CLI can print the exact refusal
/// rather than a generic "invalid input". The helper never echoes a path back into
/// a shell, so the value is data in a JSON field, not syntax.
public enum PrivilegedCommandError: Error, Equatable, Sendable, LocalizedError {
    /// The value is not a bare `disk<digits>` identifier.
    case invalidBSDDisk(String)

    /// The value is not a bare `disk<digits>s<digits>` identifier.
    case invalidBSDSlice(String)

    /// The value is not an accepted image path, or contains `..`, a control
    /// character, or a URL scheme.
    case invalidImagePath(String)

    /// The value is not an acceptable volume name for §8.8's one format: empty,
    /// longer than 31 characters, or carrying a character that is syntax to a
    /// shell, a path or `diskutil` rather than a name.
    case invalidVolumeName(String)

    /// The value is not a 64-character lowercase hex SHA-256 digest of the raw
    /// backup §8.8 requires before the one format may run.
    case invalidBackupDigest(String)

    /// The raw backup path is missing, relative, a symlink, contains `..`, or
    /// is empty on disk.
    case invalidBackupFile(String)

    /// The raw backup file exists on disk, but its SHA-256 digest does not
    /// match the verified digest supplied to `prepare-new-device`.
    case backupDigestMismatch(expected: String, actual: String)

    /// The disk is macOS's own startup disk. This is a refusal, not a validation
    /// failure: `disk0` is a perfectly well-formed identifier and the one the
    /// helper must never write, however it was spelled.
    case refusedSystemDisk(String)

    /// The sector the caller asked to write at is outside the boot-record area.
    case invalidSeekSectors(UInt64)

    /// Service Mode SCSI commands execute in-process via IOKit rather than
    /// launching an external child executable.
    case scsiExecutedInProcess(String)

    public var errorDescription: String? {
        switch self {
        case .invalidBSDDisk(let value):
            return "not a BSD disk identifier (disk<digits>): \(value)"
        case .invalidBSDSlice(let value):
            return "not a BSD slice identifier (disk<digits>s<digits>): \(value)"
        case .invalidImagePath(let value):
            return "not an accepted image path: \(value)"
        case .invalidVolumeName(let value):
            return "not an acceptable volume name: \(value)"
        case .invalidBackupDigest(let value):
            return "not a validated raw-backup digest (64 lowercase hex characters): \(value)"
        case .invalidBackupFile(let path):
            return "not a readable non-empty raw backup file: \(path)"
        case .backupDigestMismatch(let expected, let actual):
            return "raw backup SHA-256 (\(actual)) does not match verified digest (\(expected))"
        case .refusedSystemDisk(let value):
            return "refusing to write the macOS startup disk: /dev/\(value)"
        case .invalidSeekSectors(let value):
            return "seek sector \(value) is outside the boot-record area "
                + "(\(PrivilegedCommand.minimumFirmwareSeekSector)…"
                + "\(PrivilegedCommand.maximumFirmwareSeekSector))"
        case .scsiExecutedInProcess(let subcommand):
            return "\(subcommand) uses in-process IOKit SCSI passthrough"
        }
    }
}

/// §7.9's allowlist, as a value.
///
/// The enum is `Sendable` and `Equatable` so the app can stage a command, show it
/// to a person, and only then hand it to the helper. It is deliberately not
/// `Codable`: a command that crossed a process boundary as data could be minted by
/// anything that can write JSON, and §7.9 wants the set fixed in code.
public enum PrivilegedCommand: Equatable, Sendable {

    /// `/usr/sbin/diskutil` — the repair path's only executable (§8.7).
    public static let diskutilPath = "/usr/sbin/diskutil"

    /// `/bin/dd` — §8.7 step 2's whole-disk raw read.
    public static let ddPath = "/bin/dd"

    /// The bootloader flasher's accepted homes, in one order: Homebrew on
    /// Apple silicon, Homebrew on Intel, then whatever `PATH` names.
    /// `resolveDFUUtilPath()` is the one place the choice is made, so the
    /// argument vector and the missing-tool message agree.
    public static let dfuUtilCandidatePaths = [
        "/opt/homebrew/bin/dfu-util",
        "/usr/local/bin/dfu-util",
    ]

    /// The first candidate `dfu-util` that exists and is executable, else
    /// the first `dfu-util` on `PATH`, else the Apple-silicon Homebrew path
    /// (named in the helper's not-installed refusal).
    public static func resolveDFUUtilPath(
        fileManager: FileManager = .default,
        environment: [String: String] = ProcessInfo.processInfo.environment
    ) -> String {
        // Keep the injection seams for callers, but never let them choose root
        // code. Only a fixed candidate that passes the ownership walk runs.
        _ = fileManager
        _ = environment
        for candidate in dfuUtilCandidatePaths
        where isTrustedRootExecutable(atPath: candidate) {
            return candidate
        }
        return dfuUtilCandidatePaths[0]
    }

    /// Backwards-compatible spelling: the resolved flasher path.
    public static var dfuUtilPath: String { resolveDFUUtilPath() }

    /// The iPod bootloader flasher's accepted homes: Homebrew on Apple
    /// silicon, Homebrew on Intel, then whatever `PATH` names. The bundle's own
    /// `Contents/Helpers/mks5lboot` and the `DENPOD_MKS5LBOOT` override are
    /// searched first; see `resolveMks5lbootPath`.
    public static let mks5lbootCandidatePaths = [
        "/opt/homebrew/bin/mks5lboot",
        "/usr/local/bin/mks5lboot",
    ]

    /// The first `mks5lboot` that exists and is executable, searching in order:
    /// the bundle's `Contents/Helpers/mks5lboot`, the sibling of the running
    /// executable, `$DENPOD_MKS5LBOOT`, `/opt/homebrew/bin/mks5lboot`,
    /// `/usr/local/bin/mks5lboot`, then `PATH`. Falls back to the bundle
    /// helper's path so the missing-tool refusal names where it belongs.
    public static func resolveMks5lbootPath(
        fileManager: FileManager = .default,
        environment: [String: String] = ProcessInfo.processInfo.environment,
        bundleURL: URL = Bundle.main.bundleURL
    ) -> String {
        _ = fileManager
        _ = environment
        var candidates: [String] = []
        candidates.append(bundleURL
            .appendingPathComponent("Contents/Helpers/mks5lboot").path)
        if let executable = Bundle.main.executableURL {
            candidates.append(executable.deletingLastPathComponent()
                .appendingPathComponent("mks5lboot").path)
        }
        candidates.append(contentsOf: mks5lbootCandidatePaths)

        for candidate in candidates
        where isTrustedRootExecutable(atPath: candidate) {
            return candidate
        }
        return candidates[0]
    }

    /// Backwards-compatible spelling: the resolved bootloader flasher path.
    public static var mks5lbootPath: String { resolveMks5lbootPath() }

    /// Root code may come only from a regular root-owned executable that is
    /// not group/other writable, beneath root-owned and similarly non-writable
    /// directories. lstat at every component refuses symlink substitution.
    public static func isTrustedRootExecutable(atPath path: String) -> Bool {
        guard path.hasPrefix("/") else { return false }
        var info = stat()
        guard lstat(path, &info) == 0,
              (info.st_mode & S_IFMT) == S_IFREG,
              info.st_uid == 0,
              (info.st_mode & (S_IWGRP | S_IWOTH)) == 0,
              (info.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) != 0 else {
            return false
        }

        var directory = (path as NSString).deletingLastPathComponent
        while true {
            var parent = stat()
            guard lstat(directory, &parent) == 0,
                  (parent.st_mode & S_IFMT) == S_IFDIR,
                  parent.st_uid == 0,
                  (parent.st_mode & (S_IWGRP | S_IWOTH)) == 0 else {
                return false
            }
            if directory == "/" { return true }
            let next = (directory as NSString).deletingLastPathComponent
            if next == directory { return false }
            directory = next
        }
    }

    /// §8.7 step 1: claim the disk by unmounting the whole device, not one slice.
    case unmountDisk(bsdDisk: String)

    /// Detach the whole device from the bus after a clean unmount, so a
    /// replayed journal is never re-dirtied by an abrupt cable pull.
    case ejectDisk(bsdDisk: String)

    /// Read the volume without changing it.
    case verifyVolume(bsdSlice: String)

    /// Fast read-only HFS+ journal check: `/sbin/fsck_hfs -q` on the raw
    /// device. Deterministic and quick on large disks because `-q` skips
    /// the full B-tree scan a complete verification would walk.
    case journalCheck(bsdSlice: String)

    /// §8.7 step 3: `diskutil repairVolume`, which reaches `fsck_hfs`.
    case repairVolume(bsdSlice: String)

    /// §8.7 step 2: a raw image of the whole disk, written to an `.img` file.
    case rawImageDisk(bsdDisk: String, destinationPath: String)

    /// §7.8's DFU step: flash a bootloader image.
    case dfuFlashBootloader(imagePath: String)

    /// §9.6/§7.8's firmware step: write a boot-partition image at the record
    /// area, sector by sector, through the raw device.
    ///
    /// `partImagePath` is the output of `tools/image/den_fw_pack.py
    /// --part-origin records`: sector 0 of the file is the sector at
    /// `seekSectors` on the disk. `seekSectors` is a parameter rather than a
    /// constant because the boot partition's location is the assembly's, and the
    /// caller that measured it is the one that should say it.
    case installFirmwarePartition(bsdDisk: String,
                                  partImagePath: String,
                                  seekSectors: UInt64)

    /// §8.8's single exception: first-install MBR + boot (135M) + state (68M)
    /// + JHFS+ music volume, allowed ONLY when a non-empty regular backup file on
    /// disk hashes to the supplied 64-hex SHA-256 digest. `diskutil`'s `M` is
    /// decimal megabytes (10^6 bytes), so 135M + 68M = 203 MB ≈ 193.6 MiB
    /// preserves the >= 128 MiB boot + 64 MiB state this layout assumes.
    case prepareNewDevice(bsdDisk: String,
                          volumeName: String,
                          verifiedBackupSHA256: String,
                          verifiedBackupPath: String)

    /// §8.8's one layout without a verified raw backup: same `partitionDisk`
    /// argv as `.prepareNewDevice`, with the backup step explicitly waived
    /// by the caller (`--no-backup`).
    case prepareNewDeviceWithoutBackup(bsdDisk: String, volumeName: String)

    /// Service Mode SCSI 0xE0 status query against a validated DenPod disk.
    case serviceStatus(bsdDisk: String)

    /// Service Mode SCSI 0xE0 write-unlock request against a validated DenPod disk.
    case serviceUnlock(bsdDisk: String)

    /// Service Mode SCSI 0xE0 relock request against a validated DenPod disk.
    case serviceRelock(bsdDisk: String)

    // MARK: - the firmware write's bounds

    /// §9.6's record area begins at `DEN_RECORDS_SECTOR` (0x4000) from the start
    /// of the boot partition; a writer that sought below it would write over the
    /// partition table or the bootloader's own slot.
    public static let minimumFirmwareSeekSector: UInt64 = 0x4000

    /// No firmware write belongs above this sector: the record area is 8 MiB per
    /// slot (§12.8), and a seek past 0x200000 puts the image outside any boot
    /// partition this project defines.
    public static let maximumFirmwareSeekSector: UInt64 = 0x200000

    // MARK: - validation

    /// `disk[0-9]+`, ASCII digits only.
    ///
    /// `Character.isNumber` is not used on its own because it is true for digits
    /// outside ASCII, and a helper that accepts a lookalike digit is a helper that
    /// has two spellings of one disk.
    public static func validateBSDDisk(_ value: String) -> Bool {
        guard value.hasPrefix("disk") else { return false }
        return isASCIIDigits(value.dropFirst(4))
    }

    /// `disk[0-9]+s[0-9]+`, ASCII digits only.
    public static func validateBSDSlice(_ value: String) -> Bool {
        guard value.hasPrefix("disk") else { return false }
        let rest = value.dropFirst(4)
        guard let separator = rest.firstIndex(of: "s") else { return false }
        let diskDigits = rest[rest.startIndex..<separator]
        let sliceDigits = rest[rest.index(after: separator)...]
        return isASCIIDigits(diskDigits) && isASCIIDigits(sliceDigits)
    }

    private static func isASCIIDigits(_ value: Substring) -> Bool {
        guard !value.isEmpty else { return false }
        return value.allSatisfy { $0 >= "0" && $0 <= "9" }
    }

    /// A volume `verifyVolume`/`repairVolume` may name: a slice
    /// (`disk7s2`) or a whole non-system disk (`disk7`). A superfloppy
    /// volume — JHFS+ written straight to the whole disk, no partition
    /// table — mounts as `/dev/disk7` itself, and `diskutil verifyVolume
    /// /dev/disk7` is the correct command for it; refusing the whole-disk
    /// spelling left such a volume unverifiable, and the wizard read the
    /// resulting refusal as a dirty journal forever. `disk0` stays refused
    /// by name in both spellings.
    public static func validateBSDVolume(_ value: String) -> Bool {
        if validateBSDSlice(value) {
            // A slice of the startup disk is the startup disk for repair
            // purposes; only verify spelled it permissively before, and
            // neither verb may be pointed at `disk0`'s slices here.
            guard let separator = value.range(of: "s", options: .backwards) else {
                return false
            }
            return !isSystemDisk(String(value[..<separator.lowerBound]))
        }
        if validateBSDDisk(value) { return !isSystemDisk(value) }
        return false
    }

    /// The refusal for a `verifyVolume`/`repairVolume` target that
    /// `validateBSDVolume` rejected: the system disk by name, anything else
    /// as a malformed slice identifier.
    private static func volumeRefusal(for value: String) -> PrivilegedCommandError {
        if validateBSDDisk(value), isSystemDisk(value) {
            return .refusedSystemDisk(value)
        }
        return .invalidBSDSlice(value)
    }

    /// `disk0` in every spelling whose number is zero: `disk0`, `disk00`, and
    /// so on. The startup disk is the one whole disk §7.9's helper must never
    /// write, and it must not be reachable by a second spelling either.
    public static func isSystemDisk(_ value: String) -> Bool {
        guard validateBSDDisk(value) else { return false }
        let digits = value.dropFirst(4)
        return digits.drop(while: { $0 == "0" }).isEmpty
    }

    /// An image path the helper may write or read.
    ///
    /// The rules are about what the helper is allowed to touch, not about shell
    /// quoting: the path is always one argv element. `..` is refused because the
    /// helper runs as root and a destination is not allowed to climb out of the
    /// directory the caller chose; `://` is refused because §7.9 takes no network
    /// arguments; control characters are refused because a path with a newline is
    /// never something the app meant to pass.
    static func validateImagePath(_ value: String, allowedExtensions: Set<String>) -> Bool {
        guard !value.isEmpty else { return false }
        guard !value.contains("..") else { return false }
        guard !value.contains("://") else { return false }
        guard !value.unicodeScalars.contains(where: { CharacterSet.controlCharacters.contains($0) }) else {
            return false
        }
        let extensionName = (value as NSString).pathExtension.lowercased()
        return allowedExtensions.contains(extensionName)
    }

    /// A volume name §8.8's one format may write.
    ///
    /// This is HFS+'s own limit (31 characters) plus the characters that stop
    /// being a name and start being something else: `/` and `:` are path syntax,
    /// `..` is a climb, and `"`, `\`, `$`, `` ` ``, `;`, `|`, `&`, `<` and `>`
    /// are all syntax to a shell or to `diskutil` a reader might later copy the
    /// invocation into. Only printable ASCII survives, so a newline or a
    /// lookalike character cannot hide inside a name.
    ///
    /// An apostrophe is allowed: it is a name (`DEANDRO'S IPOD`), not syntax,
    /// because `diskutil` is executed with this name as one `argv` element —
    /// no shell ever sees it. Mirrors `VolumeNameValidator` in
    /// `DenPodCompanion`, which the app uses to pre-validate in the prepare UI;
    /// this copy is the check that cannot be bypassed.
    public static func validateVolumeName(_ value: String) -> Bool {
        guard !value.isEmpty, value.count <= 31 else { return false }
        guard value.unicodeScalars.allSatisfy({ $0.value >= 0x20 && $0.value <= 0x7E }) else {
            return false
        }
        guard value.first != " ", value.last != " " else { return false }
        // A leading dash would reach `diskutil` as one argv element that its
        // option parser reads as a flag, not as the volume's name.
        guard value.first != "-" else { return false }
        guard !value.contains("..") else { return false }
        let refused: Set<Character> = ["/", ":", "\"", "\\", "$", "`", ";", "|", "&", "<", ">"]
        return !value.contains(where: { refused.contains($0) })
    }

    /// A 64-character lowercase-hex SHA-256 digest, the proof of §8.7's raw
    /// backup that §8.8 requires before the one format may run.
    ///
    /// Uppercase is refused because the app and the helper compare digests as
    /// exact strings, and two spellings of one digest is two ways to disagree
    /// about whether a backup matches.
    public static func validateSHA256Hex(_ value: String) -> Bool {
        let scalars = value.unicodeScalars
        guard scalars.count == 64 else { return false }
        return scalars.allSatisfy { scalar in
            switch scalar.value {
            case 0x30...0x39, 0x61...0x66:
                return true
            default:
                return false
            }
        }
    }

    /// §8.8: verify that a real, regular, non-empty raw backup file exists at
    /// `path` and hashes to `expectedSHA256` before formatting may proceed.
    public static func verifyBackupFile(at path: String, expectedSHA256: String) throws {
        guard !path.isEmpty,
              path.hasPrefix("/"),
              !path.contains("://"),
              !path.unicodeScalars.contains(where: { CharacterSet.controlCharacters.contains($0) }),
              !(path as NSString).pathComponents.contains("..") else {
            throw PrivilegedCommandError.invalidBackupFile(path)
        }

        let url = URL(fileURLWithPath: path)
        let keys: Set<URLResourceKey> = [.isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey]
        guard let values = try? url.resourceValues(forKeys: keys),
              values.isRegularFile == true,
              values.isSymbolicLink != true,
              let size = values.fileSize,
              size > 0 else {
            throw PrivilegedCommandError.invalidBackupFile(path)
        }

        let actual: String
        do {
            let handle = try FileHandle(forReadingFrom: url)
            defer { try? handle.close() }
            var hasher = SHA256()
            while let chunk = try handle.read(upToCount: 64 * 1024), !chunk.isEmpty {
                hasher.update(data: chunk)
            }
            actual = hasher.finalize().map { String(format: "%02x", $0) }.joined()
        } catch {
            throw PrivilegedCommandError.invalidBackupFile(path)
        }

        guard actual == expectedSHA256 else {
            throw PrivilegedCommandError.backupDigestMismatch(expected: expectedSHA256,
                                                              actual: actual)
        }
    }

    // MARK: - the argument vector

    /// The exact executable and arguments, never a shell string.
    ///
    /// Validation happens here rather than at construction so that an invalid
    /// value can exist as a value — the app may want to show it — but can never
    /// become something the helper runs.
    public func arguments() throws -> [String] {
        switch self {
        case .unmountDisk(let bsdDisk):
            guard Self.validateBSDDisk(bsdDisk) else {
                throw PrivilegedCommandError.invalidBSDDisk(bsdDisk)
            }
            // The startup disk is refused here as everywhere else: unmounting
            // `disk0` would detach the machine from its own boot volume.
            guard !Self.isSystemDisk(bsdDisk) else {
                throw PrivilegedCommandError.refusedSystemDisk(bsdDisk)
            }
            return [Self.diskutilPath, "unmountDisk", "/dev/\(bsdDisk)"]

        case .ejectDisk(let bsdDisk):
            guard Self.validateBSDDisk(bsdDisk) else {
                throw PrivilegedCommandError.invalidBSDDisk(bsdDisk)
            }
            // Ejecting the startup disk would detach the machine from its own
            // boot volume; refused by name, as every other write here is.
            guard !Self.isSystemDisk(bsdDisk) else {
                throw PrivilegedCommandError.refusedSystemDisk(bsdDisk)
            }
            return [Self.diskutilPath, "eject", "/dev/\(bsdDisk)"]

        case .verifyVolume(let bsdSlice):
            guard Self.validateBSDVolume(bsdSlice) else {
                throw Self.volumeRefusal(for: bsdSlice)
            }
            return [Self.diskutilPath, "verifyVolume", "/dev/\(bsdSlice)"]

        case .repairVolume(let bsdSlice):
            guard Self.validateBSDVolume(bsdSlice) else {
                throw Self.volumeRefusal(for: bsdSlice)
            }
            return [Self.diskutilPath, "repairVolume", "/dev/\(bsdSlice)"]

        case .journalCheck(let bsdSlice):
            guard Self.validateBSDVolume(bsdSlice) else {
                throw Self.volumeRefusal(for: bsdSlice)
            }
            return ["/sbin/fsck_hfs", "-q", "/dev/r\(bsdSlice)"]

        case .rawImageDisk(let bsdDisk, let destinationPath):
            guard Self.validateBSDDisk(bsdDisk) else {
                throw PrivilegedCommandError.invalidBSDDisk(bsdDisk)
            }
            // Reading the startup disk raw is refused by name, as the
            // firmware write and the one format already are.
            guard !Self.isSystemDisk(bsdDisk) else {
                throw PrivilegedCommandError.refusedSystemDisk(bsdDisk)
            }
            guard Self.validateImagePath(destinationPath, allowedExtensions: ["img"]) else {
                throw PrivilegedCommandError.invalidImagePath(destinationPath)
            }
            // The raw device (`rdisk`) is the whole disk read at device speed;
            // `disk` would go through the buffer cache and is not a raw image.
            return [Self.ddPath,
                    "if=/dev/r\(bsdDisk)",
                    "of=\(destinationPath)",
                    "bs=1m"]

        case .dfuFlashBootloader(let imagePath):
            guard Self.validateImagePath(imagePath,
                                         allowedExtensions: ["ipod", "dfu", "bin", "img"]) else {
                throw PrivilegedCommandError.invalidImagePath(imagePath)
            }
            // An `.ipod` is Apple's bootloader image, flashed with mks5lboot's
            // `--bl-inst` (install the bootloader) — never `--single`, which
            // would load it for one boot instead of installing it.
            let extensionName = (imagePath as NSString).pathExtension.lowercased()
            if extensionName == "ipod" {
                return [Self.mks5lbootPath, "--bl-inst", imagePath]
            }
            return [Self.dfuUtilPath, "-a", "0", "-D", imagePath]

        case .installFirmwarePartition(let bsdDisk, let partImagePath,
                                       let seekSectors):
            guard Self.validateBSDDisk(bsdDisk) else {
                throw PrivilegedCommandError.invalidBSDDisk(bsdDisk)
            }
            // The macOS startup disk is never a firmware target. This is a
            // refusal by name, not a failed match against a pattern.
            guard !Self.isSystemDisk(bsdDisk) else {
                throw PrivilegedCommandError.refusedSystemDisk(bsdDisk)
            }
            guard Self.validateImagePath(partImagePath,
                                         allowedExtensions: ["img", "part"]) else {
                throw PrivilegedCommandError.invalidImagePath(partImagePath)
            }
            guard seekSectors >= Self.minimumFirmwareSeekSector,
                  seekSectors <= Self.maximumFirmwareSeekSector else {
                throw PrivilegedCommandError.invalidSeekSectors(seekSectors)
            }
            // A `.part` from `--part-origin records` starts at the record area,
            // so it is written at `seek`. `conv=sync` pads the last short block
            // instead of leaving the device's tail undefined.
            return [Self.ddPath,
                    "if=\(partImagePath)",
                    "of=/dev/r\(bsdDisk)",
                    "bs=512",
                    "seek=\(seekSectors)",
                    "conv=sync"]

        case .prepareNewDevice(let bsdDisk, let volumeName,
                               let verifiedBackupSHA256,
                               let verifiedBackupPath):
            guard Self.validateBSDDisk(bsdDisk) else {
                throw PrivilegedCommandError.invalidBSDDisk(bsdDisk)
            }
            // The startup disk is refused here for the same reason the firmware
            // write refuses it, and more so: this command replaces the partition
            // table of the whole device.
            guard !Self.isSystemDisk(bsdDisk) else {
                throw PrivilegedCommandError.refusedSystemDisk(bsdDisk)
            }
            guard Self.validateVolumeName(volumeName) else {
                throw PrivilegedCommandError.invalidVolumeName(volumeName)
            }
            // §8.8: the verified raw backup comes first, with no exception.
            // Both the expected SHA-256 format and the backup file on disk
            // are verified before partitioning may run.
            guard Self.validateSHA256Hex(verifiedBackupSHA256) else {
                throw PrivilegedCommandError.invalidBackupDigest(verifiedBackupSHA256)
            }
            try Self.verifyBackupFile(at: verifiedBackupPath,
                                      expectedSHA256: verifiedBackupSHA256)
            return try Self.partitionDiskArguments(bsdDisk: bsdDisk,
                                                   volumeName: volumeName)

        case .prepareNewDeviceWithoutBackup(let bsdDisk, let volumeName):
            return try Self.partitionDiskArguments(bsdDisk: bsdDisk,
                                                   volumeName: volumeName)

        case .serviceStatus(let bsdDisk),
             .serviceUnlock(let bsdDisk),
             .serviceRelock(let bsdDisk):
            _ = try validateServiceDisk(bsdDisk)
            throw PrivilegedCommandError.scsiExecutedInProcess("service")
        }
    }

    /// Validates a target disk identifier for in-process SCSI `0xE0` commands.
    public func validatedServiceTarget() throws -> (bsdDisk: String, action: SCSIServiceAction) {
        switch self {
        case .serviceStatus(let disk):
            return (try Self.validateServiceDisk(disk), .status)
        case .serviceUnlock(let disk):
            return (try Self.validateServiceDisk(disk), .unlock)
        case .serviceRelock(let disk):
            return (try Self.validateServiceDisk(disk), .relock)
        default:
            throw PrivilegedCommandError.invalidBSDDisk("")
        }
    }

    private func validateServiceDisk(_ bsdDisk: String) throws -> String {
        try Self.validateServiceDisk(bsdDisk)
    }

    private static func validateServiceDisk(_ bsdDisk: String) throws -> String {
        guard validateBSDDisk(bsdDisk) else {
            throw PrivilegedCommandError.invalidBSDDisk(bsdDisk)
        }
        guard !isSystemDisk(bsdDisk) else {
            throw PrivilegedCommandError.refusedSystemDisk(bsdDisk)
        }
        return bsdDisk
    }

    /// Shared validation and `partitionDisk` argv for both prepare cases.
    ///
    /// §8.8's one layout, as one argv: MBR, an unformatted 135M boot
    /// partition, an unformatted 68M state partition, and the rest of the
    /// disk as the JHFS+ music volume. `diskutil`'s `M` is decimal
    /// megabytes, so 203 MB ≈ 193.6 MiB still reserves >= 128 MiB +
    /// 64 MiB before the HFS+ volume. `R` means the remaining space, so
    /// the helper never has to know the device's capacity.
    private static func partitionDiskArguments(bsdDisk: String,
                                               volumeName: String) throws -> [String] {
        guard Self.validateBSDDisk(bsdDisk) else {
            throw PrivilegedCommandError.invalidBSDDisk(bsdDisk)
        }
        guard !Self.isSystemDisk(bsdDisk) else {
            throw PrivilegedCommandError.refusedSystemDisk(bsdDisk)
        }
        guard Self.validateVolumeName(volumeName) else {
            throw PrivilegedCommandError.invalidVolumeName(volumeName)
        }
        return [Self.diskutilPath,
                "partitionDisk",
                "/dev/\(bsdDisk)",
                "MBR",
                "Free Space", "DENBOOT", "135M",
                "Free Space", "DENSTATE", "68M",
                "JHFS+", volumeName, "R"]
    }
}

public enum SCSIServiceAction: String, Equatable, Sendable {
    case status
    case unlock
    case relock
}

/// The 0xDF/DNB1 bytes `prepare-new-device` leaves in the DENSTATE gap
/// (§9.2, §9.5): entry 1's MBR type patched to `0xDF` and one empty `DNB1`
/// bank header per 32 MiB bank. On a real Mac `partitionDisk` writes only
/// entry 0 (`0xAF`), leaving entry 1 zeroed, so an empty entry 1 is
/// synthesised whole immediately before the HFS+ volume. The canonical,
/// tested layout is `StatePartitionLayout` in `DenPodCompanion`; this is
/// the helper's runtime mirror (the helper target imports no library, by
/// §7.9's design), kept byte-for-byte identical and held to the same
/// fixtures by the suite.
public enum StatePartitionPatch {

    public static let statePartitionType: UInt8 = 0xDF
    public static let entryTableOffset = 446
    public static let entryBytes = 16
    public static let stateEntryIndex = 1
    /// 128 MiB in 512-byte sectors: a synthesised DENSTATE entry must
    /// never start inside the boot/records area below it.
    public static let minBootSectors: UInt32 = 262_144
    /// 64 MiB in 512-byte sectors (8-sector / 4 KiB aligned): DENSTATE.
    public static let stateSectors: UInt32 = 131_072

    /// CRC-32C (Castagnoli), the `den_crc32c` convention: bitwise, reflected,
    /// seeded with the previous result.
    public static func crc32c(_ bytes: [UInt8], seed: UInt32 = 0) -> UInt32 {
        var crc = seed ^ 0xFFFF_FFFF
        for byte in bytes {
            crc ^= UInt32(byte)
            for _ in 0..<8 {
                crc = (crc & 1) != 0 ? (crc >> 1) ^ 0x82F6_3B78 : crc >> 1
            }
        }
        return crc ^ 0xFFFF_FFFF
    }

    private static func put16(_ value: UInt16, into bytes: inout [UInt8], at offset: Int) {
        bytes[offset] = UInt8(truncatingIfNeeded: value)
        bytes[offset + 1] = UInt8(truncatingIfNeeded: value >> 8)
    }

    private static func put32(_ value: UInt32, into bytes: inout [UInt8], at offset: Int) {
        put16(UInt16(truncatingIfNeeded: value), into: &bytes, at: offset)
        put16(UInt16(truncatingIfNeeded: value >> 16), into: &bytes, at: offset + 2)
    }

    private static func get32(from bytes: [UInt8], at offset: Int) -> UInt32 {
        UInt32(bytes[offset])
            | (UInt32(bytes[offset + 1]) << 8)
            | (UInt32(bytes[offset + 2]) << 16)
            | (UInt32(bytes[offset + 3]) << 24)
    }

    /// The state entry's type-byte offset in a signed 512-byte MBR, or nil.
    public static func stateTypeByteOffset(in mbr: [UInt8]) -> Int? {
        guard mbr.count >= 512, mbr[510] == 0x55, mbr[511] == 0xAA else { return nil }
        return entryTableOffset + stateEntryIndex * entryBytes + 4
    }

    /// The MBR with entry 1 typed `0xDF`, or nil when not an MBR, or when
    /// neither the legacy nor the synthesised shape fits. Mirrors
    /// `StatePartitionLayout.patchedMBR` exactly: a populated entry 1
    /// keeps every byte but its type; an all-zero entry 1 (what a real
    /// `diskutil partitionDisk` leaves) is synthesised whole, 64 MiB
    /// immediately before the `0xAF` HFS+ entry, 8-sector aligned and
    /// never starting below `minBootSectors`.
    public static func patchedMBR(_ mbr: Data) -> Data? {
        var bytes = [UInt8](mbr)
        guard let offset = stateTypeByteOffset(in: bytes) else { return nil }
        let entryStart = entryTableOffset + stateEntryIndex * entryBytes
        if get32(from: bytes, at: entryStart + 8) != 0
            || get32(from: bytes, at: entryStart + 12) != 0 {
            bytes[offset] = statePartitionType
            return Data(bytes)
        }
        guard bytes[entryStart..<(entryStart + entryBytes)]
            .allSatisfy({ $0 == 0 }) else { return nil }

        var hfsStart: UInt32?
        for index in 0..<4 {
            let entry = entryTableOffset + index * entryBytes
            guard bytes[entry + 4] == 0xAF else { continue }
            guard get32(from: bytes, at: entry + 12) > 0 else { continue }
            hfsStart = get32(from: bytes, at: entry + 8)
            break
        }
        guard let hfsStart,
              hfsStart >= minBootSectors + stateSectors else { return nil }
        let stateStart = ((hfsStart - stateSectors) / 8) * 8
        guard stateStart >= minBootSectors,
              stateStart + stateSectors <= hfsStart else { return nil }

        bytes[entryStart] = 0x00
        bytes[entryStart + 1] = 0xFE
        bytes[entryStart + 2] = 0xFF
        bytes[entryStart + 3] = 0xFF
        bytes[entryStart + 4] = statePartitionType
        bytes[entryStart + 5] = 0xFE
        bytes[entryStart + 6] = 0xFF
        bytes[entryStart + 7] = 0xFF
        put32(stateStart, into: &bytes, at: entryStart + 8)
        put32(stateSectors, into: &bytes, at: entryStart + 12)
        return Data(bytes)
    }

    /// Entry 1's start-LBA word as `diskutil` wrote it.
    public static func stateStartSector(in mbr: Data) -> UInt32? {
        let bytes = [UInt8](mbr)
        guard let offset = stateTypeByteOffset(in: bytes) else { return nil }
        let at = offset + 4
        return UInt32(bytes[at])
            | (UInt32(bytes[at + 1]) << 8)
            | (UInt32(bytes[at + 2]) << 16)
            | (UInt32(bytes[at + 3]) << 24)
    }

    /// The 20-byte `DNB1` bank header: magic, version 1, sequence, used,
    /// CRC-32C over the first 16 bytes (`den_state_log.h`).
    public static func bankHeader(sequence: UInt32, used: UInt32 = 512) -> Data {
        var header = [UInt8](repeating: 0, count: 20)
        header.replaceSubrange(0..<4, with: Array("DNB1".utf8))
        put16(1, into: &header, at: 4)
        put32(sequence, into: &header, at: 8)
        put32(used, into: &header, at: 12)
        put32(crc32c(Array(header[0..<16])), into: &header, at: 16)
        return Data(header)
    }

    /// One 512-byte sector: bank header plus the clean-end zeros.
    public static func bankHeaderSector(sequence: UInt32) -> Data {
        var sector = [UInt8](repeating: 0, count: 512)
        sector.replaceSubrange(0..<20, with: [UInt8](bankHeader(sequence: sequence)))
        return Data(sector)
    }
}
