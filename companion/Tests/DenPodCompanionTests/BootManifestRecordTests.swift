// DenPod companion tests — the boot manifest record, against the boot lane's bytes.
//
// `bootloader/den_records.c` is the authority. These cases assert the fixed
// offsets directly, byte by byte, so a refactor of the Swift model cannot quietly
// agree with itself while disagreeing with the record the device reads. The CRC is
// anchored separately to the published CRC-32C check value, and the decode cases
// are the same refusals `den_manifest_read` gives, in the same order.

import XCTest
@testable import DenPodCompanion

final class BootManifestRecordTests: XCTestCase {

    private func record(slot: BootSlot = .zero) -> BootManifestRecord {
        BootManifestRecord(
            slot: slot,
            boardID: 0x0102_0304,
            loadAddress: 0x1122_3344,
            imageLength: 0x5566_7788,
            imageSector: 0x0102_0304_0506_0708,
            keyID: 0xAABB,
            imageSHA256: UpdateFixtures.hash(1),
            signature: UpdateFixtures.ed25519(0))
    }

    // MARK: - the bytes are the boot lane's

    func testTheEncodedBlockUsesTheBootLanesOffsets() {
        let block = record().encoded()
        XCTAssertEqual(block.count, 512)

        XCTAssertEqual(Array(block[0 ..< 8]), Array("DENPMANI".utf8))
        XCTAssertEqual(Array(block[8 ..< 10]), [0x01, 0x00])          // format version 1

        // Little-endian, field by field, at den_records.c's offsets.
        XCTAssertEqual(Array(block[10 ..< 12]), [0x00, 0x00])          // slot 0
        XCTAssertEqual(Array(block[12 ..< 16]), [0x04, 0x03, 0x02, 0x01])
        XCTAssertEqual(Array(block[16 ..< 20]), [0x44, 0x33, 0x22, 0x11])
        XCTAssertEqual(Array(block[20 ..< 24]), [0x88, 0x77, 0x66, 0x55])
        XCTAssertEqual(Array(block[24 ..< 32]),
                       [0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01])
        XCTAssertEqual(Array(block[32 ..< 34]), [0xBB, 0xAA])

        XCTAssertEqual(block[36], 0x00)                                // SHA-256 starts
        XCTAssertEqual(block[67], 0x01)                                // ... and ends
        XCTAssertEqual(block[68], 0x00)                                // signature starts
        XCTAssertEqual(block[69], 0x01)
        XCTAssertEqual(block[131], 0x3F)                               // ... and ends

        let stored = Array(block[508 ..< 512])
        let expected = RecordCRC32C.checksumWithFieldZeroed(block, fieldAt: 508)
        XCTAssertEqual(stored, [UInt8(truncatingIfNeeded: expected),
                                UInt8(truncatingIfNeeded: expected >> 8),
                                UInt8(truncatingIfNeeded: expected >> 16),
                                UInt8(truncatingIfNeeded: expected >> 24)])
    }

    func testTheSlotOneRecordCarriesSlotOne() {
        let block = record(slot: .one).encoded()
        XCTAssertEqual(Array(block[10 ..< 12]), [0x01, 0x00])
    }

    func testDecodingAManuallyBuiltBlockProducesTheRecord() throws {
        // Built here byte by byte rather than through `encoded()`, so this case
        // would still fail if both encoder and decoder agreed on a wrong offset.
        var block = [UInt8](repeating: 0, count: 512)
        block.replaceSubrange(0 ..< 8, with: Array("DENPMANI".utf8))
        block[8] = 1
        block[10] = 0
        block.replaceSubrange(12 ..< 16, with: [0x04, 0x03, 0x02, 0x01])
        block.replaceSubrange(16 ..< 20, with: [0x44, 0x33, 0x22, 0x11])
        block.replaceSubrange(20 ..< 24, with: [0x88, 0x77, 0x66, 0x55])
        block.replaceSubrange(24 ..< 32,
                              with: [0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01])
        block.replaceSubrange(32 ..< 34, with: [0xBB, 0xAA])
        block.replaceSubrange(36 ..< 68, with: Array(hex: UpdateFixtures.hash(1).hex))
        block.replaceSubrange(68 ..< 132, with: UpdateFixtures.ed25519(0).bytes)
        UpdateFixtures.reseal(&block)

        let decoded = try BootManifestRecord.decode(block, expectingSlot: .zero)
        XCTAssertEqual(decoded, record())
    }

    func testRoundTrip() throws {
        let original = record(slot: .one)
        let decoded = try BootManifestRecord.decode(original.encoded(), expectingSlot: .one)
        XCTAssertEqual(decoded, original)
    }

    // MARK: - signing bytes

    func testSigningBytesZeroTheSignatureAndTheChecksum() {
        let original = record()
        let block = original.encoded()
        let signing = original.signingBytes()

        XCTAssertEqual(Array(signing[0 ..< 68]), Array(block[0 ..< 68]))
        XCTAssertEqual(Array(signing[68 ..< 132]), [UInt8](repeating: 0, count: 64))
        XCTAssertEqual(Array(signing[132 ..< 508]), Array(block[132 ..< 508]))
        XCTAssertEqual(Array(signing[508 ..< 512]), [0, 0, 0, 0])
    }

    // MARK: - the boot lane's refusals, in its order

    func testRefusesABlockThatIsNotFiveHundredTwelveBytes() {
        XCTAssertThrowsError(try BootManifestRecord.decode(Array(record().encoded().prefix(511)))) { error in
            XCTAssertEqual(error as? BootManifestRecordRefusal, .size(actual: 511))
        }
        XCTAssertThrowsError(try BootManifestRecord.decode(record().encoded() + [0])) { error in
            XCTAssertEqual(error as? BootManifestRecordRefusal, .size(actual: 513))
        }
    }

    func testRefusesAWordThatIsNotTheManifestMagic() {
        var block = record().encoded()
        block[0] = 0x58
        XCTAssertThrowsError(try BootManifestRecord.decode(block)) { error in
            XCTAssertEqual(error as? BootManifestRecordRefusal, .magic)
        }
    }

    func testRefusesANewerRecordFormat() {
        var block = record().encoded()
        block[8] = 2
        XCTAssertThrowsError(try BootManifestRecord.decode(block)) { error in
            XCTAssertEqual(error as? BootManifestRecordRefusal, .formatVersion(found: 2))
        }
    }

    func testRefusesASlotThatIsNotOneOfTheTwo() {
        var block = record().encoded()
        block[10] = 2
        XCTAssertThrowsError(try BootManifestRecord.decode(block)) { error in
            XCTAssertEqual(error as? BootManifestRecordRefusal, .slot(found: 2))
        }
    }

    func testRefusesTheOtherSlotsRecord() {
        let block = record(slot: .one).encoded()
        XCTAssertThrowsError(try BootManifestRecord.decode(block, expectingSlot: .zero)) { error in
            XCTAssertEqual(error as? BootManifestRecordRefusal, .slot(found: 1))
        }
    }

    func testRefusesATornChecksum() {
        let original = record().encoded()
        var block = original
        block[100] ^= 0xFF

        XCTAssertThrowsError(try BootManifestRecord.decode(block)) { error in
            guard case let .checksum(stored, computed)? = error as? BootManifestRecordRefusal else {
                return XCTFail("expected a checksum refusal, got \(error)")
            }
            XCTAssertNotEqual(stored, computed)
            XCTAssertEqual(stored, RecordBytes.u32(original, at: 508))
        }
    }

    // MARK: - the value type

    func testASignatureIsExactlySixtyFourBytes() {
        XCTAssertNil(Ed25519Signature([UInt8](repeating: 0, count: 63)))
        XCTAssertNil(Ed25519Signature([UInt8](repeating: 0, count: 65)))
        XCTAssertNotNil(Ed25519Signature([UInt8](repeating: 0, count: 64)))
        XCTAssertTrue(Ed25519Signature([UInt8](repeating: 0, count: 64))!.isAllZero)
        XCTAssertFalse(UpdateFixtures.ed25519().isAllZero)
    }
}

final class RecordCRC32CTests: XCTestCase {
    /// The published check value for CRC-32C, and the same value
    /// `tests/host/boot/test_crc32c.c` pins `den_crc32c` to.
    func testThePublishedCheckValue() {
        XCTAssertEqual(RecordCRC32C.checksum(Array("123456789".utf8)), 0xE306_9283)
    }

    func testAnEmptyInputLeavesTheSeedAlone() {
        XCTAssertEqual(RecordCRC32C.checksum([UInt8]()), 0)
        XCTAssertEqual(RecordCRC32C.checksum([UInt8](), seed: 0xE306_9283), 0xE306_9283)
    }

    func testChunkingDoesNotChangeTheChecksum() {
        let whole = Array("the record is one sector, read one chunk".utf8)
        let first = RecordCRC32C.checksum(whole.prefix(11))
        let second = RecordCRC32C.checksum(whole.dropFirst(11), seed: first)
        XCTAssertEqual(second, RecordCRC32C.checksum(whole))
    }

    func testTheChecksumsFieldIsZeroedBeforeHashing() {
        var block = [UInt8](repeating: 0xAB, count: 512)
        block.replaceSubrange(508 ..< 512, with: [1, 2, 3, 4])

        var zeroed = block
        zeroed.replaceSubrange(508 ..< 512, with: [0, 0, 0, 0])

        XCTAssertEqual(RecordCRC32C.checksumWithFieldZeroed(block, fieldAt: 508),
                       RecordCRC32C.checksum(zeroed))
    }
}
