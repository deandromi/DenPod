// DenPod companion app — the device as the window sees it (§7.6, §8.10).
//
// The window does not own the library; it watches a volume (§7.3). This file is
// the one place that turns a mounted volume into a `ConnectedDevice` and a
// `DeviceSnapshot`, so every screen reads the same facts rather than each one
// asking the filesystem its own question.
//
// Two shapes are deliberately small:
//
//   * `ConnectedDevice` is what the volume says about itself: its name, its
//     capacity, the two versions and the board, and the one failure code §8.5
//     records when something went wrong. The values live in `.denpod/device.json`
//     on the volume; a volume with no such file is still a device, and reports
//     version 0.0.0 and board 0 rather than pretending to know more.
//   * `DeviceSnapshot` is the companion's own model (§7.7): the audio files the
//     device already holds, each with its SHA-256 of the bytes on the device.
//
// The snapshot is read off the main actor. Hashing a library is disk work, and a
// window that freezes while it runs is the one thing a connected state must not
// be.

import Foundation
import Observation
import AppKit
import DenPodCompanion

/// A device the window can talk to.
public struct ConnectedDevice: Equatable, Sendable {
    /// The BSD disk name (`disk7`) when it can be read, otherwise the mount path.
    public let id: String

    /// What the volume calls itself, or the name the device reports.
    public let name: String

    /// The mount point, which is also the music volume's root (§7.7, §9.4).
    public let mountURL: URL

    /// The whole disk behind the volume, when `statfs` names one.
    public let bsdDisk: String?

    public let totalBytes: UInt64
    public let freeBytes: UInt64

    /// The firmware's version, from the device's own report (§15.6).
    public let version: DenPodVersion

    /// The bootloader's version, from the device's own report.
    public let bootloaderVersion: DenPodVersion

    /// §10.3's board, so an update for another board is refused before a flash.
    public let boardID: UInt32

    /// The short code §8.5 records when the device is in the room, if any.
    public let failureCode: String?

    public init(id: String, name: String, mountURL: URL, bsdDisk: String?,
                totalBytes: UInt64, freeBytes: UInt64,
                version: DenPodVersion, bootloaderVersion: DenPodVersion,
                boardID: UInt32, failureCode: String?) {
        self.id = id
        self.name = name
        self.mountURL = mountURL
        self.bsdDisk = bsdDisk
        self.totalBytes = totalBytes
        self.freeBytes = freeBytes
        self.version = version
        self.bootloaderVersion = bootloaderVersion
        self.boardID = boardID
        self.failureCode = failureCode
    }
}

/// Watches `/Volumes` for a DenPod and reads what is on it.
@Observable
@MainActor
public final class DeviceMonitor {

    /// The device the window is currently showing, or nil when none is mounted.
    public private(set) var connectedDevice: ConnectedDevice?

    /// True while a scan is reading the volume list.
    public private(set) var isScanning: Bool = false

    @ObservationIgnored private let notifications: NotificationBag
    @ObservationIgnored private var isMonitoring = false

    public init() {
        notifications = NotificationBag(center: NSWorkspace.shared.notificationCenter)
    }

    // MARK: - watching

    /// Observe the workspace's mount and unmount notifications, then scan once.
    ///
    /// Calling this twice does not register a second set of observers; the second
    /// call only refreshes the answer.
    public func startMonitoring() {
        guard !isMonitoring else {
            scanNow()
            return
        }
        isMonitoring = true

        let center = NSWorkspace.shared.notificationCenter
        let names: [Notification.Name] = [
            NSWorkspace.didMountNotification,
            NSWorkspace.didUnmountNotification,
            NSWorkspace.didRenameVolumeNotification,
        ]
        for name in names {
            let token = center.addObserver(forName: name, object: nil,
                                           queue: .main) { [weak self] _ in
                Task { @MainActor [weak self] in
                    self?.scanNow()
                }
            }
            notifications.add(token)
        }

        scanNow()
    }

    // MARK: - the volume scan

    /// Find the mounted DenPod, if there is one, and replace the connected value.
    public func scanNow() {
        guard !isScanning else { return }
        isScanning = true
        defer { isScanning = false }
        connectedDevice = DeviceScan.findConnectedDevice()
    }

    // MARK: - the snapshot

    /// Enumerate the volume's audio files and hash their bytes.
    ///
    /// This is `async` because it reads every file, and it is detached because the
    /// window must keep drawing while that happens. A file that cannot be read is
    /// left out rather than failing the snapshot: a single unreadable track must
    /// not make the rest of the device invisible (§7.7's patience applies before
    /// the sync as well as during it).
    public func readDeviceSnapshot(from device: ConnectedDevice)
        async -> DeviceSnapshot {
        await Task.detached(priority: .utility) {
            DeviceScan.snapshot(of: device)
        }.value
    }
}

// MARK: - the scan

/// The filesystem side of `DeviceMonitor`, outside the actor so hashing can run
/// on a background task without crossing the window's isolation.
private enum DeviceScan {

    static let markerName = ".denpod"
    static let unknownVersion = DenPodVersion(major: 0, minor: 0, patch: 0)

    /// The properties the pattern and kind guess use. `Unknown//Unsorted` is a
    /// device path, not this volume's, so a file with no recognisable folder is
    /// simply music.
    static let audioExtensions: Set<String> = [
        "flac", "alac", "m4a", "m4b", "mp4", "aac",
        "wav", "wave", "aif", "aiff", "aifc", "mp3",
        "ogg", "oga", "opus", "wma", "ape", "dsf", "dff",
    ]

    /// Directories the companion must never mistake for the music volume. Apple's
    /// `iPod_Control` is the firmware's own tree; the others are the filesystem's.
    static let ignoredTopLevel: Set<String> = [
        "ipod_control", "system", "library", "lost+found",
    ]

    // MARK: finding

    static func findConnectedDevice() -> ConnectedDevice? {
        let volumesRoot = URL(fileURLWithPath: "/Volumes", isDirectory: true)
        let keys: [URLResourceKey] = [
            .volumeNameKey, .volumeIsLocalKey,
            .volumeTotalCapacityKey, .volumeAvailableCapacityKey,
        ]
        let keySet = Set(keys)
        guard let volumes = try? FileManager.default.contentsOfDirectory(
            at: volumesRoot,
            includingPropertiesForKeys: keys,
            options: [.skipsHiddenFiles]) else {
            return nil
        }

        var marked: [URL] = []
        var named: [URL] = []
        for volume in volumes {
            guard let values = try? volume.resourceValues(forKeys: keySet),
                  values.volumeIsLocal != false else { continue }

            if hasMarker(at: volume) {
                marked.append(volume)
            }
            if volume.lastPathComponent.caseInsensitiveCompare("iPod") == .orderedSame {
                named.append(volume)
            }
        }

        // A marker is stronger evidence than a name: the person may have another
        // volume called iPod, and the device's own file is the thing we wrote.
        let candidates = marked + named.filter { !marked.contains($0) }
        guard let volume = candidates.first else { return nil }
        return device(at: volume)
    }

    static func hasMarker(at volume: URL) -> Bool {
        let marker = volume.appendingPathComponent(markerName, isDirectory: false)
        return FileManager.default.fileExists(atPath: marker.path)
    }

    static func device(at volume: URL) -> ConnectedDevice {
        let keys: [URLResourceKey] = [
            .volumeNameKey, .volumeTotalCapacityKey, .volumeAvailableCapacityKey,
        ]
        let values = try? volume.resourceValues(forKeys: Set(keys))

        let total = UInt64(max(0, values?.volumeTotalCapacity ?? 0))
        let free = UInt64(max(0, values?.volumeAvailableCapacity ?? 0))
        let volumeName = values?.volumeName ?? volume.lastPathComponent
        let disk = bsdDisk(for: volume)
        let facts = readFacts(from: volume)

        return ConnectedDevice(
            id: disk ?? volume.standardizedFileURL.path,
            name: facts?.name ?? volumeName,
            mountURL: volume.standardizedFileURL,
            bsdDisk: disk,
            totalBytes: total,
            freeBytes: free,
            version: version(from: facts?.version) ?? unknownVersion,
            bootloaderVersion: version(from: facts?.bootloaderVersion)
                ?? unknownVersion,
            boardID: facts?.boardID ?? 0,
            failureCode: facts?.failureCode)
    }

    /// The whole disk behind the mount, from `statfs`'s device path. A partition
    /// is named `disk7s2`; the device is `disk7`, which is what a person sees in
    /// Disk Utility and what the update path must be given.
    static func bsdDisk(for volume: URL) -> String? {
        var info = statfs()
        guard statfs(volume.path, &info) == 0 else { return nil }

        let capacity = MemoryLayout.size(ofValue: info.f_mntfromname)
        let devicePath = withUnsafePointer(to: &info.f_mntfromname) { pointer in
            pointer.withMemoryRebound(to: CChar.self, capacity: capacity) {
                String(cString: $0)
            }
        }
        guard devicePath.hasPrefix("/dev/") else { return nil }

        var name = String(devicePath.dropFirst("/dev/".count))
        while let slice = name.range(of: #"s\d+$"#, options: .regularExpression) {
            name.removeSubrange(slice)
        }
        return name.isEmpty ? nil : name
    }

    // MARK: what the device says about itself

    /// The `.denpod` file, or the record inside the `.denpod` directory. It is
    /// JSON because it is read by a person as well as by this file; a missing or
    /// malformed record leaves the device usable and its version unknown.
    private struct DeviceFacts {
        let name: String?
        let version: String?
        let bootloaderVersion: String?
        let boardID: UInt32?
        let failureCode: String?
    }

    private static func readFacts(from volume: URL) -> DeviceFacts? {
        let marker = volume.appendingPathComponent(markerName, isDirectory: false)
        let isDirectory = (try? marker.resourceValues(forKeys: [.isDirectoryKey]))?
            .isDirectory == true
        let candidates: [URL] = isDirectory
            ? [marker.appendingPathComponent("device.json"),
               marker.appendingPathComponent("state.json")]
            : [marker]

        for candidate in candidates {
            guard let data = try? Data(contentsOf: candidate),
                  let object = try? JSONSerialization.jsonObject(with: data),
                  let dictionary = object as? [String: Any] else { continue }

            return DeviceFacts(
                name: firstString(in: dictionary,
                                  keys: ["name", "deviceName", "device_name"]),
                version: firstString(in: dictionary,
                                     keys: ["version", "firmwareVersion",
                                            "firmware_version", "fw_version"]),
                bootloaderVersion: firstString(in: dictionary,
                                               keys: ["bootloaderVersion",
                                                      "bootloader_version",
                                                      "bl_version"]),
                boardID: firstNumber(in: dictionary,
                                     keys: ["boardID", "boardId", "board_id", "board"]),
                failureCode: firstString(in: dictionary,
                                         keys: ["failureCode", "failure_code",
                                                "failure"]))
        }
        return nil
    }

    static func firstString(in dictionary: [String: Any], keys: [String]) -> String? {
        for key in keys {
            if let value = dictionary[key] as? String, !value.isEmpty {
                return value
            }
        }
        return nil
    }

    static func firstNumber(in dictionary: [String: Any], keys: [String]) -> UInt32? {
        for key in keys {
            switch dictionary[key] {
            case let number as NSNumber:
                return number.uint32Value
            case let text as String:
                if let value = UInt32(text) { return value }
            default:
                continue
            }
        }
        return nil
    }

    /// §15.6's string, with or without the product name. The device writes its
    /// own report; a file that carries only `1.2.3` is still a version.
    static func version(from text: String?) -> DenPodVersion? {
        guard let text, !text.isEmpty else { return nil }
        let normalized = text.hasPrefix("DenPod ") ? text : "DenPod \(text)"
        return try? DenPodVersion.parse(normalized)
    }

    // MARK: the snapshot

    static func snapshot(of device: ConnectedDevice) -> DeviceSnapshot {
        // The enumerator reports real paths, and `/var` is a symlink to
        // `/private/var` on macOS. `realpath` rather than Foundation's
        // `resolvingSymlinksInPath()`: the latter leaves a firmlink-mounted path
        // alone, and then every relative path below is rejected by a prefix that
        // only looks different.
        let root = URL(fileURLWithPath: canonicalPath(device.mountURL.path),
                       isDirectory: true)
        let fileManager = FileManager.default
        let keys: [URLResourceKey] = [
            .isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey,
        ]
        let keySet = Set(keys)

        guard let enumerator = fileManager.enumerator(
            at: root,
            includingPropertiesForKeys: keys,
            options: [.skipsHiddenFiles, .skipsPackageDescendants]) else {
            return DeviceSnapshot(entries: [], freeBytes: device.freeBytes)
        }

        var entries: [DeviceEntry] = []
        while let url = enumerator.nextObject() as? URL {
            let path = relativePath(of: url, under: root)
            guard !path.isEmpty else { continue }

            let top = path.split(separator: "/", maxSplits: 1,
                                 omittingEmptySubsequences: true)
                .first.map(String.init)?.lowercased() ?? ""
            if ignoredTopLevel.contains(top) {
                enumerator.skipDescendants()
                continue
            }

            guard audioExtensions.contains(url.pathExtension.lowercased()) else {
                continue
            }
            guard let values = try? url.resourceValues(forKeys: keySet),
                  values.isRegularFile == true,
                  values.isSymbolicLink != true,
                  let size = values.fileSize, size > 0 else {
                continue
            }
            guard let hash = try? ContentHash.of(fileAt: url) else { continue }

            entries.append(DeviceEntry(sourceHash: hash,
                                       path: path,
                                       bytes: UInt64(size),
                                       kind: kind(of: path)))
        }

        entries.sort { $0.path < $1.path }
        return DeviceSnapshot(entries: entries,
                              freeBytes: liveFreeBytes(of: root,
                                                       fallback: device.freeBytes))
    }

    static func canonicalPath(_ path: String) -> String {
        var buffer = [CChar](repeating: 0, count: Int(PATH_MAX))
        let resolved = buffer.withUnsafeMutableBufferPointer { pointer in
            realpath(path, pointer.baseAddress)
        }
        guard resolved != nil else { return path }
        let end = buffer.firstIndex(of: 0) ?? buffer.count
        return String(decoding: buffer[..<end].map { UInt8(bitPattern: $0) },
                      as: UTF8.self)
    }

    static func relativePath(of url: URL, under root: URL) -> String {
        let prefix = root.path.hasSuffix("/") ? root.path : root.path + "/"
        guard url.path.hasPrefix(prefix) else { return "" }
        return String(url.path.dropFirst(prefix.count))
    }

    /// §7.6's kinds, from the folder the device uses (§9.4). Anything outside the
    /// four named folders is music: the device's other trees are ignored above.
    static func kind(of path: String) -> LibraryKind {
        let top = path.split(separator: "/", maxSplits: 1,
                             omittingEmptySubsequences: true)
            .first.map(String.init)?.lowercased() ?? ""
        switch top {
        case "podcasts": return .podcasts
        case "audiobooks": return .audiobooks
        case "games": return .games
        default: return .music
        }
    }

    static func liveFreeBytes(of root: URL, fallback: UInt64) -> UInt64 {
        let values = try? root.resourceValues(forKeys: [.volumeAvailableCapacityKey])
        guard let capacity = values?.volumeAvailableCapacity, capacity >= 0 else {
            return fallback
        }
        return UInt64(capacity)
    }
}

// MARK: - observers

/// Keeps the notification tokens and removes them when the monitor goes away.
/// Nothing in the window owns this type; it exists so `DeviceMonitor` can stay
/// free of a nonisolated `deinit` that touches main-actor state.
private final class NotificationBag: @unchecked Sendable {
    private let center: NotificationCenter
    private var tokens: [NSObjectProtocol] = []

    init(center: NotificationCenter) {
        self.center = center
    }

    func add(_ token: NSObjectProtocol) {
        tokens.append(token)
    }

    deinit {
        for token in tokens {
            center.removeObserver(token)
        }
    }
}
