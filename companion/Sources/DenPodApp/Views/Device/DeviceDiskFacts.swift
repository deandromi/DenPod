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

/// Whether `diskutil info -plist` reports `bsdDisk` as a whole disk.
///
/// Only a validated `disk<digits>` identifier (`^disk[0-9]+$`) is ever
/// probed; anything else (empty, a slice such as `disk7s2`, a path) answers
/// `false` immediately without running a process. The probe itself runs
/// off the main actor's caller: stdout is drained on a utility queue
/// behind a 10-second deadline and stderr goes to the null device, so a
/// wedged or chatty `diskutil` can neither deadlock on a full pipe nor
/// hold the caller forever — it is terminated, then `SIGKILL`ed.
internal func isWholeDiskLayout(for bsdDisk: String) -> Bool {
    guard !bsdDisk.isEmpty, bsdDisk.hasPrefix("disk") else { return false }
    let digits = bsdDisk.dropFirst(4)
    guard !digits.isEmpty,
          digits.allSatisfy({ $0 >= "0" && $0 <= "9" }) else { return false }

    let process = Process()
    process.executableURL = URL(fileURLWithPath: "/usr/sbin/diskutil")
    process.arguments = ["info", "-plist", "/dev/\(bsdDisk)"]
    let stdout = Pipe()
    process.standardOutput = stdout
    process.standardError = FileHandle.nullDevice

    do {
        try process.run()
    } catch {
        return false
    }

    final class DataBox: @unchecked Sendable { var data = Data() }
    let box = DataBox()
    let drained = DispatchSemaphore(value: 0)
    DispatchQueue.global(qos: .utility).async {
        box.data = stdout.fileHandleForReading.readDataToEndOfFile()
        drained.signal()
    }
    if drained.wait(timeout: .now() + 10) == .timedOut {
        process.terminate()
        if drained.wait(timeout: .now() + 1) == .timedOut {
            _ = kill(process.processIdentifier, SIGKILL)
            _ = drained.wait(timeout: .now() + 2)
        }
        return false
    }
    process.waitUntilExit()
    guard process.terminationStatus == 0,
          let plist = try? PropertyListSerialization.propertyList(
            from: box.data, options: [], format: nil) as? [String: Any] else {
        return false
    }
    if (plist["WholeDisk"] as? NSNumber)?.boolValue == true {
        return true
    }
    return (plist["DeviceIdentifier"] as? String) == bsdDisk
}
