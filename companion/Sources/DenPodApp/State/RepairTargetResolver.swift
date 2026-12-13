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
//     Service Mode the `Apple_HFS` slice from `diskutil list -plist`
//     (falling back to any slice the device carries), in Sync Mode that
//     slice or the whole disk itself (the superfloppy spelling E-08
//     replay needs);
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

    public init(id: String, name: String, bsdDisk: String?, bsdSlice: String?,
                isMounted: Bool, failureCode: String? = nil) {
        self.id = id
        self.name = name
        self.bsdDisk = bsdDisk
        self.bsdSlice = bsdSlice
        self.isMounted = isMounted
        self.failureCode = failureCode
    }
}

public enum RepairTargetResolver {

    // MARK: - the plist

    /// The first `Apple_HFS`/`Apple_HFSX` slice of `wholeDisk` in a
    /// `diskutil list -plist` payload, or nil when the payload names none.
    ///
    /// The payload is the dictionary `diskutil list -plist /dev/diskN`
    /// prints: `AllDisksAndPartitions` holds the scheme entry and its
    /// partitions (nested a level for GPT), each with `Content` and
    /// `DeviceIdentifier`. A superfloppy lists its single HFS+ volume as
    /// the whole disk itself, which this returns as `diskN`.
    public static func findHFSSlice(inPlist data: Data, wholeDisk: String) -> String? {
        guard !data.isEmpty,
              let plist = try? PropertyListSerialization.propertyList(
                from: data, options: [], format: nil) as? [String: Any] else {
            return nil
        }
        let root = DeviceSignature.rootDisk(wholeDisk)

        func entries(in dictionary: [String: Any]) -> [[String: Any]] {
            var collected: [[String: Any]] = []
            guard let partitions = dictionary["AllDisksAndPartitions"]
                as? [[String: Any]] else { return collected }
            for partition in partitions {
                collected.append(partition)
                collected.append(contentsOf: entries(in: partition))
            }
            return collected
        }

        for entry in entries(in: plist) {
            guard let content = entry["Content"] as? String,
                  content == "Apple_HFS" || content == "Apple_HFSX",
                  let identifier = entry["DeviceIdentifier"] as? String,
                  DeviceSignature.rootDisk(identifier) == root else {
                continue
            }
            return identifier
        }
        return nil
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
            guard let disk, isWholeDiskIdentifier(disk),
                  !FirmwareDisks.isSystemDisk(disk) else { return nil }
            let resolvedSlice = slice ?? disk
            guard !FirmwareDisks.isSystemDisk(DeviceSignature.rootDisk(resolvedSlice)) else {
                return nil
            }
            return ResolvedRepairTarget(
                id: connected.id,
                name: connected.name,
                bsdDisk: disk,
                bsdSlice: resolvedSlice,
                isMounted: true,
                failureCode: connected.failureCode)
        }

        guard let attached, !attached.isDFU else { return nil }
        guard let root = attached.bsdDisks
            .map(DeviceSignature.rootDisk)
            .first(where: { isWholeDiskIdentifier($0) && !FirmwareDisks.isSystemDisk($0) })
        else { return nil }

        let hfsSlice = plistProvider(root).flatMap {
            findHFSSlice(inPlist: $0, wholeDisk: root)
        }
        let slice: String
        if attached.isServiceMode {
            // The MBR HFS+ slice the volume lives on; any slice the device
            // carries is the fallback, then the whole disk itself.
            slice = hfsSlice
                ?? attached.bsdDisks.first(where: { $0 != root && !$0.isEmpty })
                ?? root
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
            failureCode: nil)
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
