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

    /// True when the connected device enumerated as `"DenPod Service"`.
    public let isServiceMode: Bool

    public init(id: String, name: String, mountURL: URL, bsdDisk: String?,
                totalBytes: UInt64, freeBytes: UInt64,
                version: DenPodVersion, bootloaderVersion: DenPodVersion,
                boardID: UInt32, failureCode: String?,
                isServiceMode: Bool = false) {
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
        self.isServiceMode = isServiceMode
    }
}

/// A DenPod or iPod the Mac can see on the USB bus.
///
/// `connectedDevice` is only set once a volume is mounted. This value exists
/// for the other half of §7.6's connected state — the cable is in, macOS sees
/// the device, and there is no music volume to read yet — so the window can say
/// so instead of showing "No DenPod".
public struct AttachedDevice: Equatable, Sendable {
    /// The product name the device reports (`DenPod Classic`, `iPod`), or the
    /// vendor name when there is none.
    public let name: String

    public let vendorID: UInt16
    public let productID: UInt16

    /// The BSD disk names the device's media children carry (`disk4`,
    /// `disk4s1`, …). Empty when the device has no disk node yet.
    public let bsdDisks: [String]

    /// True when one of `bsdDisks` is the disk behind a mounted volume.
    public let isMounted: Bool

    /// True when the USB product string reports Service Mode (`DenPod Service`).
    public let isServiceMode: Bool

    /// True when the device is an Apple DFU/Recovery device
    /// (`DeviceSignature.isDFU`), which has no mounted volume by design.
    public let isDFU: Bool

    /// The USB serial number, when the device reports one. Carried through
    /// `Presence` so swapping one device for another on the same cable —
    /// or a BSD-node transition — is a change the window reacts to.
    public let serial: String?

    public init(name: String, vendorID: UInt16, productID: UInt16,
                bsdDisks: [String], isMounted: Bool,
                isServiceMode: Bool = false,
                isDFU: Bool = false,
                serial: String? = nil) {
        self.name = name
        self.vendorID = vendorID
        self.productID = productID
        self.bsdDisks = bsdDisks
        self.isMounted = isMounted
        self.isServiceMode = isServiceMode
        self.isDFU = isDFU
        self.serial = serial
    }
}

/// Watches `/Volumes` and the USB bus for a DenPod and reads what is on it.
@Observable
@MainActor
public final class DeviceMonitor {

    /// The device the window is currently showing, or nil when none is mounted.
    public private(set) var connectedDevice: ConnectedDevice?

    /// A DenPod or iPod the USB bus can see, whether or not it is mounted.
    public private(set) var attachedDevice: AttachedDevice?

    /// True while a scan is reading the volume list.
    public private(set) var isScanning: Bool = false

    /// Called on the main actor when a device appears, disappears or is
    /// replaced. The store uses it to read the new volume at once instead of
    /// waiting for a person to press Refresh (§7.6).
    @ObservationIgnored public var onDeviceChange: (@MainActor () -> Void)?

    @ObservationIgnored private let notifications: NotificationBag
    @ObservationIgnored private var isMonitoring = false
    @ObservationIgnored private var pollTimer: Timer?
    @ObservationIgnored private var usesMockDevices = false
    @ObservationIgnored private var backgroundScanInFlight = false
    @ObservationIgnored private var backgroundScanRescheduled = false

    /// A snapshot to answer instead of walking the volume, set only by the suite.
    ///
    /// The connected device's free space is normally read from the mounted
    /// volume, which on the machine running the tests is the boot disk with
    /// gigabytes to spare. A test that needs a nearly full DenPod cannot produce
    /// one, so it describes the device instead. nil in the app, where the volume
    /// is the answer.
    @ObservationIgnored private var snapshotForTesting: DeviceSnapshot?

    /// Test hook: hold `readDeviceSnapshot` open this long before answering
    /// with `snapshotForTesting`, so a test can edit settings *during* a
    /// read deterministically instead of racing the detached read.
    @ObservationIgnored public var snapshotDelayForTesting: TimeInterval = 0

    public init() {
        notifications = NotificationBag(center: NSWorkspace.shared.notificationCenter)
    }

    /// Test hook: answer `readDeviceSnapshot` with this, or resume reading the
    /// volume when it is nil.
    public func setSnapshotForTesting(_ snapshot: DeviceSnapshot?) {
        snapshotForTesting = snapshot
    }

    // MARK: - watching

    /// Observe the workspace's mount and unmount notifications, then scan once.
    ///
    /// Calling this twice does not register a second set of observers; the second
    /// call only refreshes the answer.
    public func startMonitoring() {
        guard !isMonitoring else {
            scanInBackground()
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
                    self?.scanInBackground()
                }
            }
            notifications.add(token)
        }

        startPolling()
        scanInBackground()
    }

    /// A USB device that is present but not mounted posts no workspace
    /// notification, so the monitor also asks the registry on a slow cycle.
    /// The read is cheap, and a scan that finds the same device changes
    /// nothing (and calls nothing).
    private func startPolling() {
        guard !usesMockDevices, pollTimer == nil else { return }
        let timer = Timer(timeInterval: 3.0, repeats: true) { [weak self] timer in
            guard let self else {
                timer.invalidate()
                return
            }
            Task { @MainActor in
                self.scanInBackground()
            }
        }
        RunLoop.main.add(timer, forMode: .common)
        pollTimer = timer
    }

    // MARK: - the volume scan

    /// What the window cares about changing: the mounted device's identity, and
    /// whether a device is on the bus at all. A device that enumerates without
    /// mounting changes this even though `connectedDevice` stays nil, which is
    /// what lets the window say "connected, not mounted" without a refresh.
    struct Presence: Equatable {
        let connectedID: String?
        let attachedVendorID: UInt16?
        let attachedProductID: UInt16?
        let attachedIsMounted: Bool
        let attachedIsServiceMode: Bool
        let attachedIsDFU: Bool
        let attachedSerial: String?
        let attachedBSDDisks: [String]
    }

    func presence() -> Presence {
        Presence(connectedID: connectedDevice?.id,
                 attachedVendorID: attachedDevice?.vendorID,
                 attachedProductID: attachedDevice?.productID,
                 attachedIsMounted: attachedDevice?.isMounted ?? false,
                 attachedIsServiceMode: attachedDevice?.isServiceMode ?? false,
                 attachedIsDFU: attachedDevice?.isDFU ?? false,
                 attachedSerial: attachedDevice?.serial,
                 attachedBSDDisks: attachedDevice?.bsdDisks.sorted() ?? [])
    }

    /// Test hook allowing unit tests to inject a simulated mounted volume or USB identity.
    public func setDevicesForTesting(connected: ConnectedDevice?, attached: AttachedDevice?) {
        usesMockDevices = true
        let previous = presence()
        connectedDevice = connected
        attachedDevice = attached
        if previous != presence() {
            onDeviceChange?()
        }
    }

    /// Find the mounted DenPod, if there is one, and replace the connected value.
    public func scanNow() {
        guard !isScanning, !usesMockDevices else { return }
        isScanning = true
        let previous = presence()
        let result = DeviceScan.discover()
        connectedDevice = result.connected
        attachedDevice = result.attached
        isScanning = false

        if previous != presence() {
            onDeviceChange?()
        }
    }

    /// The same scan off the main actor, for the poll timer and mount events.
    ///
    /// `DeviceScan.discover()` reads the filesystem and the USB registry
    /// synchronously, so running it on the main actor froze the window on
    /// every 3-second poll and every mount notification. Here it runs in a
    /// detached utility task; only publishing the result is back on the main
    /// actor. A call that arrives while a scan is already in flight does not
    /// start a second one — it marks the current scan to run once more.
    public func scanInBackground() {
        guard !backgroundScanInFlight, !usesMockDevices else {
            backgroundScanRescheduled = true
            return
        }
        backgroundScanInFlight = true
        backgroundScanRescheduled = false

        Task.detached(priority: .utility) { [weak self] in
            let result = DeviceScan.discover()
            await MainActor.run { [weak self] in
                guard let self else { return }
                let previous = presence()
                connectedDevice = result.connected
                attachedDevice = result.attached
                let changed = previous != presence()
                if changed {
                    onDeviceChange?()
                }
                backgroundScanInFlight = false
                if backgroundScanRescheduled {
                    backgroundScanRescheduled = false
                    scanInBackground()
                }
            }
        }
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
        if let snapshotForTesting {
            if snapshotDelayForTesting > 0 {
                try? await Task.sleep(nanoseconds: UInt64(
                    snapshotDelayForTesting * 1_000_000_000))
            }
            return snapshotForTesting
        }
        return await Task.detached(priority: .utility) {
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

    /// One mounted volume under `/Volumes`, with the few facts the scan needs.
    private struct MountedVolume {
        let url: URL
        let name: String
        let bsdDisk: String?
        let isLocal: Bool
    }

    /// The two answers §7.6 needs: the mounted device to read, and whether the
    /// USB bus can see a device even when nothing is mounted.
    static func discover() -> (connected: ConnectedDevice?,
                               attached: AttachedDevice?) {
        let volumes = mountedVolumes()
        let usbDevices = DeviceDiscovery.attachedDevices()
            .filter(DeviceSignature.isDevice)
        let usbRoots = Set(usbDevices.flatMap { $0.bsdNames.map(DeviceSignature.rootDisk) })

        var best: (volume: MountedVolume, rank: Int)?
        for volume in volumes {
            let usbConfirmed = volume.bsdDisk.map(usbRoots.contains) ?? false

            // A network volume that happens to be called `iPod` is not the
            // device on the cable; a USB-confirmed volume is local by proof.
            // The check comes before the directory read because a network
            // volume's root can block.
            if !volume.isLocal && !usbConfirmed { continue }

            let topLevel = topLevelNames(of: volume.url)
            let evidence = VolumeEvidence(
                name: volume.name,
                hasDenPodMarker: topLevel.contains(markerName),
                hasDenPodIndex: topLevel.contains("denpod-index"),
                hasIPodControl: topLevel.contains("ipod_control"),
                usbConfirmed: usbConfirmed)

            guard DeviceSignature.volumeIsDevice(evidence) else { continue }

            let rank = DeviceSignature.rank(evidence)
            if best == nil || rank > best!.rank {
                best = (volume, rank)
            }
        }

        let connected = best.map { choice in
            let matchingUSB = usbIdentity(for: choice.volume, in: usbDevices)
            let isService = matchingUSB.map(DeviceSignature.isServiceMode) ?? false
            return device(at: choice.volume.url,
                          fallbackName: matchingUSB?.productName,
                          isServiceMode: isService)
        }

        let attachedDevices = usbDevices.map { usb -> AttachedDevice in
            let mounted = volumes.contains { volume in
                guard let disk = volume.bsdDisk else { return false }
                return usb.bsdNames.map(DeviceSignature.rootDisk).contains(disk)
            }
            return AttachedDevice(
                name: usb.productName ?? usb.vendorName ?? "DenPod",
                vendorID: usb.vendorID,
                productID: usb.productID,
                bsdDisks: usb.bsdNames.sorted(),
                isMounted: mounted,
                isServiceMode: DeviceSignature.isServiceMode(usb),
                isDFU: DeviceSignature.isDFU(usb),
                serial: usb.serialNumber)
        }
        let attached = attachedDevices.first(where: \.isMounted)
            ?? attachedDevices.first

        return (connected, attached)
    }

    /// Every mounted volume on the machine, not only the ones macOS chose to
    /// show under `/Volumes`.
    ///
    /// `getmntinfo` sees a volume mounted with `nobrowse`, or mounted somewhere
    /// other than `/Volumes`, which is exactly the case a person hits when
    /// macOS refuses to mount a device normally. Only real disk volumes
    /// (`/dev/diskN…`) are kept.
    private static func mountedVolumes() -> [MountedVolume] {
        var table: UnsafeMutablePointer<statfs>?
        let count = getmntinfo(&table, MNT_NOWAIT)
        guard count > 0, let table else { return volumesUnderVolumes() }

        var result: [MountedVolume] = []
        for index in 0..<Int(count) {
            var entry = table[index]
            let source = cString(&entry.f_mntfromname)
            guard source.hasPrefix("/dev/disk") else { continue }

            let mountPath = cString(&entry.f_mntonname)
            guard !mountPath.isEmpty else { continue }

            let url = URL(fileURLWithPath: mountPath, isDirectory: true)
            let name = (try? url.resourceValues(forKeys: [.volumeNameKey]))?
                .volumeName ?? url.lastPathComponent
            result.append(MountedVolume(
                url: url,
                name: name,
                bsdDisk: DeviceSignature.rootDisk(
                    String(source.dropFirst("/dev/".count))),
                isLocal: entry.f_flags & UInt32(MNT_LOCAL) != 0))
        }
        return result
    }

    /// The `/Volumes` listing, for the unlikely case `getmntinfo` fails.
    ///
    /// Hidden entries are not skipped: a volume label is the person's, and a
    /// leading dot is still a mounted disk. Entries that are not volumes (the
    /// `.DS_Store` kind) are dropped by the resource values instead.
    private static func volumesUnderVolumes() -> [MountedVolume] {
        let volumesRoot = URL(fileURLWithPath: "/Volumes", isDirectory: true)
        let keys: Set<URLResourceKey> = [
            .volumeNameKey, .volumeIsLocalKey,
            .volumeTotalCapacityKey, .volumeAvailableCapacityKey,
        ]
        guard let entries = try? FileManager.default.contentsOfDirectory(
            at: volumesRoot,
            includingPropertiesForKeys: Array(keys),
            options: []) else {
            return []
        }

        return entries.compactMap { url in
            guard let values = try? url.resourceValues(forKeys: keys),
                  values.volumeName != nil
                    || values.volumeTotalCapacity != nil else {
                return nil
            }
            return MountedVolume(
                url: url,
                name: values.volumeName ?? url.lastPathComponent,
                bsdDisk: bsdDisk(for: url),
                isLocal: values.volumeIsLocal != false)
        }
    }

    /// A fixed C string field (`f_mntfromname`, `f_mntonname`) as a `String`.
    private static func cString<T>(_ value: inout T) -> String {
        withUnsafePointer(to: &value) { pointer in
            pointer.withMemoryRebound(to: CChar.self,
                                      capacity: MemoryLayout<T>.size) {
                String(cString: $0)
            }
        }
    }

    /// The top-level names of a volume, lowercased, so `.denpod`,
    /// `denpod-index` and `iPod_Control` are found on a case-sensitive
    /// filesystem as well as HFS+'s default case-insensitive one.
    private static func topLevelNames(of volume: URL) -> Set<String> {
        guard let names = try? FileManager.default
            .contentsOfDirectory(atPath: volume.path) else { return [] }
        return Set(names.map { $0.lowercased() })
    }

    private static func usbIdentity(for volume: MountedVolume,
                                    in devices: [USBIdentity]) -> USBIdentity? {
        guard let disk = volume.bsdDisk else { return nil }
        return devices.first { $0.bsdNames.map(DeviceSignature.rootDisk).contains(disk) }
    }

    static func device(at volume: URL,
                       fallbackName: String? = nil,
                       isServiceMode: Bool = false) -> ConnectedDevice {
        let keys: [URLResourceKey] = [
            .volumeNameKey, .volumeTotalCapacityKey, .volumeAvailableCapacityKey,
        ]
        let values = try? volume.resourceValues(forKeys: Set(keys))

        let total = UInt64(max(0, values?.volumeTotalCapacity ?? 0))
        let free = UInt64(max(0, values?.volumeAvailableCapacity ?? 0))
        let volumeName = values?.volumeName ?? volume.lastPathComponent
        let disk = bsdDisk(for: volume)
        let facts = readFacts(from: volume)
        let resolvedName = facts?.name ?? fallbackName ?? volumeName
        let serviceFlag = isServiceMode || (fallbackName.map {
            $0.localizedCaseInsensitiveContains("DenPod Service")
        } ?? false)

        return ConnectedDevice(
            id: disk ?? volume.standardizedFileURL.path,
            name: resolvedName,
            mountURL: volume.standardizedFileURL,
            bsdDisk: disk,
            totalBytes: total,
            freeBytes: free,
            version: version(from: facts?.version) ?? unknownVersion,
            bootloaderVersion: version(from: facts?.bootloaderVersion)
                ?? unknownVersion,
            boardID: facts?.boardID ?? 0,
            failureCode: facts?.failureCode,
            isServiceMode: serviceFlag)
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

        let name = DeviceSignature.rootDisk(String(devicePath.dropFirst("/dev/".count)))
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
        // The walk reports real paths, and `/var` is a symlink to
        // `/private/var` on macOS. `realpath` rather than Foundation's
        // `resolvingSymlinksInPath()`: the latter leaves a firmlink-mounted path
        // alone, and then every relative path below is rejected by a prefix that
        // only looks different.
        let root = URL(fileURLWithPath: canonicalPath(device.mountURL.path),
                       isDirectory: true)
        let fileManager = FileManager.default
        let keys: [URLResourceKey] = [
            .isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey,
            .isDirectoryKey,
        ]
        let keySet = Set(keys)

        // The walk is recursive `contentsOfDirectory` calls rather than a
        // single enumerator, so a directory that cannot be listed is a
        // caught error with a name: it marks the read unclean instead of
        // silently looking like an empty part of the volume. An empty
        // entry list from a failed read must not look like an empty device.
        var readWasClean = true
        var entries: [DeviceEntry] = []
        var lyricsEntries: [LyricsDeviceEntry] = []
        let indexedTracks = (try? DenPodIndexWriter.readTracks(
            at: root.appendingPathComponent(DenPodIndexWriter.fileName))) ?? []
        let indexByPath = Dictionary(
            indexedTracks.map { ($0.path, $0) },
            uniquingKeysWith: { first, _ in first })

        func processFile(_ url: URL, path: String) {
            if Task.isCancelled {
                // A cancelled walk answers a partial picture; it must not
                // wear the clean flag, or its entries could be published as
                // the whole volume (CC3).
                readWasClean = false
                return
            }
            // A `.lrc` beside a track is the device's lyrics sidecar (§4.4):
            // read it into the snapshot's own list, so the next plan can
            // recognise the copy it wrote instead of sending it again. It is
            // not an audio entry and never becomes one.
            let isLyrics = url.pathExtension.lowercased() == "lrc"
            guard isLyrics
                    || audioExtensions.contains(url.pathExtension.lowercased())
            else { return }
            guard let values = try? url.resourceValues(forKeys: keySet),
                  values.isRegularFile == true,
                  values.isSymbolicLink != true,
                  let size = values.fileSize, size > 0 else {
                // An audio/lyrics file the walk found but could not read:
                // the snapshot is missing a track, so it was not clean.
                readWasClean = false
                return
            }
            guard let hash = try? ContentHash.of(fileAt: url) else {
                readWasClean = false
                return
            }
            if isLyrics {
                lyricsEntries.append(LyricsDeviceEntry(
                    sourceHash: hash, path: path, bytes: UInt64(size),
                    kind: kind(of: path)))
            } else {
                let indexed = indexByPath[path]
                entries.append(DeviceEntry(sourceHash: hash,
                                           path: path,
                                           bytes: UInt64(size),
                                           kind: kind(of: path),
                                           format: indexed?.format,
                                           bitrateKilobits: indexed.map(\.bitrateKilobits)))
            }
        }

        func walk(_ dir: URL, topLevel: Bool) {
            if Task.isCancelled {
                readWasClean = false
                return
            }
            let items: [URL]
            do {
                items = try fileManager.contentsOfDirectory(
                    at: dir,
                    includingPropertiesForKeys: keys,
                    options: [.skipsHiddenFiles, .skipsPackageDescendants])
            } catch {
                readWasClean = false
                return
            }
            for url in items {
                if Task.isCancelled {
                    readWasClean = false
                    return
                }
                let path = relativePath(of: url, under: root)
                guard !path.isEmpty else { continue }
                if topLevel {
                    let top = path.split(separator: "/", maxSplits: 1,
                                         omittingEmptySubsequences: true)
                        .first.map(String.init)?.lowercased() ?? ""
                    if ignoredTopLevel.contains(top) { continue }
                }
                let values = try? url.resourceValues(forKeys: keySet)
                if values?.isDirectory == true,
                   values?.isSymbolicLink != true {
                    walk(url, topLevel: false)
                    continue
                }
                processFile(url, path: path)
            }
        }
        walk(root, topLevel: true)

        entries.sort { $0.path < $1.path }
        lyricsEntries.sort { $0.path < $1.path }
        return DeviceSnapshot(entries: entries,
                              freeBytes: liveFreeBytes(of: root,
                                                        fallback: device.freeBytes),
                              lyricsEntries: lyricsEntries,
                              readWasClean: readWasClean)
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
