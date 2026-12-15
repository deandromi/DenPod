// DenPod companion app — which disk and slice a repair must name.
//
// The repair page used to know only mounted devices: it read the slice from
// `statfs` behind the mount. A DenPod stopped at E-08 with a dirty journal
// is exactly the device macOS may refuse to mount, so the one volume that
// most needs journal replay was the one the repair could not target. This
// resolver closes that hole with pure, testable rules:
//
//   * a mounted device names its whole disk and its mounted slice (or
//     itself, for a superfloppy);
//   * an unmounted USB-attached device names its root whole disk — in
//     Service Mode only the `Apple_HFS` slice verified from
//     `diskutil list -plist` (never a blind fallback to the first non-whole
//     slice: on a partitioned Service Mode disk that is `diskNs1`, the
//     DENBOOT partition, and repairing it would target the bootloader),
//     in Sync Mode that slice or the whole disk itself (the superfloppy
//     spelling E-08 replay needs);
//   * a DFU device (no disk to repair) and the startup disk (`disk0`, in
//     every spelling) resolve to nothing.

import Foundation

/// One repair target: the whole disk to claim and the slice (or whole-disk
/// superfloppy) to verify and repair.
public struct ResolvedRepairTarget: Equatable, Sendable {
    public let id: String
    public let name: String
    public let bsdDisk: String?
    public let bsdSlice: String?
    public let isMounted: Bool
    public let failureCode: String?
    /// The USB serial of the attached device this target came from, when the
    /// bus reported one. Defaulted so existing callers keep compiling.
    public let usbSerial: String?

    public init(id: String, name: String, bsdDisk: String?, bsdSlice: String?,
                isMounted: Bool, failureCode: String? = nil,
                usbSerial: String? = nil) {
        self.id = id
        self.name = name
        self.bsdDisk = bsdDisk
        self.bsdSlice = bsdSlice
        self.isMounted = isMounted
        self.failureCode = failureCode
        self.usbSerial = usbSerial
    }
}

public enum RepairTargetResolver {

    // MARK: - the plist

    /// The first `Apple_HFS`/`Apple_HFSX` slice of `wholeDisk` in a
    /// `diskutil list -plist` payload, or nil when the payload names none.
    ///
    /// The payload is the dictionary `diskutil list -plist /dev/diskN`
    /// prints: `AllDisksAndPartitions` holds one entry per whole disk, and
    /// each such entry nests its partition entries inside a **`Partitions`**
    /// array (partition dicts may themselves carry nested dicts/arrays).
    /// A superfloppy lists its single HFS+ volume as the whole disk itself,
    /// which this returns as `diskN`.
    public static func findHFSSlice(inPlist data: Data, wholeDisk: String) -> String? {
        guard !data.isEmpty,
              let plist = try? PropertyListSerialization.propertyList(
                from: data, options: [], format: nil) else {
            return nil
        }
        let root = DeviceSignature.rootDisk(wholeDisk)

        /// Depth-first search of any plist value: a dictionary that is itself
        /// the wanted HFS entry answers first, then its `Partitions`, then
        /// its `AllDisksAndPartitions`, then any other array values in
        /// order, then any other dictionary values. Walking both named
        /// arrays (and, for robustness, everything else) is what finds the
        /// HFS slice of a partitioned disk, where the slice lives nested
        /// inside the whole disk's `Partitions` array rather than at the
        /// top level beside it.
        func search(_ value: Any) -> String? {
            if let dictionary = value as? [String: Any] {
                if let content = dictionary["Content"] as? String,
                   content == "Apple_HFS" || content == "Apple_HFSX",
                   let identifier = dictionary["DeviceIdentifier"] as? String,
                   DeviceSignature.rootDisk(identifier) == root {
                    return identifier
                }
                for key in ["Partitions", "AllDisksAndPartitions"] {
                    if let nested = dictionary[key] as? [Any] {
                        for element in nested {
                            if let found = search(element) { return found }
                        }
                    } else if let nested = dictionary[key] {
                        if let found = search(nested) { return found }
                    }
                }
                for (key, nested) in dictionary
                where key != "Partitions" && key != "AllDisksAndPartitions" {
                    if let found = search(nested) { return found }
                }
                return nil
            }
            if let array = value as? [Any] {
                for element in array {
                    if let found = search(element) { return found }
                }
            }
            return nil
        }

        return search(plist)
    }

    // MARK: - resolution

    /// Resolve the repair target from the monitor's two device facts.
    ///
    /// `mountedSliceProvider` answers the slice behind a mount point (the
    /// view's `statfs` read); `plistProvider` answers the
    /// `diskutil list -plist` bytes for a whole disk. Both are injected so
    /// the rules run in a test with no cable and no `diskutil`.
    public static func resolve(
        connected: ConnectedDevice?,
        attached: AttachedDevice?,
        mountedSliceProvider: (URL) -> String?,
        plistProvider: (String) -> Data?
    ) -> ResolvedRepairTarget? {
        if let connected {
            let slice = mountedSliceProvider(connected.mountURL)
            let disk = connected.bsdDisk
                ?? slice.map(DeviceSignature.rootDisk)
                ?? wholeDiskIdentifier(in: connected.id)
            // A mounted device with no whole disk from any of those — above
            // all `connected.bsdDisk == nil` behind a mount-path id — falls
            // through to the attached-device lookup below rather than
            // resolving to nothing: the USB side may still name the disk.
            if let disk, isWholeDiskIdentifier(disk),
               !FirmwareDisks.isSystemDisk(disk) {
                // The mount may have disappeared during the claim. A stale
                // path must never redirect repair to an unrelated volume.
                if let slice, DeviceSignature.rootDisk(slice) != disk { return nil }
                let resolvedSlice = slice ?? plistProvider(disk).flatMap {
                    findHFSSlice(inPlist: $0, wholeDisk: disk)
                } ?? disk
                if !FirmwareDisks.isSystemDisk(DeviceSignature.rootDisk(resolvedSlice)) {
                    return ResolvedRepairTarget(
                        id: connected.id,
                        name: connected.name,
                        bsdDisk: disk,
                        bsdSlice: resolvedSlice,
                        isMounted: true,
                        failureCode: connected.failureCode,
                        usbSerial: attached?.serial)
                }
            }
        }

        guard let attached, !attached.isDFU else { return nil }
        guard let root = attached.bsdDisks
            .map(DeviceSignature.rootDisk)
            .first(where: { isWholeDiskIdentifier($0) && !FirmwareDisks.isSystemDisk($0) })
        else { return nil }

        let hfsSlice = plistProvider(root).flatMap {
            findHFSSlice(inPlist: $0, wholeDisk: root)
        }
        let slice: String?
        if attached.isServiceMode {
            // Only the HFS+ slice the plist actually verified. Never fall
            // back to the first non-whole BSD slice: on a partitioned
            // Service Mode disk that is `diskNs1`, the DENBOOT partition,
            // and a repair aimed there targets the bootloader, not the
            // music volume. No verified HFS slice means no slice (nil) —
            // the caller must not write blindly into whatever is first.
            slice = hfsSlice
        } else {
            // Sync Mode: the HFS+ slice when the plist names one, else the
            // whole-disk superfloppy spelling (`diskN` itself).
            slice = hfsSlice ?? root
        }
        return ResolvedRepairTarget(
            id: "\(attached.name)/\(root)",
            name: attached.name,
            bsdDisk: root,
            bsdSlice: slice,
            isMounted: false,
            failureCode: nil,
            usbSerial: attached.serial)
    }

    // MARK: - identifiers

    /// `disk<digits>`, ASCII digits only — the same spelling the helper's
    /// allowlist accepts, stated here because the app cannot import it.
    static func isWholeDiskIdentifier(_ value: String) -> Bool {
        guard value.hasPrefix("disk") else { return false }
        let digits = value.dropFirst(4)
        return !digits.isEmpty && digits.allSatisfy { $0 >= "0" && $0 <= "9" }
    }

    /// The whole-disk identifier inside a connected device's id, when the id
    /// is one (`disk7`/`disk7s2`) rather than a mount path.
    static func wholeDiskIdentifier(in id: String) -> String? {
        let root = DeviceSignature.rootDisk(id)
        return isWholeDiskIdentifier(root) ? root : nil
    }
}
