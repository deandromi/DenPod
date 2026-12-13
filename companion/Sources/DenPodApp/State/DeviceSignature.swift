// DenPod companion app — how the window decides that a USB device and a
// mounted volume are a DenPod (§7.6).
//
// The companion used to answer this question with one string comparison: a
// volume under `/Volumes` called `iPod`, or one carrying a `.denpod` marker.
// A DenPod whose music volume a person formatted as `DENPOD`, `NO NAME` or
// `Untitled` was invisible, and so was a device that macOS had not mounted at
// all. The rules below are the evidence the window accepts instead, in one
// place so the USB side and the filesystem side cannot drift apart.
//
// Three kinds of evidence, strongest first:
//
//   * the USB identity — DenPod's own vendor/product pair (`0x1209:0x0001`,
//     `shared/services/storage/den_msc.c`) or a product name that says `iPod`
//     or `DenPod`;
//   * the volume's contents — `.denpod`, `denpod-index` (§15.5), or Apple's
//     `iPod_Control`;
//   * the volume's name — `iPod`, `DEANDRO'S IPOD`, `DENPOD`, and so on.
//
// A generic name (`NO NAME`, `Untitled`) is not evidence by itself; it becomes
// one when the USB bus confirms the volume's disk belongs to the device. This
// file is pure so the rules can be tested without a cable (§14.5's `tested`).

import Foundation

/// One USB device as the I/O Registry reports it, reduced to the facts the
/// companion uses. `bsdNames` are the `BSD Name` values of the device's media
/// children (`disk4`, `disk4s1`, …); an empty set means the device has no disk
/// node yet — which is exactly the "plugged in, not mounted" case §7.6 has to
/// be able to show.
struct USBIdentity: Equatable, Sendable {
    let vendorID: UInt16
    let productID: UInt16
    let vendorName: String?
    let productName: String?
    let serialNumber: String?
    let bsdNames: Set<String>

    init(vendorID: UInt16,
         productID: UInt16,
         vendorName: String? = nil,
         productName: String? = nil,
         serialNumber: String? = nil,
         bsdNames: Set<String> = []) {
        self.vendorID = vendorID
        self.productID = productID
        self.vendorName = vendorName
        self.productName = productName
        self.serialNumber = serialNumber
        self.bsdNames = bsdNames
    }
}

/// What one mounted volume says about itself, plus whether the USB bus already
/// tied its disk to a DenPod or iPod.
struct VolumeEvidence: Equatable, Sendable {
    let name: String
    let hasDenPodMarker: Bool
    let hasDenPodIndex: Bool
    let hasIPodControl: Bool
    let usbConfirmed: Bool

    init(name: String,
         hasDenPodMarker: Bool = false,
         hasDenPodIndex: Bool = false,
         hasIPodControl: Bool = false,
         usbConfirmed: Bool = false) {
        self.name = name
        self.hasDenPodMarker = hasDenPodMarker
        self.hasDenPodIndex = hasDenPodIndex
        self.hasIPodControl = hasIPodControl
        self.usbConfirmed = usbConfirmed
    }
}

enum DeviceSignature {

    // MARK: - the device's own identity

    /// `DEN_MSC_VENDOR_ID` / `DEN_MSC_PRODUCT_ID` in
    /// `shared/services/storage/den_msc.c`. The pair is the placeholder §15.12
    /// notes; the strings beside it are what a person sees in System
    /// Information.
    static let denPodVendorID: UInt16 = 0x1209
    static let denPodProductID: UInt16 = 0x0001

    /// Apple's vendor ID. It is shared by keyboards, trackpads and every iPod,
    /// so the product name has to carry the rest of the evidence.
    static let appleVendorID: UInt16 = 0x05AC

    /// Apple DFU/Recovery product IDs. In DFU a device reports none of the
    /// strings the sync-mode rules look for — no `iPod`, often not even a
    /// product name — so the PID itself is the evidence. `0x1227` is DFU,
    /// `0x1281` recovery mode — the two a person flashing a bootloader over
    /// DFU actually meets. The rest is Apple's full S5L8702 DFU + WTF range,
    /// matching Rockbox's `ipoddfu.c`; normal-mode Classic PIDs such as
    /// `0x1261` are deliberately not in this set.
    static let dfuProductIDs: Set<UInt16> = [
        0x1220, 0x1222, 0x1223, 0x1224, 0x1225, 0x1227,
        0x1231, 0x1232, 0x1233, 0x1234,
        0x1240, 0x1241, 0x1242, 0x1243, 0x1244, 0x1245, 0x1246, 0x1247,
        0x1248, 0x1249, 0x124A,
        0x1250, 0x1281,
    ]

    /// A DenPod, by the pair the firmware announces or by the name it sends.
    static func isDenPod(_ device: USBIdentity) -> Bool {
        if device.vendorID == denPodVendorID
            && device.productID == denPodProductID {
            return true
        }
        return mentions(device.vendorName, "denpod")
            || mentions(device.productName, "denpod")
    }

    /// An iPod in disk/sync mode. Apple's VID alone is not enough — the
    /// product string is the discriminator — and a product string that names
    /// an iPod is accepted from any vendor.
    static func isIPod(_ device: USBIdentity) -> Bool {
        mentions(device.productName, "ipod")
            || (device.vendorID == appleVendorID
                && mentions(device.vendorName, "ipod"))
    }

    /// An Apple DFU/Recovery device, recognised by PID even when the
    /// product string says nothing an iPod rule can match.
    static func isDFU(_ device: USBIdentity) -> Bool {
        guard device.vendorID == appleVendorID else { return false }
        if dfuProductIDs.contains(device.productID) { return true }
        return mentions(device.productName, "dfu")
    }

    static func isDevice(_ device: USBIdentity) -> Bool {
        isDenPod(device) || isIPod(device) || isDFU(device)
    }

    /// True when the USB device advertises `"DenPod Service"` (boot/recovery
    /// whole-disk read-only MSC mode).
    static func isServiceMode(_ device: USBIdentity) -> Bool {
        guard let productName = device.productName else { return false }
        let normalized = normalize(productName)
        if normalized.contains("denpodservice") {
            return true
        }
        return (device.vendorID == denPodVendorID
            && device.productID == denPodProductID
            && normalized.contains("service"))
    }

    // MARK: - the volume's evidence

    /// `DEANDRO'S IPOD`, `DENPOD`, `iPod nano` — a name that says what it is.
    /// `NO NAME` and `Untitled` deliberately do not: those are what a person
    /// gets when they format a volume and type nothing.
    static func nameLooksLikeDevice(_ name: String) -> Bool {
        let normalized = normalize(name)
        return normalized.contains("ipod") || normalized.contains("denpod")
    }

    static func volumeIsDevice(_ evidence: VolumeEvidence) -> Bool {
        evidence.usbConfirmed
            || evidence.hasDenPodMarker
            || evidence.hasDenPodIndex
            || evidence.hasIPodControl
            || nameLooksLikeDevice(evidence.name)
    }

    /// How much the evidence is worth, so a `.denpod` marker beats a volume
    /// that merely shares the device's name (§7.6: the file we wrote is
    /// stronger than a label a person may have reused).
    static func rank(_ evidence: VolumeEvidence) -> Int {
        var score = 0
        if evidence.usbConfirmed { score += 8 }
        if evidence.hasDenPodMarker { score += 4 }
        if evidence.hasDenPodIndex { score += 2 }
        if evidence.hasIPodControl { score += 2 }
        if nameLooksLikeDevice(evidence.name) { score += 1 }
        return score
    }

    // MARK: - text

    /// `disk7s2` → `disk7`. One spelling for a whole disk on both sides of the
    /// USB match, so a slice's `statfs` name and a device's media children
    /// compare equal.
    static func rootDisk(_ name: String) -> String {
        var root = name
        while let slice = root.range(of: #"s\d+$"#, options: .regularExpression) {
            root.removeSubrange(slice)
        }
        return root
    }

    /// Lowercase letters and digits only, so `DEANDRO'S IPOD` and
    /// `deandros ipod` are the same hint.
    private static func normalize(_ text: String) -> String {
        text.lowercased().filter { $0.isLetter || $0.isNumber }
    }

    private static func mentions(_ text: String?, _ word: String) -> Bool {
        guard let text else { return false }
        return normalize(text).contains(word)
    }
}
