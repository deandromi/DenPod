// DenPod companion tests — Memory Pins binary contract, JSON store and import
// deduplication.

import XCTest
@testable import DenPodCompanion

final class MemoryPinsTests: XCTestCase {

    private func temporaryDirectory() throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodMemoryPins-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir,
                                                withIntermediateDirectories: true)
        return dir
    }

    private func samplePin(id: String = "pin-1",
                           hash: UInt64 = 0x1111_2222_3333_4444,
                           positionMS: UInt32 = 84_000,
                           sequence: UInt32? = 7,
                           spoken: Bool = false,
                           caption: String? = nil,
                           createdAt: UInt64 = 1_760_000_000) -> MemoryPin {
        MemoryPin(id: id, contentHashLow: hash, trackTitle: "Dawn Chorus",
                  artist: "Boards of Canada", album: "Geogaddi",
                  positionMS: positionMS, sequence: sequence,
                  isSpoken: spoken, caption: caption,
                  createdAtUnixSeconds: createdAt)
    }

    // MARK: - device payload contract

    func testContractConstantsMatchFirmware() {
        XCTAssertEqual(DeviceMemoryPin.stateLogRecordType, 8)
        XCTAssertEqual(DeviceMemoryPin.payloadByteCount, 20)
        XCTAssertEqual(MemoryPinStore.stateLogRecordType, 8)
        XCTAssertEqual(MemoryPinStore.payloadByteCount, 20)
    }

    func testPayloadEncodesLittleEndianFieldsAtFixedOffsets() {
        let pin = DeviceMemoryPin(contentHashLow: 0x0102_0304_0506_0708,
                                  positionMS: 0x1122_3344,
                                  sequence: 0x5566_7788,
                                  isSpoken: true)
        let expected: [UInt8] = [
            0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01,
            0x44, 0x33, 0x22, 0x11,
            0x88, 0x77, 0x66, 0x55,
            0x01, 0x00, 0x00, 0x00
        ]
        XCTAssertEqual(pin.encodedPayload, expected)
        XCTAssertEqual(pin.encodedPayload.count, DeviceMemoryPin.payloadByteCount)
        XCTAssertEqual(pin.flags, 1)
        XCTAssertEqual(DeviceMemoryPin.decode(payload: expected), pin)
    }

    func testNonSpokenPayloadWritesZeroFlags() {
        let pin = DeviceMemoryPin(contentHashLow: 42, positionMS: 1_000,
                                  sequence: 3, isSpoken: false)
        XCTAssertEqual(Array(pin.encodedPayload[16..<20]), [0, 0, 0, 0])
        XCTAssertEqual(pin.flags, 0)
        XCTAssertEqual(DeviceMemoryPin.decode(payload: pin.encodedPayload), pin)
    }

    func testDecodeOnlyUsesBitZeroForSpokenFlag() {
        var payload = DeviceMemoryPin(contentHashLow: 9, positionMS: 10,
                                      sequence: 11, isSpoken: false)
            .encodedPayload
        payload[16] = 0x02
        let decoded = DeviceMemoryPin.decode(payload: payload)
        XCTAssertEqual(decoded?.isSpoken, false)
        XCTAssertEqual(decoded?.contentHashLow, 9)
        XCTAssertEqual(decoded?.positionMS, 10)
        XCTAssertEqual(decoded?.sequence, 11)

        payload[16] = 0x03
        XCTAssertEqual(DeviceMemoryPin.decode(payload: payload)?.isSpoken, true)
    }

    func testDecodeRejectsWrongPayloadLength() {
        XCTAssertNil(DeviceMemoryPin.decode(payload: []))
        XCTAssertNil(DeviceMemoryPin.decode(
            payload: [UInt8](repeating: 0, count: 19)))
        XCTAssertNil(DeviceMemoryPin.decode(
            payload: [UInt8](repeating: 0, count: 21)))
    }

    func testDevicePinCodableRoundTrips() throws {
        let pin = DeviceMemoryPin(contentHashLow: 123, positionMS: 4_567,
                                  sequence: 8, isSpoken: true)
        let data = try JSONEncoder().encode(pin)
        XCTAssertEqual(try JSONDecoder().decode(DeviceMemoryPin.self,
                                                from: data), pin)
    }

    // MARK: - MemoryPin display helpers

    func testFormattedTimestampUsesSharedLyricsFormatter() {
        let pin = samplePin(positionMS: 84_000)
        XCTAssertEqual(pin.formattedPosition, "1:24")
        XCTAssertEqual(pin.formattedTimestamp, "1:24")
        XCTAssertEqual(pin.formattedTime, "1:24")
        XCTAssertEqual(pin.formattedPosition,
                       DenPodLyrics.formatTimestamp(84_000))
        XCTAssertEqual(samplePin(positionMS: 0).formattedPosition, "0:00")
        XCTAssertEqual(samplePin(positionMS: 65_500).formattedPosition, "1:05")
    }

    func testMemoryPinIdentifierIsStable() {
        XCTAssertEqual(MemoryPin.identifier(contentHashLow: 5, positionMS: 100,
                                            sequence: 2),
                       "pin-5-100-2")
        XCTAssertEqual(MemoryPin.identifier(contentHashLow: 5, positionMS: 100,
                                            sequence: nil),
                       "pin-5-100")
    }

    // MARK: - store persistence

    func testDefaultBaseURLNamesMemoryPinsDirectory() {
        let url = MemoryPinStore.defaultBaseURL()
        XCTAssertEqual(url.lastPathComponent, "MemoryPins")
        XCTAssertEqual(url.deletingLastPathComponent().lastPathComponent,
                       "DenPod")
    }

    func testMissingFileLoadsEmptyAndAddPersistsAcrossInstances() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MemoryPinStore(baseURL: dir)
        XCTAssertEqual(store.pinsFileURL.lastPathComponent, "pins.json")
        XCTAssertTrue(store.loadAll().isEmpty)
        XCTAssertFalse(FileManager.default.fileExists(atPath: store.pinsFileURL.path))

        let first = samplePin(id: "p1", sequence: 1)
        let second = samplePin(id: "p2", positionMS: 120_000, sequence: 2,
                               spoken: true, caption: "chorus")
        try store.add(first)
        try store.add(second)

        XCTAssertEqual(store.loadAll(), [first, second])
        XCTAssertTrue(FileManager.default.fileExists(atPath: store.pinsFileURL.path))
        let reopened = MemoryPinStore(baseURL: dir)
        XCTAssertEqual(reopened.loadAll(), [first, second])
    }

    func testAddReplacesSameIdentifierInPlace() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MemoryPinStore(baseURL: dir)
        let first = samplePin(id: "p1", caption: "old")
        let other = samplePin(id: "p2")
        let replacement = samplePin(id: "p1", caption: "new")

        try store.add(first)
        try store.add(other)
        try store.add(replacement)

        XCTAssertEqual(store.loadAll(), [replacement, other])
    }

    func testUpdateCaptionPreservesEveryOtherField() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MemoryPinStore(baseURL: dir)
        let original = samplePin(id: "p1", positionMS: 90_000, sequence: 4,
                                 spoken: true, caption: nil,
                                 createdAt: 1_700_000_000)
        try store.add(original)

        try store.updateCaption(id: "p1", caption: "best line")
        let updated = try XCTUnwrap(store.loadAll().first)
        XCTAssertEqual(updated.caption, "best line")
        XCTAssertEqual(updated.id, original.id)
        XCTAssertEqual(updated.contentHashLow, original.contentHashLow)
        XCTAssertEqual(updated.trackTitle, original.trackTitle)
        XCTAssertEqual(updated.artist, original.artist)
        XCTAssertEqual(updated.album, original.album)
        XCTAssertEqual(updated.positionMS, original.positionMS)
        XCTAssertEqual(updated.sequence, original.sequence)
        XCTAssertEqual(updated.isSpoken, original.isSpoken)
        XCTAssertEqual(updated.createdAtUnixSeconds,
                       original.createdAtUnixSeconds)

        try store.updateCaption(id: "p1", caption: nil)
        XCTAssertNil(store.loadAll().first?.caption)
    }

    func testUpdateCaptionThrowsForMissingPin() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MemoryPinStore(baseURL: dir)
        XCTAssertThrowsError(try store.updateCaption(id: "absent",
                                                     caption: "x")) { error in
            XCTAssertEqual(error as? MemoryPinStoreError,
                           .pinNotFound("absent"))
        }
    }

    func testDeleteRemovesPinAndMissingIdentifierIsNoOp() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MemoryPinStore(baseURL: dir)
        let first = samplePin(id: "p1")
        let second = samplePin(id: "p2")
        try store.add(first)
        try store.add(second)

        try store.delete(id: "p1")
        XCTAssertEqual(store.loadAll(), [second])
        try store.delete(id: "does-not-exist")
        XCTAssertEqual(store.loadAll(), [second])
        try store.delete(id: "p2")
        XCTAssertTrue(store.loadAll().isEmpty)
    }

    func testCorruptJSONLoadsEmptyButWritesRefuseToClobber() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MemoryPinStore(baseURL: dir)
        let corrupt = Data("not json".utf8)
        try corrupt.write(to: store.pinsFileURL)

        // The safe load still reads a corrupt file as empty...
        XCTAssertTrue(store.loadAll().isEmpty)
        // ...but the strict load surfaces the corruption...
        XCTAssertThrowsError(try store.loadAllStrict()) { error in
            XCTAssertEqual(error as? MemoryPinStoreError,
                           .corruptFile(store.pinsFileURL))
        }
        // ...and every write refuses to overwrite the recoverable bytes.
        XCTAssertThrowsError(try store.add(samplePin(id: "fresh")))
        XCTAssertThrowsError(try store.updateCaption(id: "fresh", caption: "x"))
        XCTAssertThrowsError(try store.delete(id: "fresh"))
        XCTAssertThrowsError(try store.importDevicePins(
            [DeviceMemoryPin(contentHashLow: 1, positionMS: 1_000, sequence: 1)],
            resolveTrack: { _ in ("Track", "Artist", nil) }))
        XCTAssertEqual(try Data(contentsOf: store.pinsFileURL), corrupt)
    }

    // MARK: - device import

    func testImportResolvesTracksSkipsUnresolvedAndDeduplicates() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MemoryPinStore(baseURL: dir)

        let first = DeviceMemoryPin(contentHashLow: 100, positionMS: 1_000,
                                    sequence: 1, isSpoken: false)
        let second = DeviceMemoryPin(contentHashLow: 200, positionMS: 2_000,
                                     sequence: 2, isSpoken: true)
        let duplicate = first
        let unresolved = DeviceMemoryPin(contentHashLow: 300,
                                         positionMS: 3_000,
                                         sequence: 3)
        let laterPin = DeviceMemoryPin(contentHashLow: 100, positionMS: 1_000,
                                       sequence: 4)

        let resolve: (UInt64) -> (title: String, artist: String,
                                  album: String?)? = { hash in
            switch hash {
            case 100: return ("Dawn Chorus", "Boards of Canada", "Geogaddi")
            case 200: return ("Eden", "Talk Talk", nil)
            default: return nil
            }
        }

        let added = try store.importDevicePins(
            [first, second, duplicate, unresolved, laterPin],
            resolveTrack: resolve)
        XCTAssertEqual(added, 3)

        let pins = store.loadAll()
        XCTAssertEqual(pins.map(\.id), [
            "pin-100-1000-1", "pin-200-2000-2", "pin-100-1000-4"
        ])
        XCTAssertEqual(pins.map(\.trackTitle),
                       ["Dawn Chorus", "Eden", "Dawn Chorus"])
        XCTAssertEqual(pins.map(\.artist),
                       ["Boards of Canada", "Talk Talk", "Boards of Canada"])
        XCTAssertEqual(pins[0].album, "Geogaddi")
        XCTAssertNil(pins[1].album)
        XCTAssertEqual(pins.map(\.positionMS), [1_000, 2_000, 1_000])
        XCTAssertEqual(pins.map(\.sequence), [1, 2, 4])
        XCTAssertEqual(pins.map(\.isSpoken), [false, true, false])
        XCTAssertTrue(pins.allSatisfy { $0.caption == nil })
        XCTAssertTrue(pins.allSatisfy { $0.createdAtUnixSeconds > 0 })

        // Re-importing the same device record is a no-op.
        XCTAssertEqual(try store.importDevicePins(
            [first, second, duplicate, unresolved, laterPin],
            resolveTrack: resolve), 0)
        XCTAssertEqual(store.loadAll().count, 3)

        // A genuinely new sequence at the same position is a new pin.
        let next = DeviceMemoryPin(contentHashLow: 100, positionMS: 1_000,
                                   sequence: 5)
        XCTAssertEqual(try store.importDevicePins([next],
                                                  resolveTrack: resolve), 1)
        XCTAssertEqual(store.loadAll().count, 4)
    }

    func testImportDeduplicatesAgainstStoredPins() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MemoryPinStore(baseURL: dir)

        let existing = MemoryPin(
            id: "custom-id", contentHashLow: 500, trackTitle: "Manual",
            artist: "Person", album: nil, positionMS: 5_000,
            sequence: 5, isSpoken: false, caption: "keep me",
            createdAtUnixSeconds: 1_700_000_000)
        try store.add(existing)

        let duplicate = DeviceMemoryPin(contentHashLow: 500,
                                        positionMS: 5_000, sequence: 5)
        let noSequenceMatch = MemoryPin(
            id: "manual-no-sequence", contentHashLow: 600,
            trackTitle: "Manual", artist: "Person", album: nil,
            positionMS: 6_000, sequence: nil, isSpoken: false,
            caption: nil, createdAtUnixSeconds: 1_700_000_001)
        try store.add(noSequenceMatch)

        let newDevicePin = DeviceMemoryPin(contentHashLow: 600,
                                           positionMS: 6_000, sequence: 6)
        let resolve: (UInt64) -> (title: String, artist: String,
                                  album: String?)? = { _ in
            ("Track", "Artist", nil)
        }

        let added = try store.importDevicePins([duplicate, newDevicePin],
                                               resolveTrack: resolve)
        XCTAssertEqual(added, 1)
        let pins = store.loadAll()
        XCTAssertEqual(pins.count, 3)
        XCTAssertEqual(pins[0], existing)
        XCTAssertEqual(pins[2].sequence, 6)
    }

    func testImportEmptyDoesNotWrite() throws {
        let dir = try temporaryDirectory()
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MemoryPinStore(baseURL: dir)
        let added = try store.importDevicePins([]) { _ in
            ("Track", "Artist", nil)
        }
        XCTAssertEqual(added, 0)
        XCTAssertTrue(store.loadAll().isEmpty)
        XCTAssertFalse(FileManager.default.fileExists(atPath: store.pinsFileURL.path))
    }
}
