// DenPod companion — the files a freshly prepared volume must carry (§7.6, §9.9).
//
// A volume that boots to E-09 ("No DenPod index") has no `/denpod-index`, and a
// volume whose `.denpod/device.json` was never written reports board
// `0x00000000`. Both files are the companion's to write: the index describes
// the library (§9.9) and `device.json` is what `DeviceMonitor.readFacts` reads
// back for name, version, bootloader and board. This file is the one writer
// for both, so prepare, the install wizard and an empty sync cannot each
// invent a half of the pair.

import Foundation

/// `.denpod/device.json`, matching `DeviceMonitor.readFacts`' keys:
/// `name`, `version`, `bootloader`/`bootloaderVersion`, `board`/`boardID`
/// (a JSON number, because `readFacts` parses the board with `NSNumber`
/// first and a hex string would be ignored), and `failureCode`.
public struct DeviceJSONFile: Codable, Equatable, Sendable {
    public var name: String?
    public var version: String?
    /// Spelled `bootloader` in the task's vocabulary; `readFacts` accepts
    /// `bootloaderVersion` first, so both keys are written and either reads.
    public var bootloader: String?
    public var bootloaderVersion: String?
    public var board: UInt32?
    public var boardID: UInt32?
    public var failureCode: String?

    public init(name: String? = nil,
                version: String? = nil,
                bootloader: String? = nil,
                bootloaderVersion: String? = nil,
                board: UInt32? = nil,
                boardID: UInt32? = nil,
                failureCode: String? = nil) {
        self.name = name
        self.version = version
        self.bootloaderVersion = bootloaderVersion ?? bootloader
        self.bootloader = bootloader ?? bootloaderVersion
        self.boardID = boardID ?? board
        self.board = board ?? boardID
        self.failureCode = failureCode
    }

    public var effectiveBoardID: UInt32? {
        if let boardID, boardID != 0 { return boardID }
        if let board, board != 0 { return board }
        return nil
    }

    public var effectiveBootloaderVersion: String? {
        if let bootloaderVersion, !bootloaderVersion.isEmpty { return bootloaderVersion }
        if let bootloader, !bootloader.isEmpty { return bootloader }
        return nil
    }

    /// Newer non-empty fields win; a field the newer record does not know —
    /// an absent bootloader or a zero board — keeps the value already on the
    /// volume instead of erasing real information with an unknown.
    ///
    /// The placeholder version `"0.0.0"` (what a development manifest that was
    /// never stamped carries) is treated as unset for this purpose: a newer
    /// `"0.0.0"` firmware or bootloader version never erases a real reported
    /// version already on the volume, and a newer zero board never erases a
    /// non-zero one (`effectiveBoardID` already ignores zero).
    ///
    /// `failureCode` follows the same keep-the-old rule for a nil newer
    /// value — an unknown must not erase a recorded failure — so clearing a
    /// failure is an explicit act (`clearFailureCode`), never a side effect
    /// of writing a record that does not mention one.
    public func merging(newer: DeviceJSONFile,
                        clearFailureCode: Bool = false) -> DeviceJSONFile {
        DeviceJSONFile(
            name: nonEmpty(newer.name) ?? name,
            version: meaningfulVersion(newer.version)
                ?? meaningfulVersion(version)
                ?? newer.version ?? version,
            bootloader: meaningfulVersion(newer.effectiveBootloaderVersion)
                ?? meaningfulVersion(effectiveBootloaderVersion)
                ?? newer.effectiveBootloaderVersion ?? effectiveBootloaderVersion,
            board: newer.effectiveBoardID ?? effectiveBoardID,
            failureCode: clearFailureCode ? nil : (newer.failureCode ?? failureCode))
    }

    private func nonEmpty(_ value: String?) -> String? {
        guard let value, !value.isEmpty else { return nil }
        return value
    }

    /// A version that carries information: present, and not the `"0.0.0"`
    /// placeholder a development build writes before anything is stamped.
    private func meaningfulVersion(_ value: String?) -> String? {
        guard let value, !value.isEmpty else { return nil }
        guard value.trimmingCharacters(in: .whitespacesAndNewlines) != "0.0.0" else {
            return nil
        }
        return value
    }

    private enum CodingKeys: String, CodingKey {
        case name, version, bootloader, bootloaderVersion
        case board, boardID, failureCode
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        let decodedName = try container.decodeIfPresent(String.self, forKey: .name)
        let decodedVersion = try container.decodeIfPresent(String.self, forKey: .version)
        let decodedBootloader = try container.decodeIfPresent(String.self, forKey: .bootloader)
        let decodedBootloaderVersion = try container.decodeIfPresent(String.self, forKey: .bootloaderVersion)
        let decodedBoard = try container.decodeIfPresent(UInt32.self, forKey: .board)
        let decodedBoardID = try container.decodeIfPresent(UInt32.self, forKey: .boardID)
        let decodedFailure = try container.decodeIfPresent(String.self, forKey: .failureCode)
        self.init(name: decodedName,
                  version: decodedVersion,
                  bootloader: decodedBootloader,
                  bootloaderVersion: decodedBootloaderVersion,
                  board: decodedBoard,
                  boardID: decodedBoardID,
                  failureCode: decodedFailure)
    }

    public func encode(to encoder: Encoder) throws {
        var container = encoder.container(keyedBy: CodingKeys.self)
        try container.encodeIfPresent(name, forKey: .name)
        try container.encodeIfPresent(version, forKey: .version)
        try container.encodeIfPresent(effectiveBootloaderVersion, forKey: .bootloader)
        try container.encodeIfPresent(effectiveBootloaderVersion, forKey: .bootloaderVersion)
        try container.encodeIfPresent(effectiveBoardID, forKey: .board)
        try container.encodeIfPresent(effectiveBoardID, forKey: .boardID)
        try container.encodeIfPresent(failureCode, forKey: .failureCode)
    }
}

/// Writes `/denpod-index` (when absent or unreadable) and `.denpod/device.json`.
public enum DeviceBootstrap {

    public static let markerDirectoryName = ".denpod"
    public static let deviceJSONFileName = "device.json"

    public static func indexURL(at mountURL: URL) -> URL {
        mountURL.appendingPathComponent(DenPodIndexWriter.fileName)
    }

    public static func deviceJSONURL(at mountURL: URL) -> URL {
        mountURL.appendingPathComponent(markerDirectoryName, isDirectory: true)
            .appendingPathComponent(deviceJSONFileName)
    }

    /// The record `device.json` would be read from, verified against the mount.
    ///
    /// When `.denpod` is a regular file (the old marker spelling `readFacts`
    /// also accepts) the JSON goes into that file; otherwise it is
    /// `.denpod/device.json`. A `.denpod` that is a **symlink** — to a
    /// directory or to a file — is refused with `SafeMountPathError` before
    /// either spelling is chosen, so the legacy regular-file spelling is only
    /// ever followed when it is a real regular file inside the mount (CC7).
    private static func deviceJSONTargetURL(at mountURL: URL) throws -> URL {
        let marker = mountURL.appendingPathComponent(markerDirectoryName)
        let verifiedMarker = try SafeMountPath.verifiedFileURL(marker,
                                                               relativeTo: mountURL)
        let values = try? verifiedMarker.resourceValues(
            forKeys: [.isDirectoryKey, .isRegularFileKey])
        if values?.isRegularFile == true {
            // Legacy spelling: `.denpod` is a regular file holding the JSON.
            // `verifiedFileURL` already refused it when it is a symlink.
            return verifiedMarker
        }
        // Missing, or a real directory: the JSON lives at `.denpod/device.json`,
        // whose parent chain `verifiedFileURL` walks for symlink components.
        return try SafeMountPath.verifiedFileURL(deviceJSONURL(at: mountURL),
                                                 relativeTo: mountURL)
    }

    /// The most `readDeviceJSON` will load: `device.json` carries a handful of
    /// small fields, so 1 MB is far past any legitimate record and a file over
    /// the cap is refused before its bytes are loaded into memory.
    private static let maximumDeviceJSONBytes = 1024 * 1024

    public static func readDeviceJSON(at mountURL: URL) -> DeviceJSONFile? {
        guard let target = try? deviceJSONTargetURL(at: mountURL),
              let data = try? SafeMountPath.readVerifiedFile(
                  target, relativeTo: mountURL,
                  maximumBytes: maximumDeviceJSONBytes) else {
            // Unsafe path (symlinked `.denpod` or target, escape, non-regular
            // file, over the cap) or absent: nil, never a followed symlink.
            return nil
        }
        return try? JSONDecoder().decode(DeviceJSONFile.self, from: data)
    }

    /// Write `device.json`, preserving fields already on the volume that the
    /// new record does not know (see `DeviceJSONFile.merging`).
    ///
    /// `clearFailureCode` is the explicit way to retire a recorded failure:
    /// a plain write never clears one, because a record that does not mention
    /// a failure does not know it is gone. Call it only with evidence the
    /// failure is resolved — a confirmed install or a clean report.
    public static func writeDeviceJSON(at mountURL: URL,
                                       deviceName: String,
                                       version: String?,
                                       bootloader: String?,
                                       boardID: UInt32?,
                                       failureCode: String? = nil,
                                       clearFailureCode: Bool = false) throws {
        let incoming = DeviceJSONFile(
            name: deviceName.isEmpty ? nil : deviceName,
            version: version,
            bootloader: bootloader,
            board: boardID,
            failureCode: failureCode)
        let merged = (readDeviceJSON(at: mountURL) ?? DeviceJSONFile())
            .merging(newer: incoming, clearFailureCode: clearFailureCode)

        let target = try deviceJSONTargetURL(at: mountURL)
        if target.lastPathComponent == deviceJSONFileName {
            // Create `.denpod` only through the verified helper, so a symlinked
            // (or raced-swapped) `.denpod` is refused before the JSON is
            // written through it (CC7).
            _ = try SafeMountPath.createVerifiedDirectory(
                target.deletingLastPathComponent(), relativeTo: mountURL)
        }
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys, .prettyPrinted]
        let data = try encoder.encode(merged)
        try data.write(to: target, options: [.atomic])
    }

    /// Explicitly retire the recorded `failureCode`, preserving every other
    /// field the volume already holds. Returns true when a code was cleared;
    /// false when there was nothing to clear (no file, or no code in it).
    public static func clearFailureCode(at mountURL: URL) throws -> Bool {
        guard let current = readDeviceJSON(at: mountURL),
              current.failureCode != nil else {
            return false
        }
        try writeDeviceJSON(at: mountURL,
                            deviceName: current.name ?? "",
                            version: current.version,
                            bootloader: current.effectiveBootloaderVersion,
                            boardID: current.effectiveBoardID,
                            clearFailureCode: true)
        return true
    }

    /// Write an empty, valid `/denpod-index` when none is there (or the one
    /// there cannot be read as an index). Returns true when a file was written.
    @discardableResult
    public static func ensureEmptyIndex(at mountURL: URL) throws -> Bool {
        // The index lives at the mount's root; verify the target itself so a
        // symlinked `/denpod-index` is refused rather than read or replaced
        // through (CC7). `readTracks(at:)` and `write(_:to:)` verify again
        // relative to the file's own directory.
        let url = try SafeMountPath.verifiedFileURL(indexURL(at: mountURL),
                                                    relativeTo: mountURL)
        if FileManager.default.fileExists(atPath: url.path),
           (try? DenPodIndexWriter.readTracks(at: url)) != nil {
            return false
        }
        _ = try DenPodIndexWriter.write([], to: url)
        return true
    }

    /// The bootstrap pair: an empty valid index (if absent) and a real
    /// `device.json`. Used after prepare and before eject, once the volume
    /// is mounted, so the device never boots to E-09 over a missing index.
    public static func writeBootstrapFiles(at mountURL: URL,
                                           deviceName: String,
                                           version: String?,
                                           bootloader: String?,
                                           boardID: UInt32?) throws {
        _ = try ensureEmptyIndex(at: mountURL)
        try writeDeviceJSON(at: mountURL,
                            deviceName: deviceName,
                            version: version,
                            bootloader: bootloader,
                            boardID: boardID)
    }
}

/// A volume name §8.8's one format may write, as the app validates it before
/// the helper is asked. Mirrors `PrivilegedCommand.validateVolumeName` in
/// `DenPodHelper` (the helper target cannot import this library): HFS+'s
/// 31-character limit, printable ASCII only, no path syntax, no leading or
/// trailing space, and no leading dash — one `argv` element that begins with
/// `-` is read by `diskutil`'s option parser as a flag, not as the name. An
/// apostrophe is a name, not syntax — `DEANDRO'S IPOD` — because every
/// execution path passes the name as one `argv` element, never through a
/// shell.
public enum VolumeNameValidator {

    public static func isValid(_ value: String) -> Bool {
        guard !value.isEmpty, value.count <= 31 else { return false }
        guard value.unicodeScalars.allSatisfy({ $0.value >= 0x20 && $0.value <= 0x7E }) else {
            return false
        }
        guard value.first != " ", value.last != " " else { return false }
        guard value.first != "-" else { return false }
        guard !value.contains("..") else { return false }
        let refused: Set<Character> = ["/", ":", "\"", "\\", "$", "`", ";", "|", "&", "<", ">"]
        return !value.contains(where: { refused.contains($0) })
    }
}
