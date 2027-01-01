// DenPod companion tests — §9.5's state partition, read against the device's
// own byte rules.
//
// The fixtures are built by `StateLogFormatter`, which mirrors
// `shared/services/state/den_state_log.c`. The independent CRC vector below is
// the check that both the formatter and the reader use the device's chaining
// order (header bytes 0..<16, then the payload) rather than a convenient second
// definition.

import XCTest
@testable import DenPodCompanion

final class StateLogReaderTests: XCTestCase {

    private let resumeType: UInt16 = 2
    private let failureType: UInt16 = 4
    private let scrobbleType: UInt16 = 5
    private let pinType: UInt16 = 8
    private let bankSize = 65536

    // MARK: - fixtures

    private func resumePayload(hash: UInt64, elapsedMS: UInt32) -> Data {
        var payload = [UInt8](repeating: 0, count: 12)
        RecordBytes.put(UInt32(truncatingIfNeeded: hash >> 32),
                        into: &payload, at: 0)
        RecordBytes.put(elapsedMS, into: &payload, at: 4)
        return Data(payload)
    }

    private func failurePayload(source: UInt16, code: UInt16,
                                detail: UInt32, context: UInt64) -> Data {
        var payload = [UInt8](repeating: 0, count: 16)
        RecordBytes.put(source, into: &payload, at: 0)
        RecordBytes.put(code, into: &payload, at: 2)
        RecordBytes.put(detail, into: &payload, at: 4)
        RecordBytes.put(context, into: &payload, at: 8)
        return Data(payload)
    }

    private func scrobblePayload(hash: UInt64, playedMS: UInt32,
                                 durationMS: UInt32, sequence: UInt32,
                                 flags: UInt32) -> Data {
        var payload = [UInt8](repeating: 0, count: 24)
        RecordBytes.put(hash, into: &payload, at: 0)
        RecordBytes.put(playedMS, into: &payload, at: 8)
        RecordBytes.put(durationMS, into: &payload, at: 12)
        RecordBytes.put(sequence, into: &payload, at: 16)
        RecordBytes.put(flags, into: &payload, at: 20)
        return Data(payload)
    }

    private func pinPayload(hash: UInt64, positionMS: UInt32,
                            sequence: UInt32, flags: UInt32) -> Data {
        var payload = [UInt8](repeating: 0, count: 20)
        RecordBytes.put(hash, into: &payload, at: 0)
        RecordBytes.put(positionMS, into: &payload, at: 8)
        RecordBytes.put(sequence, into: &payload, at: 12)
        RecordBytes.put(flags, into: &payload, at: 16)
        return Data(payload)
    }

    private func frame(_ type: UInt16, key: UInt32, payload: Data)
        -> (type: UInt16, key: UInt32, payload: Data) {
        (type: type, key: key, payload: payload)
    }

    private func hex(_ data: Data) -> String {
        data.map { String(format: "%02x", $0) }.joined()
    }

    private func temporaryDirectory() throws -> URL {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodStateLogTests-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        return directory
    }

    // MARK: - the bytes

    /// Values computed independently of `RecordCRC32C` and of the formatter:
    /// `"123456789"` prints 0xE3069283 (the published CRC-32C check value), and
    /// the frame's stored CRC is the header's first 16 bytes chained through the
    /// 24-byte scrobble payload. If the reader hashed a zeroed CRC field instead,
    /// this frame would not verify.
    func testIndependentCRCAndFrameVectorMatchTheDeviceRules() {
        XCTAssertEqual(RecordCRC32C.checksum(Array("123456789".utf8)),
                       0xE306_9283)

        let payload = scrobblePayload(hash: 0x0807_0605_0403_0201,
                                      playedMS: 1000,
                                      durationMS: 120_000,
                                      sequence: 1,
                                      flags: 0)
        XCTAssertEqual(hex(payload),
                       "0102030405060708e8030000c0d401000100000000000000")

        let encoded = StateLogFormatter.encodeFrame(type: 5, key: 7,
                                                    payload: payload)
        XCTAssertEqual(hex(encoded),
                       "444e53310500000007000000180000008188fba3" +
                       "0102030405060708e8030000c0d401000100000000000000")

        let header = StateLogFormatter.encodeBankHeader(sequence: 1, used: 512)
        XCTAssertEqual(hex(header), "444e4231010000000100000000020000abac1aca")
    }

    // MARK: - bank selection

    func testHigherSequenceBankWinsAndTiesKeepBankZero() throws {
        let lowHash: UInt64 = 0x1111_2222_3333_4444
        let highHash: UInt64 = 0x5555_6666_7777_8888
        let lowFrame = frame(resumeType, key: UInt32(truncatingIfNeeded: lowHash),
                             payload: resumePayload(hash: lowHash, elapsedMS: 100))
        let highFrame = frame(resumeType, key: UInt32(truncatingIfNeeded: highHash),
                              payload: resumePayload(hash: highHash, elapsedMS: 200))

        let newerSecond = StateLogFormatter.encodePartition(
            bank0Sequence: 3, bank0Frames: [lowFrame],
            bank1Sequence: 4, bank1Frames: [highFrame],
            bankSize: bankSize)
        let second = try StateLogReader.read(data: newerSecond, bankSize: bankSize)
        XCTAssertEqual(second.activeBank, 1)
        XCTAssertEqual(second.sequence, 4)
        XCTAssertEqual(second.resumes, [highHash: 200])

        let newerFirst = StateLogFormatter.encodePartition(
            bank0Sequence: 5, bank0Frames: [lowFrame],
            bank1Sequence: 4, bank1Frames: [highFrame],
            bankSize: bankSize)
        let first = try StateLogReader.read(data: newerFirst, bankSize: bankSize)
        XCTAssertEqual(first.activeBank, 0)
        XCTAssertEqual(first.sequence, 5)
        XCTAssertEqual(first.resumes, [lowHash: 100])

        // den_state_log_open replaces its choice only for a strictly higher
        // sequence, so equal generations keep the first bank.
        let tie = StateLogFormatter.encodePartition(
            bank0Sequence: 7, bank0Frames: [lowFrame],
            bank1Sequence: 7, bank1Frames: [highFrame],
            bankSize: bankSize)
        let tied = try StateLogReader.read(data: tie, bankSize: bankSize)
        XCTAssertEqual(tied.activeBank, 0)
        XCTAssertEqual(tied.resumes, [lowHash: 100])
    }

    func testCorruptBankHeaderFallsBackToTheValidBank() throws {
        let hash: UInt64 = 0xAAAA_BBBB_CCCC_DDDD
        let frame = frame(resumeType, key: 0xCCCC_DDDD,
                          payload: resumePayload(hash: hash, elapsedMS: 4242))
        let partition = StateLogFormatter.encodePartition(
            bank0Sequence: 1, bank0Frames: [frame],
            bank1Sequence: 9, bank1Frames: [],
            bankSize: bankSize)

        var bytes = [UInt8](partition)
        // The second bank's sequence, changed without re-sealing the header CRC.
        bytes[bankSize + 8] ^= 0xFF
        let snapshot = try StateLogReader.read(data: Data(bytes),
                                               bankSize: bankSize)
        XCTAssertEqual(snapshot.activeBank, 0)
        XCTAssertEqual(snapshot.sequence, 1)
        XCTAssertEqual(snapshot.resumes, [hash: 4242])

        // Neither bank's header survives: this is the one refusal, not an empty
        // partition that gets formatted by surprise.
        let zeroed = Data(repeating: 0, count: bankSize * 2)
        XCTAssertThrowsError(try StateLogReader.read(data: zeroed,
                                                     bankSize: bankSize)) {
            XCTAssertEqual($0 as? StateLogReaderError, .corruptPartition)
        }

        // A bank header claiming a `used` outside the bank is not a header.
        var badUsed = [UInt8](StateLogFormatter.encodePartition(
            bank0Sequence: 1, bank0Frames: [], bankSize: bankSize))
        RecordBytes.put(UInt32(bankSize + 1), into: &badUsed, at: 12)
        let repairedCRC = RecordCRC32C.checksum(badUsed[0..<16])
        RecordBytes.put(repairedCRC, into: &badUsed, at: 16)
        // Bank 1's sequence-zero header is still valid; clear its magic so the
        // only remaining verdict is CORRUPT rather than "bank 1 is the log".
        RecordBytes.put(UInt32(0), into: &badUsed, at: bankSize)
        XCTAssertThrowsError(try StateLogReader.read(data: Data(badUsed),
                                                     bankSize: bankSize)) {
            XCTAssertEqual($0 as? StateLogReaderError, .corruptPartition)
        }
    }

    func testTooSmallAndUnreadablePartitionsAreNamed() throws {
        let short = Data(repeating: 0, count: bankSize * 2 - 1)
        XCTAssertThrowsError(try StateLogReader.read(data: short,
                                                     bankSize: bankSize)) {
            XCTAssertEqual($0 as? StateLogReaderError, .fileTooSmall)
        }

        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let missing = directory.appendingPathComponent("absent.bin")
        XCTAssertThrowsError(try StateLogReader.read(from: missing,
                                                     bankSize: bankSize)) {
            XCTAssertEqual($0 as? StateLogReaderError, .unreadable)
        }

        let shortFile = directory.appendingPathComponent("short.bin")
        try short.write(to: shortFile)
        XCTAssertThrowsError(try StateLogReader.read(from: shortFile,
                                                     bankSize: bankSize)) {
            XCTAssertEqual($0 as? StateLogReaderError, .fileTooSmall)
        }
    }

    // MARK: - the valid prefix

    func testTornTailStopsAtTheValidPrefix() throws {
        let hashA: UInt64 = 0x0102_0304_0506_0708
        let hashB: UInt64 = 0x1112_1314_1516_1718
        let first = frame(resumeType, key: 0x0506_0708,
                          payload: resumePayload(hash: hashA, elapsedMS: 1000))
        let second = frame(scrobbleType, key: 0,
                           payload: scrobblePayload(hash: hashB, playedMS: 1,
                                                    durationMS: 2, sequence: 1,
                                                    flags: 0))
        let third = frame(resumeType, key: 0x1516_1718,
                          payload: resumePayload(hash: hashB, elapsedMS: 3000))

        let clean = [UInt8](StateLogFormatter.encodePartition(
            bank0Frames: [first, second, third], bankSize: bankSize))
        let secondPayloadAt = 512 + (20 + 12) + 20
        let thirdAt = 512 + (20 + 12) + (20 + 24)

        // A payload byte no longer matches the CRC: the scan stops before the
        // third record, and the first record is still a readable prefix.
        var badPayload = clean
        badPayload[secondPayloadAt] ^= 0xFF
        let payloadTorn = try StateLogReader.read(data: Data(badPayload),
                                                  bankSize: bankSize)
        XCTAssertEqual(payloadTorn.rawRecordCount, 1)
        XCTAssertEqual(payloadTorn.resumes, [hashA: 1000])
        XCTAssertTrue(payloadTorn.scrobbles.isEmpty)

        // A bad magic also ends the prefix.
        var badMagic = clean
        badMagic[thirdAt] = 0x00
        let magicTorn = try StateLogReader.read(data: Data(badMagic),
                                                bankSize: bankSize)
        XCTAssertEqual(magicTorn.rawRecordCount, 2)
        XCTAssertEqual(magicTorn.scrobbles.map(\.sequence), [1])

        // A length larger than DEN_STATE_MAX_PAYLOAD is not a frame.
        var badLength = clean
        badLength[thirdAt + 12] = 0xFF
        badLength[thirdAt + 13] = 0xFF
        let lengthTorn = try StateLogReader.read(data: Data(badLength),
                                                 bankSize: bankSize)
        XCTAssertEqual(lengthTorn.rawRecordCount, 2)

        // The clean end: a zero where the next frame's magic would be.
        var terminated = clean
        terminated[512] = 0
        terminated[513] = 0
        terminated[514] = 0
        terminated[515] = 0
        let empty = try StateLogReader.read(data: Data(terminated),
                                            bankSize: bankSize)
        XCTAssertEqual(empty.rawRecordCount, 0)
        XCTAssertTrue(empty.resumes.isEmpty)

        let whole = try StateLogReader.read(data: Data(clean), bankSize: bankSize)
        XCTAssertEqual(whole.rawRecordCount, 3)
        XCTAssertEqual(whole.resumes, [hashA: 1000, hashB: 3000])
    }

    // MARK: - the live set

    func testLiveSetKeepsTheLatestRecordPerKeyAndTheRingWraps() throws {
        let hash: UInt64 = 0xDEAD_BEEF_0123_4567
        let key = UInt32(truncatingIfNeeded: hash)
        var frames: [(type: UInt16, key: UInt32, payload: Data)] = [
            frame(resumeType, key: key,
                  payload: resumePayload(hash: hash, elapsedMS: 1000)),
            frame(resumeType, key: key,
                  payload: resumePayload(hash: hash, elapsedMS: 2000)),
            frame(failureType, key: 1,
                  payload: failurePayload(source: 1, code: 2, detail: 3,
                                          context: 4)),
            frame(failureType, key: 1,
                  payload: failurePayload(source: 2, code: 9, detail: 0xABC,
                                          context: 0xDEF)),
        ]

        // Forty appends into a 32-slot ring. Sequence 1...32 fills keys 0...31;
        // sequence 33...40 overwrites keys 0...7, so the live set is the old
        // keys 8...31 (sequences 9...32) and the new keys 0...7 (33...40).
        for sequence in UInt32(1)...40 {
            let ringKey = (sequence - 1) & 31
            frames.append(frame(scrobbleType, key: ringKey,
                                payload: scrobblePayload(hash: 0x1000 + UInt64(sequence),
                                                         playedMS: sequence,
                                                         durationMS: 240_000,
                                                         sequence: sequence,
                                                         flags: 0)))
        }

        let snapshot = try StateLogReader.read(
            data: StateLogFormatter.encodePartition(bank0Frames: frames,
                                                    bankSize: bankSize),
            bankSize: bankSize)

        XCTAssertEqual(snapshot.rawRecordCount, 44)
        XCTAssertEqual(snapshot.resumes, [hash: 2000])
        XCTAssertEqual(snapshot.lastFailure,
                       StateLogFailure(source: 2, code: 9, detail: 0xABC,
                                       context: 0xDEF))
        XCTAssertEqual(snapshot.scrobbles.count, 32)
        XCTAssertEqual(snapshot.scrobbles.map(\.sequence),
                       Array(UInt32(9)...40))
        XCTAssertEqual(snapshot.scrobbles.map(\.sequence),
                       snapshot.scrobbles.map(\.sequence).sorted())
        // The newest record's payload, not the first ring pass.
        XCTAssertEqual(snapshot.scrobbles.last?.contentHash, 0x1000 + 40)
        XCTAssertEqual(snapshot.scrobbles.last?.playedMS, 40)
    }

    func testPinsDecodeTypeEightOrderBySequenceAndRejectMalformed() throws {
        let hashA: UInt64 = 0x0102_0304_0506_0708
        let hashB: UInt64 = 0x1112_1314_1516_1718
        let hashC: UInt64 = 0x2122_2324_2526_2728
        let hashD: UInt64 = 0x3132_3334_3536_3738
        // Scrambled log order: sequence order and ring-slot supersession both
        // come from the records, not from where they sit in the log.
        let frames = [
            frame(pinType, key: 2,
                  payload: pinPayload(hash: hashB, positionMS: 3_000,
                                      sequence: 3, flags: 2)),
            frame(pinType, key: 4,
                  payload: pinPayload(hash: hashC, positionMS: 5_000,
                                      sequence: 5, flags: 1)),
            frame(pinType, key: 0,
                  payload: pinPayload(hash: hashA, positionMS: 1_000,
                                      sequence: 1, flags: 0)),
            frame(pinType, key: 5,
                  payload: pinPayload(hash: hashD, positionMS: 6_000,
                                      sequence: 6, flags: 0)),
            // Malformed widths are ignored and do not erase the readable pin
            // already stored in that slot.
            frame(pinType, key: 2, payload: Data(repeating: 0, count: 19)),
            frame(pinType, key: 7, payload: Data(repeating: 0, count: 21)),
            // Sequence 65 wraps the firmware's 64-slot ring onto key 0
            // ((65 - 1) mod 64) and replaces sequence 1 there.
            frame(pinType, key: 0,
                  payload: pinPayload(hash: hashA, positionMS: 65_000,
                                      sequence: 65, flags: 1)),
        ]

        let snapshot = try StateLogReader.read(
            data: StateLogFormatter.encodePartition(bank0Frames: frames,
                                                    bankSize: bankSize),
            bankSize: bankSize)

        XCTAssertEqual(snapshot.rawRecordCount, 7)
        XCTAssertEqual(snapshot.pins.map(\.sequence), [3, 5, 6, 65])
        XCTAssertEqual(snapshot.pins.map(\.sequence),
                       snapshot.pins.map(\.sequence).sorted())
        XCTAssertEqual(snapshot.pins.map(\.contentHashLow),
                       [hashB, hashC, hashD, hashA])
        XCTAssertEqual(snapshot.pins.map(\.positionMS),
                       [3_000, 5_000, 6_000, 65_000])
        // Only bit 0 is the spoken flag; flags value 2 is not spoken.
        XCTAssertEqual(snapshot.pins.map(\.isSpoken),
                       [false, true, false, true])

        XCTAssertEqual(
            DeviceMemoryPin.decode(payload: [UInt8](
                pinPayload(hash: hashD, positionMS: 6_000,
                           sequence: 6, flags: 0))),
            DeviceMemoryPin(contentHashLow: hashD, positionMS: 6_000,
                            sequence: 6, isSpoken: false))
        XCTAssertNil(DeviceMemoryPin.decode(
            payload: [UInt8](repeating: 0, count: 19)))
        XCTAssertNil(DeviceMemoryPin.decode(
            payload: [UInt8](repeating: 0, count: 21)))
    }

    // MARK: - scrobbles to the network client

    func testScrobbleEntriesMatchTheIndexHashOrderAndWatermark() throws {
        // Digest byte 0 is the least significant byte of the record's hash.
        let digestHex = "0102030405060708" + String(repeating: "00", count: 24)
        let track = DenPodIndexTrack(
            contentHash: ContentHash(digestHex)!,
            path: "/Music/Talk Talk/Spirit of Eden/01 The Rainbow.flac",
            artist: "Talk Talk",
            album: "Spirit of Eden",
            title: "The Rainbow",
            lengthBytes: 1234)
        XCTAssertEqual(track.contentHashLow, 0x0807_0605_0403_0201)

        let silentTrack = DenPodIndexTrack(
            contentHash: ContentHash(String(repeating: "ab", count: 32))!,
            path: "/Music/unknown.flac",
            lengthBytes: 10)

        var frames: [(type: UInt16, key: UInt32, payload: Data)] = []
        let rows: [(hash: UInt64, sequence: UInt32, flags: UInt32)] = [
            (track.contentHashLow, 1, 0),
            (track.contentHashLow, 2, 1),          // spoken: never scrobbled
            (track.contentHashLow, 3, 0),
            (0x9999_8888_7777_6666, 4, 0),         // not in the index
            (silentTrack.contentHashLow, 5, 0),    // no artist/title
        ]
        for row in rows {
            frames.append(frame(scrobbleType,
                                key: (row.sequence - 1) & 31,
                                payload: scrobblePayload(hash: row.hash,
                                                         playedMS: 100,
                                                         durationMS: 200,
                                                         sequence: row.sequence,
                                                         flags: row.flags)))
        }

        let snapshot = try StateLogReader.read(
            data: StateLogFormatter.encodePartition(bank0Frames: frames,
                                                    bankSize: bankSize),
            bankSize: bankSize)
        XCTAssertEqual(snapshot.scrobbles.map(\.sequence), [1, 2, 3, 4, 5])

        let all = StateLogReader.scrobbleEntries(
            from: snapshot,
            indexTracks: [track, silentTrack],
            afterSequence: 0,
            baseTimestamp: 1_000_000)
        XCTAssertEqual(all.entries.map(\.track), ["The Rainbow", "The Rainbow"])
        XCTAssertEqual(all.entries.map(\.playedAtUnixSeconds),
                       [1_000_000, 1_000_001])
        XCTAssertEqual(all.entries.first?.artist, "Talk Talk")
        XCTAssertEqual(all.entries.first?.album, "Spirit of Eden")
        // Each entry carries the ring sequence it came from, so a re-import
        // can recognise the play instead of appending it twice.
        XCTAssertEqual(all.entries.map(\.sequence), [1, 3])
        XCTAssertEqual(all.maxSequence, 5)

        // The watermark skips sequence 1; spoken, unknown and silent records
        // still advance it so a second sync does not replay them.
        let afterOne = StateLogReader.scrobbleEntries(
            from: snapshot,
            indexTracks: [track, silentTrack],
            afterSequence: 1,
            baseTimestamp: 2_000_000)
        XCTAssertEqual(afterOne.entries.count, 1)
        XCTAssertEqual(afterOne.entries.first?.playedAtUnixSeconds, 2_000_000)
        XCTAssertEqual(afterOne.maxSequence, 5)

        let afterAll = StateLogReader.scrobbleEntries(
            from: snapshot,
            indexTracks: [track, silentTrack],
            afterSequence: 5,
            baseTimestamp: 3_000_000)
        XCTAssertTrue(afterAll.entries.isEmpty)
        XCTAssertEqual(afterAll.maxSequence, 5)
    }

    func testMissingAlbumBecomesNil() throws {
        let digestHex = String(repeating: "0f", count: 32)
        let track = DenPodIndexTrack(
            contentHash: ContentHash(digestHex)!,
            path: "/Music/a.flac",
            artist: "A",
            album: "",
            title: "T",
            lengthBytes: 1)
        let snapshot = try StateLogReader.read(
            data: StateLogFormatter.encodePartition(
                bank0Frames: [frame(scrobbleType, key: 0,
                                    payload: scrobblePayload(
                                        hash: track.contentHashLow,
                                        playedMS: 1, durationMS: 2,
                                        sequence: 1, flags: 0))],
                bankSize: bankSize),
            bankSize: bankSize)
        let result = StateLogReader.scrobbleEntries(
            from: snapshot, indexTracks: [track], baseTimestamp: 10)
        XCTAssertNil(result.entries.first?.album)
    }

    // MARK: - the file path

    func testFileAndDataReadsAgreeAndDataSlicesUseTheirOwnStart() throws {
        let hash: UInt64 = 0x0123_4567_89AB_CDEF
        let partition = StateLogFormatter.encodePartition(
            bank0Frames: [frame(resumeType, key: 0x89AB_CDEF,
                                payload: resumePayload(hash: hash,
                                                       elapsedMS: 77))],
            bankSize: bankSize)

        let directory = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let file = directory.appendingPathComponent("state.bin")
        try partition.write(to: file)

        let fromFile = try StateLogReader.read(from: file, bankSize: bankSize)
        let fromData = try StateLogReader.read(data: partition,
                                              bankSize: bankSize)
        XCTAssertEqual(fromFile, fromData)
        XCTAssertEqual(fromFile.resumes, [hash: 77])

        // A Data slice has a non-zero startIndex; offsets are partition offsets,
        // not slice-relative ones.
        let prefixed = Data(repeating: 0xEE, count: 13) + partition
        let fromSlice = try StateLogReader.read(
            data: prefixed[prefixed.startIndex.advanced(by: 13)...],
            bankSize: bankSize)
        XCTAssertEqual(fromSlice, fromData)
    }

    // MARK: - the volume-limit setting record (type 1, key 5)

    private let settingType: UInt16 = 1
    private let volumeLimitKey: UInt32 = 5

    private func volumeLimitPayload(_ level: UInt8) -> Data {
        Data([level])
    }

    func testVolumeLimitRecordConstantsMatchThePrefsHeader() {
        // DEN_PREFS_TYPE_SETTING / DEN_PREFS_KEY_VOLUME_LIMIT in
        // firmware/den_prefs.h.
        XCTAssertEqual(StateLogReader.volumeLimitRecordType, 1)
        XCTAssertEqual(StateLogReader.volumeLimitRecordKey, 5)
        XCTAssertEqual(settingType, StateLogReader.volumeLimitRecordType)
        XCTAssertEqual(volumeLimitKey, StateLogReader.volumeLimitRecordKey)
    }

    func testVolumeLimitRecordDecodesEveryLevel() throws {
        for level in DeviceSettings.VolumeLimitLevel.allCases {
            let snapshot = try readPartition(frames: [
                frame(settingType, key: volumeLimitKey,
                      payload: volumeLimitPayload(level.rawValue))
            ])
            XCTAssertEqual(snapshot.volumeLimitLevel, level)
        }
    }

    func testVolumeLimitAbsentOrOutOfRangeDecodesAsNil() throws {
        XCTAssertNil(try readPartition(frames: []).volumeLimitLevel)

        for invalid: UInt8 in [6, 7, 255] {
            let snapshot = try readPartition(frames: [
                frame(settingType, key: volumeLimitKey,
                      payload: volumeLimitPayload(invalid))
            ])
            XCTAssertNil(snapshot.volumeLimitLevel)
        }
    }

    func testVolumeLimitLastOneByteRecordWinsAndOtherShapesAreIgnored() throws {
        // The last one-byte record wins, exactly as the live-set rule behind
        // den_prefs_load_byte chooses it.
        let both = try readPartition(frames: [
            frame(settingType, key: volumeLimitKey, payload: volumeLimitPayload(2)),
            frame(settingType, key: volumeLimitKey, payload: volumeLimitPayload(5)),
        ])
        XCTAssertEqual(both.volumeLimitLevel, .percent90)

        // A different payload length is not a byte setting: prefs_visit_byte
        // requires length == 1, so the record never touches the level.
        let wrongLength = try readPartition(frames: [
            frame(settingType, key: volumeLimitKey, payload: volumeLimitPayload(3)),
            frame(settingType, key: volumeLimitKey, payload: Data([3, 0])),
        ])
        XCTAssertEqual(wrongLength.volumeLimitLevel, .percent70)

        // Another key or another type is not the volume limit.
        let foreign = try readPartition(frames: [
            frame(settingType, key: 7, payload: volumeLimitPayload(4)),
            frame(9, key: volumeLimitKey, payload: volumeLimitPayload(4)),
        ])
        XCTAssertNil(foreign.volumeLimitLevel)
    }

    // MARK: - the On-the-Go record (type 10, key 1)

    private let otgType: UInt16 = 10

    /// The payload `den_prefs_save_otg` writes: u32 version 1, u16 count,
    /// u16 reserved zero, then the count u64 hashes, all little-endian.
    private func otgPayload(hashes: [UInt64], version: UInt32 = 1,
                            count: UInt16? = nil, reserved: UInt16 = 0) -> Data {
        var payload = [UInt8](repeating: 0, count: 8 + hashes.count * 8)
        RecordBytes.put(version, into: &payload, at: 0)
        RecordBytes.put(count ?? UInt16(hashes.count), into: &payload, at: 4)
        RecordBytes.put(reserved, into: &payload, at: 6)
        for (index, hash) in hashes.enumerated() {
            RecordBytes.put(hash, into: &payload, at: 8 + index * 8)
        }
        return Data(payload)
    }

    private func readPartition(frames: [(type: UInt16, key: UInt32, payload: Data)]) throws
        -> StateLogSnapshot {
        let partition = StateLogFormatter.encodePartition(
            bank0Frames: frames, bankSize: bankSize)
        return try StateLogReader.read(data: partition, bankSize: bankSize)
    }

    func testOnTheGoRecordDecodesHashesInPlayOrder() throws {
        let hashes: [UInt64] = [0x1111_2222_3333_4444, 0x5555_6666_7777_8888, 0x9999_AAAA_BBBB_CCCC]
        let snapshot = try readPartition(frames: [
            frame(otgType, key: 1, payload: otgPayload(hashes: hashes))
        ])
        XCTAssertEqual(snapshot.onTheGoHashes, hashes)
    }

    func testOnTheGoEmptyListIsAValidEightByteHeader() throws {
        let snapshot = try readPartition(frames: [
            frame(otgType, key: 1, payload: otgPayload(hashes: []))
        ])
        XCTAssertEqual(snapshot.onTheGoHashes, [])
        XCTAssertEqual(StateLogReader.decodeOnTheGoPayload([UInt8](otgPayload(hashes: []))),
                       [UInt64]())
    }

    func testOnTheGoAbsenceAndForeignRecordsLeaveTheListEmpty() throws {
        let noRecord = try readPartition(frames: [])
        XCTAssertTrue(noRecord.onTheGoHashes.isEmpty)

        // Type 10 with another key, and another type with key 1, are not
        // On-the-Go records and never touch the list.
        let hashes: [UInt64] = [0xDEAD_BEEF]
        let foreign = try readPartition(frames: [
            frame(otgType, key: 2, payload: otgPayload(hashes: hashes)),
            frame(9, key: 1, payload: otgPayload(hashes: hashes)),
        ])
        XCTAssertTrue(foreign.onTheGoHashes.isEmpty)
    }

    func testOnTheGoRefusesCorruptAndTruncatedPayloads() throws {
        let valid = [UInt8](otgPayload(hashes: [0x1111, 0x2222]))

        // Count above DEN_PREFS_OTG_MAX_TRACKS (120).
        var tooMany = [UInt8](otgPayload(hashes: [0x1111]))
        RecordBytes.put(UInt16(121), into: &tooMany, at: 4)
        XCTAssertNil(StateLogReader.decodeOnTheGoPayload(tooMany))

        // Payload length that is not exactly 8 + count * 8 (truncated here).
        XCTAssertNil(StateLogReader.decodeOnTheGoPayload(Array(valid.dropLast(8))))
        // …or padded.
        XCTAssertNil(StateLogReader.decodeOnTheGoPayload(valid + [0]))

        // Wrong version, non-zero reserved, truncated header.
        XCTAssertNil(StateLogReader.decodeOnTheGoPayload(
            [UInt8](otgPayload(hashes: [0x1111], version: 2))))
        XCTAssertNil(StateLogReader.decodeOnTheGoPayload(
            [UInt8](otgPayload(hashes: [0x1111], reserved: 1))))
        XCTAssertNil(StateLogReader.decodeOnTheGoPayload(Array(valid.prefix(7))))

        // A zero hash is refused, exactly as otg_visit refuses it.
        XCTAssertNil(StateLogReader.decodeOnTheGoPayload(
            [UInt8](otgPayload(hashes: [0x1111, 0]))))

        // The count field lying about the payload length.
        var lyingCount = [UInt8](otgPayload(hashes: [0x1111]))
        RecordBytes.put(UInt16(2), into: &lyingCount, at: 4)
        XCTAssertNil(StateLogReader.decodeOnTheGoPayload(lyingCount))
    }

    func testOnTheGoLastRecordWinsAndARefusedLastRecordClearsTheList() throws {
        let first: [UInt64] = [0x1111]
        let second: [UInt64] = [0x2222, 0x3333]

        // Two valid records: the later one is the live list.
        let both = try readPartition(frames: [
            frame(otgType, key: 1, payload: otgPayload(hashes: first)),
            frame(otgType, key: 1, payload: otgPayload(hashes: second)),
        ])
        XCTAssertEqual(both.onTheGoHashes, second)

        // A refused record after a valid one: otg_visit resets its status on
        // every On-the-Go record, so the refused last record fails the load
        // rather than leaving the older list in place.
        var corrupt = [UInt8](otgPayload(hashes: [0x4444]))
        RecordBytes.put(UInt32(2), into: &corrupt, at: 0) // wrong version
        let refusedLast = try readPartition(frames: [
            frame(otgType, key: 1, payload: otgPayload(hashes: first)),
            frame(otgType, key: 1, payload: Data(corrupt)),
        ])
        XCTAssertTrue(refusedLast.onTheGoHashes.isEmpty)

        // …and a valid record after a refused one recovers.
        let recovered = try readPartition(frames: [
            frame(otgType, key: 1, payload: Data(corrupt)),
            frame(otgType, key: 1, payload: otgPayload(hashes: second)),
        ])
        XCTAssertEqual(recovered.onTheGoHashes, second)
    }

    func testOnTheGoMaximumSizeRecordFits() throws {
        let hashes = (1...120).map { UInt64($0) }
        let payload = otgPayload(hashes: hashes)
        XCTAssertEqual(payload.count, 8 + 120 * 8)
        let snapshot = try readPartition(frames: [
            frame(otgType, key: 1, payload: payload)
        ])
        XCTAssertEqual(snapshot.onTheGoHashes, hashes)
    }
}
