// DenPod companion — may this whole disk take raw writes (§8.8, §9.6)?
//
// DenPod's USB sync mode (and Apple's Disk Mode) presents one shrouded,
// music-only LUN: the byte offset the Mac sees is not the physical disk's
// offset, so `prepare-new-device`'s partition table or `install-firmware`'s
// sector write aimed at that LUN corrupts the volume instead of reaching the
// boot or state partitions. Only an unshrouded whole physical disk may
// receive either: DenPod's Service Mode (`"DenPod Service"`, §12/§16.8), a
// direct SD-card reader, or the iFlash card itself.
//
// The decision is pure so it can be tested without hardware. The helper
// (`DenPodHelper`'s `ShroudedLUNGuard`, which cannot import this library)
// makes the same decision from the same facts before it runs either command;
// the UI refuses earlier, with the message below.

import Foundation

/// The facts the assessment is made from, gathered by the caller from
/// `DeviceMonitor` (USB) and `diskutil info -plist` (layout).
public struct RawDiskFacts: Equatable, Sendable {
    /// The USB product string of the device behind the disk, if the disk
    /// arrived over a DenPod/iPod USB identity at all. Nil for a card reader.
    public var usbProductName: String?
    public var usbVendorID: UInt16?
    public var usbProductID: UInt16?
    /// True when `diskutil` (or Service Mode) shows a whole physical disk
    /// with its own partition layout, rather than a single-slice LUN.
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

public enum RawDiskAssessment: Equatable, Sendable {
    /// A whole physical disk raw writes can reach: Service Mode, or a disk
    /// with no DenPod/iPod USB identity behind it (card reader, iFlash).
    case unshroudedWholeDisk
    /// A sync-mode LUN: writes would land at the wrong offsets.
    case shroudedSyncLUN
    /// The facts do not say. Callers that can only proceed on positive
    /// evidence (the UI) refuse; the helper refuses only on `.shroudedSyncLUN`.
    case unknown
}

public enum RawDiskSafety {

    public static let denPodVendorID: UInt16 = 0x1209
    public static let denPodProductID: UInt16 = 0x0001
    public static let appleVendorID: UInt16 = 0x05AC
    public static let appleDFUProductIDs: Set<UInt16> = [0x1220, 0x1222, 0x1223, 0x1224, 0x1225, 0x1227, 0x1231, 0x1232, 0x1233, 0x1234, 0x1240, 0x1241, 0x1242, 0x1243, 0x1244, 0x1245, 0x1246, 0x1247, 0x1248, 0x1249, 0x124A, 0x1250, 0x1281]

    /// The refusal a person sees. It names the way out, because "refused"
    /// alone leaves a cable plugged in and nothing to do.
    public static let shroudedLUNRefusalMessage =
        "This disk is the shrouded USB sync-mode LUN, not the physical disk: "
        + "partitioning or flashing it over this cable would corrupt the volume. "
        + "Hold Play+Centre while booting the DenPod to enter Service Mode "
        + "(“DenPod Service”), or remove the card and use a direct SD-card "
        + "reader, then try again."

    public static func assess(_ facts: RawDiskFacts) -> RawDiskAssessment {
        let product = normalize(facts.usbProductName)
        if product.contains("denpodservice") {
            return .unshroudedWholeDisk
        }

        // DenPod USB Sync Mode (0x1209:0x0001) stays unconditionally
        // blocked: its LUN is shrouded whatever `wholeDiskLayoutKnown` says.
        if (facts.usbVendorID == denPodVendorID
            && facts.usbProductID == denPodProductID)
            || product.contains("denpod") {
            return .shroudedSyncLUN
        }

        // DFU/Recovery has no disk at all; a raw write aimed here is never right.
        if facts.usbVendorID == appleVendorID
            && (product.contains("dfu")
                || (facts.usbProductID.map { appleDFUProductIDs.contains($0) } ?? false)) {
            return .shroudedSyncLUN
        }

        // Stock Apple iPod Classic 6G/7G Disk Mode: Apple exposes the
        // physical disk at LBA 0, so with `diskutil` confirming
        // `WholeDisk == true` it is safe; without that proof, refuse.
        if facts.usbVendorID == appleVendorID && facts.usbProductID == 0x1261
            && product.contains("ipod") {
            return facts.wholeDiskLayoutKnown ? .unshroudedWholeDisk : .shroudedSyncLUN
        }

        // Any other Apple iPod: the same shrouded LUN under Apple's VID.
        if facts.usbVendorID == appleVendorID && product.contains("ipod") {
            return .shroudedSyncLUN
        }

        return facts.wholeDiskLayoutKnown ? .unshroudedWholeDisk : .unknown
    }

    /// The sentence for a refusal, or nil when the facts do not refuse.
    /// `.unknown` refuses here: the UI may only offer a raw write on positive
    /// evidence that the disk is whole and unshrouded.
    public static func refusalMessage(for facts: RawDiskFacts) -> String? {
        switch assess(facts) {
        case .unshroudedWholeDisk:
            return nil
        case .shroudedSyncLUN:
            return shroudedLUNRefusalMessage
        case .unknown:
            return "This disk's layout could not be confirmed as a whole, "
                + "unshrouded physical disk, so no raw write will be aimed at it. "
                + "Hold Play+Centre while booting the DenPod to enter Service Mode "
                + "(“DenPod Service”), or use a direct SD-card reader, then try again."
        }
    }

    private static func normalize(_ text: String?) -> String {
        guard let text else { return "" }
        return text.lowercased().filter { $0.isLetter || $0.isNumber }
    }
}
