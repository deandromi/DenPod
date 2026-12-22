// DenPod helper — refuse raw writes to a shrouded sync-mode LUN (§8.8, §9.6).
//
// DenPod's USB sync mode (and Apple's Disk Mode) presents one shrouded,
// music-only LUN whose byte offsets are not the physical disk's. Aiming
// `prepare-new-device`'s partition table or `install-firmware`'s sector
// write at that LUN corrupts the volume. The helper therefore inspects the
// target before either command runs — the USB identity above the BSD media
// (`ioreg`) and `diskutil info -plist` — and refuses, by name, when the
// disk is a sync LUN. The pure decision below mirrors `RawDiskSafety` in
// `DenPodCompanion` (the app's UI copy); this target imports no library, so
// the mirror is held to the same fixtures by the suite. Every raw write
// requires positive evidence of a whole, unshrouded disk; unknown layout
// refuses too.

import Darwin
import Foundation
import IOKit

/// The facts the shrouded-LUN decision is made from.
public struct ShroudedLUNFacts: Equatable, Sendable {
    public var usbProductName: String?
    public var usbVendorID: UInt16?
    public var usbProductID: UInt16?
    public var wholeDiskLayoutKnown: Bool

    public init(usbProductName: String? = nil,
                usbVendorID: UInt16? = nil,
                usbProductID: UInt16? = nil,
                wholeDiskLayoutKnown: Bool = false) {
        self.usbProductName = usbProductName
        self.usbVendorID = usbVendorID
        self.usbProductID = usbProductID
        self.wholeDiskLayoutKnown = wholeDiskLayoutKnown
    }
}

public enum ShroudedLUNDecision: Equatable, Sendable {
    case unshroudedWholeDisk
    case shroudedSyncLUN
    case unknown

    public static let appleDFUProductIDs: Set<UInt16> = [0x1220, 0x1222, 0x1223, 0x1224, 0x1225, 0x1227, 0x1231, 0x1232, 0x1233, 0x1234, 0x1240, 0x1241, 0x1242, 0x1243, 0x1244, 0x1245, 0x1246, 0x1247, 0x1248, 0x1249, 0x124A, 0x1250, 0x1281]

    public static func assess(_ facts: ShroudedLUNFacts) -> ShroudedLUNDecision {
        let product = normalize(facts.usbProductName)
        if product.contains("denpodservice") {
            return .unshroudedWholeDisk
        }
        // DenPod USB Sync Mode (0x1209:0x0001) stays unconditionally
        // blocked: its LUN is shrouded whatever `wholeDiskLayoutKnown` says.
        if (facts.usbVendorID == 0x1209 && facts.usbProductID == 0x0001)
            || product.contains("denpod") {
            return .shroudedSyncLUN
        }
        if facts.usbVendorID == 0x05AC
            && (product.contains("dfu")
                || (facts.usbProductID.map { appleDFUProductIDs.contains($0) } ?? false)) {
            return .shroudedSyncLUN
        }
        // Stock Apple iPod Classic 6G/7G Disk Mode: Apple exposes the
        // physical disk at LBA 0, so with `diskutil` confirming
        // `WholeDisk == true` it is safe; without that proof, refuse.
        if facts.usbVendorID == 0x05AC && facts.usbProductID == 0x1261
            && product.contains("ipod") {
            return facts.wholeDiskLayoutKnown ? .unshroudedWholeDisk : .unknown
        }
        if facts.usbVendorID == 0x05AC && product.contains("ipod") {
            return .shroudedSyncLUN
        }
        return facts.wholeDiskLayoutKnown ? .unshroudedWholeDisk : .unknown
    }

    private static func normalize(_ text: String?) -> String {
        guard let text else { return "" }
        return text.lowercased().filter { $0.isLetter || $0.isNumber }
    }
}

public enum ShroudedLUNGuard {

    public static let refusalMessage =
        "refusing raw write: /dev/disk is the shrouded USB sync-mode LUN, "
        + "not the physical disk — partitioning or flashing it over this cable "
        + "would corrupt the volume. Hold Play+Centre while booting the DenPod "
        + "to enter Service Mode (“DenPod Service”), or remove the card and use "
        + "a direct SD-card reader, then try again."

    public static let unknownRefusalMessage =
        "refusing raw write: /dev/disk's layout could not be confirmed as a "
        + "whole, unshrouded physical disk. Hold Play+Centre while booting "
        + "the DenPod to enter Service Mode (“DenPod Service”), or use a "
        + "direct SD-card reader, then try again."

    /// The pure fail-closed decision, injectable without registry or diskutil.
    /// Only `.unshroudedWholeDisk` returns nil.
    public static func refusal(for facts: ShroudedLUNFacts,
                               bsdDisk: String) -> String? {
        let message: String
        switch ShroudedLUNDecision.assess(facts) {
        case .unshroudedWholeDisk:
            return nil
        case .shroudedSyncLUN:
            message = refusalMessage
        case .unknown:
            message = unknownRefusalMessage
        }
        return message.replacingOccurrences(
            of: "/dev/disk", with: "/dev/\(bsdDisk)")
    }

    /// The production backstop, using live registry and diskutil facts.
    public static func refusal(forBSDDisk bsdDisk: String) -> String? {
        refusal(for: facts(forBSDDisk: bsdDisk), bsdDisk: bsdDisk)
    }

    /// USB identity from the registry ancestors of the BSD media, plus the
    /// whole-disk layout fact from `diskutil info -plist`.
    ///
    /// Vendor ID, product ID and product name are read coherently from the
    /// one USB device node — the first ancestor carrying `idVendor` or
    /// `idProduct` — never mixed across unrelated ancestors, which could
    /// stitch one device's vendor to another's product name.
    ///
    /// Ownership: the walk owns one retained reference in `current`. Each
    /// step releases that reference exactly once and clears `current`
    /// before deciding whether to continue, so a failed
    /// `IORegistryEntryGetParentEntry` can never release the same object
    /// again after the loop.
    public static func facts(forBSDDisk bsdDisk: String) -> ShroudedLUNFacts {
        var facts = ShroudedLUNFacts(wholeDiskLayoutKnown: diskutilShowsWholeDisk(bsdDisk))
        guard let media = findMedia(bsdDisk: bsdDisk) else { return facts }
        defer { IOObjectRelease(media) }

        var current: io_registry_entry_t? = media
        IOObjectRetain(media)
        var depth = 0
        while let entry = current, depth < 16 {
            let vendorID = uint16Property(entry, "idVendor")
            let productID = uint16Property(entry, "idProduct")
            if vendorID != nil || productID != nil {
                facts.usbVendorID = vendorID
                facts.usbProductID = productID
                facts.usbProductName = stringProperty(entry, "USB Product Name")
                    ?? stringProperty(entry, "kUSBProductString")
                break
            }
            var parent: io_registry_entry_t = 0
            let result = IORegistryEntryGetParentEntry(entry, kIOServicePlane, &parent)
            IOObjectRelease(entry)
            current = nil
            guard result == KERN_SUCCESS, parent != 0 else { break }
            current = parent
            depth += 1
        }
        if let entry = current {
            IOObjectRelease(entry)
        }
        return facts
    }

    private static func diskutilShowsWholeDisk(_ bsdDisk: String) -> Bool {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: PrivilegedCommand.diskutilPath)
        process.arguments = ["info", "-plist", "/dev/\(bsdDisk)"]
        let stdout = Pipe()
        process.standardOutput = stdout
        // stderr goes to the null device, never an undrained pipe: a
        // chatty `diskutil` writing more than a pipe buffer (64 KB) would
        // otherwise block on a full pipe while we block reading stdout —
        // the classic undrained-stderr deadlock.
        process.standardError = FileHandle.nullDevice
        do {
            try process.run()
        } catch {
            return false
        }
        // Drain stdout on a background queue and bound the whole probe at
        // 15 s: a wedged `diskutil` is terminated (then SIGKILLed) rather
        // than holding the guard — and every command behind it — forever.
        final class HelperDiskutilInfoBox: @unchecked Sendable { var data = Data() }
        let box = HelperDiskutilInfoBox()
        let drained = DispatchSemaphore(value: 0)
        DispatchQueue.global(qos: .utility).async {
            box.data = stdout.fileHandleForReading.readDataToEndOfFile()
            drained.signal()
        }
        if drained.wait(timeout: .now() + 15) == .timedOut {
            process.terminate()
            if drained.wait(timeout: .now() + 1) == .timedOut {
                _ = kill(process.processIdentifier, SIGKILL)
                _ = drained.wait(timeout: .now() + 2)
            }
            return false
        }
        process.waitUntilExit()
        let data = box.data
        guard process.terminationStatus == 0,
              let plist = try? PropertyListSerialization.propertyList(
                from: data, options: [], format: nil) as? [String: Any] else {
            return false
        }
        if let whole = plist["WholeDisk"] as? NSNumber, whole.boolValue {
            return true
        }
        return (plist["DeviceIdentifier"] as? String) == bsdDisk
    }

    private static func findMedia(bsdDisk: String) -> io_service_t? {
        guard let matching = IOBSDNameMatching(kIOMainPortDefault, 0, bsdDisk) else {
            return nil
        }
        let service = IOServiceGetMatchingService(kIOMainPortDefault, matching)
        return service != 0 ? service : nil
    }

    private static func uint16Property(_ entry: io_registry_entry_t, _ key: String) -> UInt16? {
        guard let cf = IORegistryEntryCreateCFProperty(
            entry, key as CFString, kCFAllocatorDefault, 0)?.takeRetainedValue() else {
            return nil
        }
        if let number = cf as? NSNumber { return number.uint16Value }
        if let data = cf as? Data, data.count >= 2 {
            return UInt16(data[0]) | (UInt16(data[1]) << 8)
        }
        return nil
    }

    private static func stringProperty(_ entry: io_registry_entry_t, _ key: String) -> String? {
        IORegistryEntryCreateCFProperty(entry, key as CFString, kCFAllocatorDefault, 0)?
            .takeRetainedValue() as? String
    }
}
