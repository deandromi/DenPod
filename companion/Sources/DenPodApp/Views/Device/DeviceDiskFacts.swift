// DenPod companion — shared disk facts for Updates & Repair and the wizard.
//
// These free functions were formerly at the foot of UpdatesAndRepairView.swift.
// They are internal (not private) because InstallWizardView makes the same
// assessments: the mounted slice behind a volume, the USB identity behind a
// whole disk, and the two spellings (board, byte count) every screen prints.

import Darwin
import Foundation
import DenPodCompanion

/// The USB-attached device behind `disk`, when the attached device's media
/// children include it — the identity a shrouded-LUN assessment is made
/// from. Nil when no attached device claims the disk (a card reader).
func attachedDevice(forDisk disk: String?, in attached: AttachedDevice?) -> AttachedDevice? {
    guard let disk, let attached else { return nil }
    return attached.bsdDisks.map(DeviceSignature.rootDisk).contains(disk)
        ? attached : nil
}

/// `RawDiskFacts` for a whole-disk raw write to `disk`: the attached USB
/// identity behind it, if any, plus the caller's layout knowledge.
func rawDiskFacts(forDisk disk: String,
                  attached: AttachedDevice?,
                  wholeDiskLayoutKnown: Bool) -> RawDiskFacts {
    let match = attachedDevice(forDisk: disk, in: attached)
    return RawDiskFacts(usbProductName: match?.name,
                        usbVendorID: match?.vendorID,
                        usbProductID: match?.productID,
                        wholeDiskLayoutKnown: wholeDiskLayoutKnown)
}

/// The mounted slice (`disk7s2`), which is what `diskutil repairVolume` takes.
/// `ConnectedDevice.bsdDisk` is the whole disk (`disk7`), deliberately, because
/// the update and raw-image paths work on the whole device. The repair needs the
/// volume, so it asks `statfs` for the device path behind the mount.
func mountedSlice(for volume: URL) -> String? {
    var info = statfs()
    guard statfs(volume.path, &info) == 0 else { return nil }

    let capacity = MemoryLayout.size(ofValue: info.f_mntfromname)
    let devicePath = withUnsafePointer(to: &info.f_mntfromname) { pointer in
        pointer.withMemoryRebound(to: CChar.self, capacity: capacity) {
            String(cString: $0)
        }
    }
    guard devicePath.hasPrefix("/dev/") else { return nil }

    let slice = String(devicePath.dropFirst("/dev/".count))
    return slice.hasPrefix("disk") ? slice : nil
}

/// Shared spellings for the install wizard, not re-derived there.
func boardText(_ board: UInt32) -> String {
    String(format: "0x%08X", board)
}

func bytesText(_ bytes: UInt64) -> String {
    ByteCountFormatter.string(fromByteCount: Int64(clamping: bytes),
                              countStyle: .file)
}
