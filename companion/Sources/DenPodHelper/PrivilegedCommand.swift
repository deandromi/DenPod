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
//   * Five cases, and no way to add a sixth from outside this module. There is no
//     `run(String)` and no shell. `arguments()` returns an executable and an argv
//     array, so a filename with a space, a quote or a `$` is one argument rather
//     than syntax.
//   * A BSD disk is `disk<digits>` and a slice is `disk<digits>s<digits>`, with
//     ASCII digits only. `/dev/disk0` is not an identifier — the `/dev/` prefix is
//     added here, after validation, so the caller can never choose the path.
//   * The two paths are images, not commands: an `.img` destination for the raw
//     read and a `.dfu`/`.bin`/`.img` bootloader for the flash. `..` is refused
//     because the helper runs as root, and a URL is refused because §7.9 says the
//     helper takes no arguments from the network.
//   * Every executable is an absolute path chosen here. The helper never searches
//     `PATH`, so a planted `diskutil` earlier in a directory is not a way in.
//
// The three `diskutil` commands are §8.7's repair sequence: claim the disk
// (unmount), read the volume (verify), replay the journal (repair). The raw image
// is `/bin/dd` against the raw device, because §8.7 step 2 wants the whole disk
// as it sits, before `fsck_hfs` touches anything.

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

    public var errorDescription: String? {
        switch self {
        case .invalidBSDDisk(let value):
            return "not a BSD disk identifier (disk<digits>): \(value)"
        case .invalidBSDSlice(let value):
            return "not a BSD slice identifier (disk<digits>s<digits>): \(value)"
        case .invalidImagePath(let value):
            return "not an accepted image path: \(value)"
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

    /// The bootloader flasher, at Homebrew's Apple-silicon prefix.
    ///
    /// A fixed absolute path rather than a `PATH` lookup: §7.9's helper must not
    /// let the environment choose which program runs as root. If the tool is not
    /// installed at this path, the helper reports that it is missing; it does not
    /// go looking for another one.
    public static let dfuUtilPath = "/opt/homebrew/bin/dfu-util"

    /// §8.7 step 1: claim the disk by unmounting the whole device, not one slice.
    case unmountDisk(bsdDisk: String)

    /// Read the volume without changing it.
    case verifyVolume(bsdSlice: String)

    /// §8.7 step 3: `diskutil repairVolume`, which reaches `fsck_hfs`.
    case repairVolume(bsdSlice: String)

    /// §8.7 step 2: a raw image of the whole disk, written to an `.img` file.
    case rawImageDisk(bsdDisk: String, destinationPath: String)

    /// §7.8's DFU step: flash a bootloader image.
    case dfuFlashBootloader(imagePath: String)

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
            return [Self.diskutilPath, "unmountDisk", "/dev/\(bsdDisk)"]

        case .verifyVolume(let bsdSlice):
            guard Self.validateBSDSlice(bsdSlice) else {
                throw PrivilegedCommandError.invalidBSDSlice(bsdSlice)
            }
            return [Self.diskutilPath, "verifyVolume", "/dev/\(bsdSlice)"]

        case .repairVolume(let bsdSlice):
            guard Self.validateBSDSlice(bsdSlice) else {
                throw PrivilegedCommandError.invalidBSDSlice(bsdSlice)
            }
            return [Self.diskutilPath, "repairVolume", "/dev/\(bsdSlice)"]

        case .rawImageDisk(let bsdDisk, let destinationPath):
            guard Self.validateBSDDisk(bsdDisk) else {
                throw PrivilegedCommandError.invalidBSDDisk(bsdDisk)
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
            guard Self.validateImagePath(imagePath, allowedExtensions: ["dfu", "bin", "img"]) else {
                throw PrivilegedCommandError.invalidImagePath(imagePath)
            }
            return [Self.dfuUtilPath, "-a", "0", "-D", imagePath]
        }
    }
}
