// DenPod companion — §7.8's update check, as data.
//
// §7.8 has three flows and one dangerous moment:
//
//   "**Firmware only.** The person plugs the device in; the app sees it, installs
//    the new image through the normal connected path, and sends the restart.
//
//    **Bootloader only.** The person puts the device into DFU. The app quits
//    Apple's device processes, scans for the DFU device, flashes the bootloader,
//    and stops there — no forced restart, no firmware change.
//
//    **Both.** The same DFU step for the bootloader; the device then starts by
//    itself, the new firmware sees the cable and switches to the connected state,
//    the app installs the firmware, and sends the restart.
//
//    **The dangerous moment in the joint flow** is the one between the flash and
//    the firmware install, when a new bootloader runs an old firmware."
//
// This file is the *release description* the decision needs: which bootloader,
// which firmware, which versions, which hashes. It is not the boot partition's
// record; `BootManifestRecord.swift` is. And that distinction is the honest answer
// to a real mismatch between §9.6 and the code:
//
//   * §9.6's manifest describes **one installed image in one slot**. It has no
//     bootloader entry, because the bootloader is not in our records at all
//     (§10.2) — it is in Apple's image slot, in Apple's format.
//   * It has **no product version**; its `format version` is the record format's.
//   * It has no bootloader SHA-256; the header's `apple_checksum` is the only
//     checksum about that image, and it is Apple's, not ours.
//
// §7.8's decision needs all three, so the update payload necessarily adds them.
// What it does **not** do is redefine the firmware record: the firmware entry uses
// the record's own field names and types, and `firmwareRecord(imageSector:)` hands
// back a `BootManifestRecord` that encodes to the exact block the boot lane reads.
// The payload is the companion's own fixed 512-byte block — magic `DENPUPDT`,
// format version, one CRC — never read by a device. A second *boot* format would
// be the mistake §3.1.2 forbids; a companion envelope around the boot lane's
// fields is not one.
//
// The layout, little-endian at fixed offsets:
//
//   offset  width  field
//   0       8      magic "DENPUPDT"
//   8       2      format version (1)
//   10      2      reserved (must be zero)
//   12      6      bootloader version — major, minor, patch (three u16)
//   18      6      firmware version — major, minor, patch (three u16)
//   24      4      board id
//   28      4      bootloader image length (the header's `apple_bytes`)
//   32      4      bootloader Apple checksum (the header's `apple_checksum`)
//   36      32     bootloader SHA-256
//   68      4      firmware load address
//   72      4      firmware image length
//   76      2      firmware key id
//   78      2      firmware slot (0 or 1)
//   80      32     firmware SHA-256
//   112     64     firmware ed25519 signature
//   176     332    zero
//   508     4      CRC-32C
//
// A release is **slot-specific**: the signature covers the slot field and
// `den_verify_slot` requires the manifest's `image_sector` to match the slot it
// was read from, so the same signed manifest cannot be written into either slot.
// One release therefore names the slot it can be installed into, and the app must
// ask for the variant for the slot it will write. §7.8 and §9.6 do not say how the
// feed carries both; that is recorded as an open question, not guessed at here.

import Foundation

/// The update check's release description: one bootloader, one firmware.
///
/// The only public way to obtain one is `decode(_:)`, which refuses every
/// malformed shape by name. There is an internal initialiser for the parser and
/// the suite, so a value outside the module cannot exist without having passed
/// those refusals.
public struct UpdateManifest: Equatable, Sendable {
    /// The bootloader release. Its fields follow the boot header's vocabulary
    /// where the records have one (`apple_bytes`, `apple_checksum`) and add the
    /// SHA-256 the records do not carry, because DFU flashing needs a digest.
    public struct BootloaderRelease: Equatable, Sendable {
        public let version: DenPodVersion
        public let imageLength: UInt32
        public let appleChecksum: UInt32
        public let imageSHA256: ContentHash

        init(version: DenPodVersion, imageLength: UInt32, appleChecksum: UInt32,
             imageSHA256: ContentHash) {
            self.version = version
            self.imageLength = imageLength
            self.appleChecksum = appleChecksum
            self.imageSHA256 = imageSHA256
        }
    }

    /// The firmware release, in the boot manifest record's own field names.
    public struct FirmwareRelease: Equatable, Sendable {
        public let version: DenPodVersion
        public let slot: BootSlot
        public let loadAddress: UInt32
        public let imageLength: UInt32
        public let keyID: UInt16
        public let imageSHA256: ContentHash
        public let signature: Ed25519Signature

        init(version: DenPodVersion, slot: BootSlot, loadAddress: UInt32,
             imageLength: UInt32, keyID: UInt16, imageSHA256: ContentHash,
             signature: Ed25519Signature) {
            self.version = version
            self.slot = slot
            self.loadAddress = loadAddress
            self.imageLength = imageLength
            self.keyID = keyID
            self.imageSHA256 = imageSHA256
            self.signature = signature
        }
    }

    public static let sectorBytes = 512
    public static let formatVersion: UInt16 = 1
    public static let magic = "DENPUPDT"

    /// Bytes per firmware slot, mirroring `DEN_IMAGE_MAX_BYTES` in
    /// `bootloader/den_records.h`. The records' format fixes it, so the update
    /// check can refuse an image no slot can hold before a byte is downloaded.
    public static let imageCapacity: UInt32 = 0x0080_0000

    public let boardID: UInt32
    /// Release builds use 0.0.0 to withhold an untested bootloader even
    /// when the manifest still records the build digest and length.
    public var offersBootloader: Bool {
        bootloader.version > DenPodVersion(major: 0, minor: 0, patch: 0)
            && bootloader.imageLength > 0
            && bootloader.imageSHA256.hex != String(repeating: "0", count: 64)
    }

    public let bootloader: BootloaderRelease
    public let firmware: FirmwareRelease

    init(boardID: UInt32, bootloader: BootloaderRelease, firmware: FirmwareRelease) {
        self.boardID = boardID
        self.bootloader = bootloader
        self.firmware = firmware
    }

    /// Fallback development manifest when no signed release file is present,
    /// matching the connected board and bootloader so only firmware is offered.
    public static func localDevelopment(boardID: UInt32,
                                        bootloaderVersion: DenPodVersion,
                                        firmwareVersion: DenPodVersion,
                                        firmwareSHA256: ContentHash,
                                        firmwareLength: UInt32) -> UpdateManifest {
        let zeroHash = ContentHash(String(repeating: "0", count: 64))!
        let zeroSig = Ed25519Signature([UInt8](repeating: 0, count: 64))!
        return UpdateManifest(
            boardID: boardID,
            bootloader: BootloaderRelease(
                version: bootloaderVersion,
                imageLength: 0,
                appleChecksum: 0,
                imageSHA256: zeroHash),
            firmware: FirmwareRelease(
                version: firmwareVersion,
                slot: .zero,
                loadAddress: 0x0800_0000,
                imageLength: firmwareLength,
                keyID: 0,
                imageSHA256: firmwareSHA256,
                signature: zeroSig))
    }

    // MARK: - reading

    /// Parse one update payload. Every refusal is named, and they are checked in
    /// the order a corrupted block should stop at: size, magic, format, reserved,
    /// checksum, then the fields that only make sense once the bytes are known to
    /// be this block.
    public static func decode(_ blob: [UInt8]) throws -> UpdateManifest {
        guard blob.count == sectorBytes else {
            throw UpdateManifestRefusal.size(actual: blob.count)
        }
        guard Array(blob[Layout.magic ..< Layout.magic + 8]) == Array(magic.utf8) else {
            throw UpdateManifestRefusal.magic
        }

        let version = RecordBytes.u16(blob, at: Layout.version)
        guard version == formatVersion else {
            throw UpdateManifestRefusal.formatVersion(found: version)
        }

        let reserved = RecordBytes.u16(blob, at: Layout.reserved)
        guard reserved == 0 else {
            throw UpdateManifestRefusal.reserved(found: reserved)
        }

        let stored = RecordBytes.u32(blob, at: Layout.crc)
        let computed = RecordCRC32C.checksumWithFieldZeroed(blob, fieldAt: Layout.crc)
        guard stored == computed else {
            throw UpdateManifestRefusal.checksum(stored: stored, computed: computed)
        }

        let bootloaderVersion = readVersion(blob, at: Layout.bootloaderVersion)
        let firmwareVersion = readVersion(blob, at: Layout.firmwareVersion)

        let bootloaderLength = RecordBytes.u32(blob, at: Layout.bootloaderLength)
        guard bootloaderLength > 0 else {
            throw UpdateManifestRefusal.imageLength(role: .bootloader, value: bootloaderLength)
        }

        let firmwareLength = RecordBytes.u32(blob, at: Layout.firmwareLength)
        guard firmwareLength > 0, firmwareLength <= imageCapacity else {
            throw UpdateManifestRefusal.imageLength(role: .firmware, value: firmwareLength)
        }

        let rawSlot = RecordBytes.u16(blob, at: Layout.firmwareSlot)
        guard let slot = BootSlot(rawValue: rawSlot) else {
            throw UpdateManifestRefusal.firmwareSlot(found: rawSlot)
        }

        let signatureBytes = Array(blob[Layout.firmwareSignature
                                        ..< Layout.firmwareSignature + Ed25519Signature.byteCount])
        guard let signature = Ed25519Signature(signatureBytes) else {
            throw UpdateManifestRefusal.signature
        }
        guard !signature.isAllZero else {
            // The boot record layer would accept this and the device would refuse
            // it at §10.3 step 7. The update check is the place that stops an
            // unsigned release before it is downloaded and flashed.
            throw UpdateManifestRefusal.unsigned
        }

        let bootloader = BootloaderRelease(
            version: bootloaderVersion,
            imageLength: bootloaderLength,
            appleChecksum: RecordBytes.u32(blob, at: Layout.bootloaderChecksum),
            imageSHA256: RecordBytes.hash(blob, at: Layout.bootloaderSHA256))

        let firmware = FirmwareRelease(
            version: firmwareVersion,
            slot: slot,
            loadAddress: RecordBytes.u32(blob, at: Layout.firmwareLoadAddress),
            imageLength: firmwareLength,
            keyID: RecordBytes.u16(blob, at: Layout.firmwareKeyID),
            imageSHA256: RecordBytes.hash(blob, at: Layout.firmwareSHA256),
            signature: signature)

        return UpdateManifest(boardID: RecordBytes.u32(blob, at: Layout.boardID),
                              bootloader: bootloader,
                              firmware: firmware)
    }

    // MARK: - writing

    /// The 512 bytes the companion's update check carries. This is the fixture's
    /// format as well as the app's: one encoder, so a fixture cannot drift from
    /// the parser.
    public func encoded() -> [UInt8] {
        var block = [UInt8](repeating: 0, count: Self.sectorBytes)
        RecordBytes.put(magic: Self.magic, into: &block, at: Layout.magic)
        RecordBytes.put(Self.formatVersion, into: &block, at: Layout.version)
        RecordBytes.put(UInt16(0), into: &block, at: Layout.reserved)

        Self.write(bootloader.version, into: &block, at: Layout.bootloaderVersion)
        Self.write(firmware.version, into: &block, at: Layout.firmwareVersion)

        RecordBytes.put(boardID, into: &block, at: Layout.boardID)
        RecordBytes.put(bootloader.imageLength, into: &block, at: Layout.bootloaderLength)
        RecordBytes.put(bootloader.appleChecksum, into: &block, at: Layout.bootloaderChecksum)
        Self.write(hash: bootloader.imageSHA256, into: &block, at: Layout.bootloaderSHA256)

        RecordBytes.put(firmware.loadAddress, into: &block, at: Layout.firmwareLoadAddress)
        RecordBytes.put(firmware.imageLength, into: &block, at: Layout.firmwareLength)
        RecordBytes.put(firmware.keyID, into: &block, at: Layout.firmwareKeyID)
        RecordBytes.put(firmware.slot.rawValue, into: &block, at: Layout.firmwareSlot)
        Self.write(hash: firmware.imageSHA256, into: &block, at: Layout.firmwareSHA256)
        block.replaceSubrange(Layout.firmwareSignature
                              ..< Layout.firmwareSignature + Ed25519Signature.byteCount,
                              with: firmware.signature.bytes)

        let crc = RecordCRC32C.checksumWithFieldZeroed(block, fieldAt: Layout.crc)
        RecordBytes.put(crc, into: &block, at: Layout.crc)
        return block
    }

    // MARK: - the boot lane's record

    /// The `den_manifest` block for the firmware entry, at the sector the install
    /// step will write it to.
    ///
    /// The caller supplies `imageSector` because it is a property of the slot on
    /// this disk (`den_slot_image_sector`), not of the release; the boot lane owns
    /// that arithmetic. **The release's signature covers this field**, and
    /// `den_verify_slot` refuses a manifest whose `image_sector` is not its slot's,
    /// so this must be the sector the release was signed for — the canonical
    /// sector for `firmware.slot`, not a caller's convenience. Everything else
    /// comes from the release, so the record the app writes is the one the update
    /// manifest described.
    public func firmwareRecord(imageSector: UInt64) -> BootManifestRecord {
        BootManifestRecord(slot: firmware.slot,
                           boardID: boardID,
                           loadAddress: firmware.loadAddress,
                           imageLength: firmware.imageLength,
                           imageSector: imageSector,
                           keyID: firmware.keyID,
                           imageSHA256: firmware.imageSHA256,
                           signature: firmware.signature)
    }

    // MARK: - lookups

    /// The digest the download step must see, for either image.
    public func imageSHA256(for role: UpdateImageRole) -> ContentHash {
        switch role {
        case .bootloader: return bootloader.imageSHA256
        case .firmware: return firmware.imageSHA256
        }
    }

    /// The byte length the download step must see, for either image.
    public func imageLength(for role: UpdateImageRole) -> UInt32 {
        switch role {
        case .bootloader: return bootloader.imageLength
        case .firmware: return firmware.imageLength
        }
    }

    // MARK: - field helpers

    private static func readVersion(_ block: [UInt8], at offset: Int) -> DenPodVersion {
        DenPodVersion(major: RecordBytes.u16(block, at: offset),
                      minor: RecordBytes.u16(block, at: offset + 2),
                      patch: RecordBytes.u16(block, at: offset + 4))
    }

    private static func write(_ version: DenPodVersion, into block: inout [UInt8],
                              at offset: Int) {
        RecordBytes.put(version.major, into: &block, at: offset)
        RecordBytes.put(version.minor, into: &block, at: offset + 2)
        RecordBytes.put(version.patch, into: &block, at: offset + 4)
    }

    private static func write(hash: ContentHash, into block: inout [UInt8], at offset: Int) {
        block.replaceSubrange(offset ..< offset + 32, with: Array(hex: hash.hex))
    }

    /// The fixed offsets. One place, so the encoder, the parser and the suite can
    /// be read against the table in this file's header.
    private enum Layout {
        static let magic = 0
        static let version = 8
        static let reserved = 10
        static let bootloaderVersion = 12
        static let firmwareVersion = 18
        static let boardID = 24
        static let bootloaderLength = 28
        static let bootloaderChecksum = 32
        static let bootloaderSHA256 = 36
        static let firmwareLoadAddress = 68
        static let firmwareLength = 72
        static let firmwareKeyID = 76
        static let firmwareSlot = 78
        static let firmwareSHA256 = 80
        static let firmwareSignature = 112
        static let crc = 508
    }
}

/// Which of the two images a download is for.
public enum UpdateImageRole: String, CaseIterable, Hashable, Sendable {
    case bootloader
    case firmware
}

/// Why an update payload is not one this companion can read.
public enum UpdateManifestRefusal: Error, Equatable, Sendable {
    /// Not 512 bytes.
    case size(actual: Int)

    /// The first eight bytes are not `DENPUPDT`.
    case magic

    /// The envelope's format version is not 1.
    case formatVersion(found: UInt16)

    /// The reserved field is not zero. A newer format would have used it, and a
    /// parser that ignored it would be reading a block it does not understand.
    case reserved(found: UInt16)

    /// The stored CRC is not the CRC of the block with its own field zeroed.
    case checksum(stored: UInt32, computed: UInt32)

    /// An image length is zero, or a firmware length is larger than a boot slot.
    /// §10.3 step 4 refuses both on the device; refusing them here means the app
    /// does not download an image the device cannot install.
    case imageLength(role: UpdateImageRole, value: UInt32)

    /// The firmware slot is not 0 or 1.
    case firmwareSlot(found: UInt16)

    /// The signature field did not yield 64 bytes. Unreachable with the fixed
    /// layout; named so a layout mistake is a refusal.
    case signature

    /// The signature is all zero: a release with no signature at all. The boot
    /// record layer accepts the bytes; the device refuses them at §10.3, so the
    /// update check refuses the release before a download.
    case unsigned
}
