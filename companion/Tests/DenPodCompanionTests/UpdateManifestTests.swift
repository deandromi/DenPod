// DenPod companion tests — the update payload and its bridge to the boot record.
//
// The payload is the companion's own 512-byte block (see UpdateManifest.swift for
// why the boot records cannot carry it): two releases, two version triples, two
// hashes, one CRC. The cases here are the layout, the round trip, every named
// malformation, and the one place the two formats meet — `firmwareRecord`, which
// must produce a `DENPMANI` block the boot lane's own decoder accepts.

import XCTest
@testable import DenPodCompanion

final class UpdateManifestTests: XCTestCase {

    // MARK: - the bytes

    func testThePayloadIsTheCompanionsOwnFiveHundredTwelveByteBlock() {
        let manifest = UpdateFixtures.manifest(
            board: 0x0102_0304,
            bootloaderVersion: DenPodVersion(major: 1, minor: 2, patch: 3),
            bootloaderLength: 0x1122_3344,
            bootloaderChecksum: 0x5566_7788,
            firmwareVersion: DenPodVersion(major: 4, minor: 5, patch: 6),
            firmwareSlot: .one,
            loadAddress: 0x0102_0304,
            firmwareLength: 0x5566_7788,
            keyID: 0xAABB)
        let block = manifest.encoded()

        XCTAssertEqual(block.count, 512)
        XCTAssertEqual(Array(block[0 ..< 8]), Array("DENPUPDT".utf8))
        XCTAssertEqual(Array(block[8 ..< 10]), [0x01, 0x00])          // format version 1
        XCTAssertEqual(Array(block[10 ..< 12]), [0x00, 0x00])         // reserved

        // Three little-endian u16 per version.
        XCTAssertEqual(Array(block[12 ..< 18]), [0x01, 0x00, 0x02, 0x00, 0x03, 0x00])
        XCTAssertEqual(Array(block[18 ..< 24]), [0x04, 0x00, 0x05, 0x00, 0x06, 0x00])

        XCTAssertEqual(Array(block[24 ..< 28]), [0x04, 0x03, 0x02, 0x01])   // board
        XCTAssertEqual(Array(block[28 ..< 32]), [0x44, 0x33, 0x22, 0x11])   // bootloader length
        XCTAssertEqual(Array(block[32 ..< 36]), [0x88, 0x77, 0x66, 0x55])   // Apple checksum
        XCTAssertEqual(block[36], 0x00)                                     // bootloader SHA-256
        XCTAssertEqual(block[67], 0x01)

        XCTAssertEqual(Array(block[68 ..< 72]), [0x04, 0x03, 0x02, 0x01])   // load address
        XCTAssertEqual(Array(block[72 ..< 76]), [0x88, 0x77, 0x66, 0x55])   // firmware length
        XCTAssertEqual(Array(block[76 ..< 78]), [0xBB, 0xAA])               // key id
        XCTAssertEqual(Array(block[78 ..< 80]), [0x01, 0x00])               // slot 1
        XCTAssertEqual(block[80], 0x00)                                     // firmware SHA-256
        XCTAssertEqual(block[111], 0x02)
        XCTAssertEqual(block[112], UpdateFixtures.ed25519().bytes[0])       // signature
        XCTAssertEqual(block[175], UpdateFixtures.ed25519().bytes[63])

        let stored = Array(block[508 ..< 512])
        let expected = RecordCRC32C.checksumWithFieldZeroed(block, fieldAt: 508)
        XCTAssertEqual(stored, [UInt8(truncatingIfNeeded: expected),
                                UInt8(truncatingIfNeeded: expected >> 8),
                                UInt8(truncatingIfNeeded: expected >> 16),
                                UInt8(truncatingIfNeeded: expected >> 24)])
    }

    func testRoundTrip() throws {
        let manifest = UpdateFixtures.manifest(
            board: 0x6,
            bootloaderVersion: DenPodVersion(major: 1, minor: 4, patch: 2),
            firmwareVersion: DenPodVersion(major: 2, minor: 0, patch: 0),
            firmwareSlot: .one,
            firmwareSignature: UpdateFixtures.ed25519(0x33))
        let decoded = try UpdateManifest.decode(manifest.encoded())
        XCTAssertEqual(decoded, manifest)
    }

    func testTheImageLookupsAreTheReleasesOwnFields() {
        let manifest = UpdateFixtures.manifest()
        XCTAssertEqual(manifest.imageSHA256(for: .bootloader), manifest.bootloader.imageSHA256)
        XCTAssertEqual(manifest.imageSHA256(for: .firmware), manifest.firmware.imageSHA256)
        XCTAssertEqual(manifest.imageLength(for: .bootloader), manifest.bootloader.imageLength)
        XCTAssertEqual(manifest.imageLength(for: .firmware), manifest.firmware.imageLength)
        XCTAssertNotEqual(manifest.imageSHA256(for: .bootloader),
                          manifest.imageSHA256(for: .firmware))
    }

    // MARK: - the bridge to the boot lane's record

    func testTheFirmwareRecordIsTheBootLanesManifestRecord() throws {
        let manifest = UpdateFixtures.manifest(
            board: 0x0102_0304,
            firmwareSlot: .one,
            loadAddress: 0x2202_0800,
            firmwareLength: 0x0001_2345,
            keyID: 0xAABB,
            firmwareSignature: UpdateFixtures.ed25519(0x40))
        let imageSector: UInt64 = 0x0000_4000 + 16_640

        let record = manifest.firmwareRecord(imageSector: imageSector)
        XCTAssertEqual(record.slot, .one)
        XCTAssertEqual(record.boardID, manifest.boardID)
        XCTAssertEqual(record.loadAddress, manifest.firmware.loadAddress)
        XCTAssertEqual(record.imageLength, manifest.firmware.imageLength)
        XCTAssertEqual(record.imageSector, imageSector)
        XCTAssertEqual(record.keyID, manifest.firmware.keyID)
        XCTAssertEqual(record.imageSHA256, manifest.firmware.imageSHA256)
        XCTAssertEqual(record.signature, manifest.firmware.signature)

        let block = record.encoded()
        XCTAssertEqual(Array(block[0 ..< 8]), Array("DENPMANI".utf8))
        XCTAssertEqual(try BootManifestRecord.decode(block, expectingSlot: .one), record)
    }

    /// The record's signature covers `image_sector` as well as `slot`, so a
    /// release signed for one slot's sector is not the same signed record at the
    /// other slot's. This is why `firmwareRecord(imageSector:)` warns that the
    /// caller must pass the sector the release was signed for.
    func testTheImageSectorIsPartOfWhatTheSignatureCovers() {
        let manifest = UpdateFixtures.manifest(firmwareSlot: .zero)
        let slotZero = manifest.firmwareRecord(imageSector: 0x0000_4000 + 256)
        let slotOne = manifest.firmwareRecord(imageSector: 0x0000_4000 + 16_640)

        XCTAssertNotEqual(slotZero.signingBytes(), slotOne.signingBytes())
        XCTAssertNotEqual(slotZero.encoded(), slotOne.encoded())
        XCTAssertNotEqual(slotZero.signingBytes(), slotZero.encoded())
    }

    // MARK: - malformed payloads, each by name

    func testRefusesABlobThatIsNotFiveHundredTwelveBytes() {
        XCTAssertThrowsError(try UpdateManifest.decode(Array(UpdateFixtures.manifest().encoded().prefix(511)))) { error in
            XCTAssertEqual(error as? UpdateManifestRefusal, .size(actual: 511))
        }
        XCTAssertThrowsError(try UpdateManifest.decode(UpdateFixtures.manifest().encoded() + [0])) { error in
            XCTAssertEqual(error as? UpdateManifestRefusal, .size(actual: 513))
        }
    }

    func testRefusesAWordThatIsNotThePayloadMagic() {
        var block = UpdateFixtures.manifest().encoded()
        block[0] = 0x58
        XCTAssertThrowsError(try UpdateManifest.decode(block)) { error in
            XCTAssertEqual(error as? UpdateManifestRefusal, .magic)
        }
    }

    func testRefusesANewerPayloadFormat() {
        var block = UpdateFixtures.manifest().encoded()
        block[8] = 2
        XCTAssertThrowsError(try UpdateManifest.decode(block)) { error in
            XCTAssertEqual(error as? UpdateManifestRefusal, .formatVersion(found: 2))
        }
    }

    func testRefusesANonZeroReservedField() {
        var block = UpdateFixtures.manifest().encoded()
        block[10] = 1
        XCTAssertThrowsError(try UpdateManifest.decode(block)) { error in
            XCTAssertEqual(error as? UpdateManifestRefusal, .reserved(found: 1))
        }
    }

    func testRefusesATamperedChecksum() {
        let original = UpdateFixtures.manifest().encoded()
        var block = original
        block[40] ^= 0xFF

        XCTAssertThrowsError(try UpdateManifest.decode(block)) { error in
            guard case let .checksum(stored, computed)? = error as? UpdateManifestRefusal else {
                return XCTFail("expected a checksum refusal, got \(error)")
            }
            XCTAssertNotEqual(stored, computed)
            XCTAssertEqual(stored, RecordBytes.u32(original, at: 508))
        }
    }

    func testRefusesAZeroBootloaderLength() {
        let manifest = UpdateFixtures.manifest(bootloaderLength: 0)
        XCTAssertThrowsError(try UpdateManifest.decode(manifest.encoded())) { error in
            XCTAssertEqual(error as? UpdateManifestRefusal,
                           .imageLength(role: .bootloader, value: 0))
        }
    }

    func testRefusesAZeroFirmwareLength() {
        let manifest = UpdateFixtures.manifest(firmwareLength: 0)
        XCTAssertThrowsError(try UpdateManifest.decode(manifest.encoded())) { error in
            XCTAssertEqual(error as? UpdateManifestRefusal,
                           .imageLength(role: .firmware, value: 0))
        }
    }

    func testRefusesAFirmwareLargerThanASlot() {
        let tooLarge = UpdateManifest.imageCapacity + 1
        let manifest = UpdateFixtures.manifest(firmwareLength: tooLarge)
        XCTAssertThrowsError(try UpdateManifest.decode(manifest.encoded())) { error in
            XCTAssertEqual(error as? UpdateManifestRefusal,
                           .imageLength(role: .firmware, value: tooLarge))
        }
    }

    func testAcceptsAFirmwareThatExactlyFillsASlot() throws {
        let manifest = UpdateFixtures.manifest(firmwareLength: UpdateManifest.imageCapacity)
        XCTAssertEqual(try UpdateManifest.decode(manifest.encoded()).firmware.imageLength,
                       UpdateManifest.imageCapacity)
    }

    func testRefusesAFirmwareSlotThatIsNotOneOfTheTwo() {
        var block = UpdateFixtures.manifest().encoded()
        block[78] = 2
        UpdateFixtures.reseal(&block)
        XCTAssertThrowsError(try UpdateManifest.decode(block)) { error in
            XCTAssertEqual(error as? UpdateManifestRefusal, .firmwareSlot(found: 2))
        }
    }

    func testRefusesAnUnsignedRelease() {
        let unsigned = Ed25519Signature([UInt8](repeating: 0, count: 64))!
        let manifest = UpdateFixtures.manifest(firmwareSignature: unsigned)
        XCTAssertThrowsError(try UpdateManifest.decode(manifest.encoded())) { error in
            XCTAssertEqual(error as? UpdateManifestRefusal, .unsigned)
        }
    }
}
