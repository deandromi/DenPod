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
        let isServiceMode = product.contains("denpodservice")
        if isServiceMode {
            return .unshroudedWholeDisk
        }

        let isDenPodUSB = (facts.usbVendorID == denPodVendorID
            && facts.usbProductID == denPodProductID)
            || product.contains("denpod")
        if isDenPodUSB {
            return .shroudedSyncLUN
        }

        // Apple Disk Mode: the same shrouded LUN under Apple's VID.
        if facts.usbVendorID == appleVendorID && product.contains("ipod") {
            return .shroudedSyncLUN
        }
        if facts.usbVendorID == appleVendorID && product.contains("dfu") {
            // DFU has no disk at all; a raw write aimed here is never right.
            return .shroudedSyncLUN
        }

        if facts.wholeDiskLayoutKnown {
            return .unshroudedWholeDisk
        }
        return .unknown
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
