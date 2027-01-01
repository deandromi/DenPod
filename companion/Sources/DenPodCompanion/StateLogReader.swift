// DenPod companion — §9.5's state partition, read as the device wrote it.
//
// The partition is an append-only log of two banks, and `shared/services/state`
// owns every byte of it. This file is the companion's reader of the same
// contract, not a second format:
//
//   * `den_state_log.h` fixes the partition at 64 MB: two 32 MB banks, a 20-byte
//     bank header and record frames from `bank + 512`.
//   * `den_state_log.c` fixes what "valid" means: the header magic `DNB1` and its
//     CRC over bytes `0..<16`; the frame magic `DNS1`, a length no larger than
//     `DEN_STATE_MAX_PAYLOAD`, and a CRC that starts over the frame's first 16
//     bytes and is then chained through the payload.
//   * `den_prefs.c` fixes what the payloads mean: resume (type 2), failure
//     (type 4), scrobble (type 5) and pin (type 8), all little-endian at fixed
//     offsets.
//
// Three rules make a device partition readable after a power cut:
//
//  1. **The newer bank wins.** A bank header is valid only if its CRC matches,
//     and the valid bank with the higher `sequence` is the active one. An
//     interrupted compaction leaves the old bank's header valid too; the newer
//     sequence is the commit.
//  2. **The valid prefix is the log.** A zero magic is the clean end; a bad
//     magic, an impossible length, a short read or a failed CRC ends the scan.
//     Records before that point are a readable prefix and a torn tail after it
//     is simply not there (§9.5's first two promises).
//  3. **The live set is the last record for each `(type, key)`.** Compaction
//     rewrites exactly that set, so a reader that wants the current state keeps
//     the latest record it saw per frame key instead of replaying every append.
//
// Pins are the one module with its own supersession rule (`prefs_visit_pin`
// and `den_prefs_load_pins` in `den_prefs.c`): a pin record counts only when
// its payload hash and sequence are non-zero and its frame key equals
// `(sequence - 1) mod 64` (`DEN_PREFS_PIN_RING_SLOTS`), a ring slot is
// replaced only by a strictly newer sequence, and the live set is the window
// of the `min(newest, 64)` most recent sequences whose slot still holds
// exactly that sequence. This reader mirrors all three, so invalid, sparse,
// foreign or out-of-order records resolve exactly as the device resolves them.
//
// The file is streamed, never loaded: a 64 MB partition costs two 20-byte header
// reads and then one frame at a time. A 32 MB `Data` argument is already in
// memory, so the memory path indexes it without making a second copy.

import Foundation

/// One valid scrobble record from the active bank, after the log's live-set rule
/// has chosen the latest record for its 32-slot ring key.
///
/// The fields are `den_prefs_scrobble_record`'s, and the sequence is the
/// device's own 1-based counter. The ring key is not exposed: it is
/// `(sequence - 1) mod 32` and the sequence already carries that identity.
public struct StateLogScrobble: Equatable, Sendable {
    public let contentHash: UInt64
    public let playedMS: UInt32
    public let durationMS: UInt32
    public let sequence: UInt32
    public let flags: UInt32

    public init(contentHash: UInt64, playedMS: UInt32, durationMS: UInt32,
                sequence: UInt32, flags: UInt32) {
        self.contentHash = contentHash
        self.playedMS = playedMS
        self.durationMS = durationMS
        self.sequence = sequence
        self.flags = flags
    }
}

/// The last failure the device logged, from `den_prefs_failure_record`.
public struct StateLogFailure: Equatable, Sendable {
    public let source: UInt16
    public let code: UInt16
    public let detail: UInt32
    public let context: UInt64

    public init(source: UInt16, code: UInt16, detail: UInt32, context: UInt64) {
        self.source = source
        self.code = code
        self.detail = detail
        self.context = context
    }
}

/// What one read of the state partition found.
public struct StateLogSnapshot: Equatable, Sendable {
    /// The active bank's index: 0 for the first 32 MB, 1 for the second.
    public let activeBank: Int
    /// The active bank's generation. The bank with the higher sequence won.
    public let sequence: UInt32
    /// Every valid frame in the active bank's prefix, including superseded
    /// records. The live sets below are smaller; this is how much log was read.
    public let rawRecordCount: Int
    /// The live resume position for each 64-bit content hash. A resume record's
    /// frame key is the hash's low 32 bits and its payload carries the high 32,
    /// because §9.5's frame key is 32 bits.
    public let resumes: [UInt64: UInt32]
    /// The last failure record in log order, or nil when the device logged none.
    public let lastFailure: StateLogFailure?
    /// The live 32-slot scrobble ring, sorted by sequence ascending.
    public let scrobbles: [StateLogScrobble]
    /// The live pin ring, sorted by sequence ascending: the window of the
    /// `min(newest, 64)` most recent pin sequences whose 64-slot ring slot
    /// still holds exactly that sequence, exactly as `den_prefs_load_pins`
    /// returns them. A record with a zero hash, a zero sequence, or a frame
    /// key that is not `(sequence - 1) mod 64` is not a pin and never appears
    /// here, and an older record never replaces a newer one in its slot.
    public let pins: [DeviceMemoryPin]
    /// The device's On-the-Go playlist (state-log type 10, key 1): the
    /// content-hash low words in play order, resolved exactly as
    /// `den_prefs_load_otg` in `firmware/den_prefs_otg.c` resolves them.
    /// Empty when the device never saved an On-the-Go record, and also empty
    /// when its last record was refused by `decodeOnTheGoPayload` — the C
    /// visitor resets its status on every On-the-Go record, so a refused
    /// last record fails the load rather than leaving an older list in place.
    public let onTheGoHashes: [UInt64]
    /// The volume-limit level the device last logged (state-log type 1,
    /// key 5 — `DEN_PREFS_TYPE_SETTING` / `DEN_PREFS_KEY_VOLUME_LIMIT`): the
    /// one-byte payload `den_prefs_save_byte` wrote, decoded as a
    /// `DeviceSettings.VolumeLimitLevel` so a 60%/70%/80%/85%/90% cap set on
    /// the iPod survives the read exactly. Nil when the device never logged
    /// the setting, when its last record carried a different payload length
    /// (ignored, exactly as `prefs_visit_byte` in `firmware/den_prefs.c`
    /// ignores it), or when the last byte was outside the six levels.
    public let volumeLimitLevel: DeviceSettings.VolumeLimitLevel?

    public init(activeBank: Int, sequence: UInt32, rawRecordCount: Int,
                resumes: [UInt64: UInt32], lastFailure: StateLogFailure?,
                scrobbles: [StateLogScrobble],
                pins: [DeviceMemoryPin] = [],
                onTheGoHashes: [UInt64] = [],
                volumeLimitLevel: DeviceSettings.VolumeLimitLevel? = nil) {
        self.activeBank = activeBank
        self.sequence = sequence
        self.rawRecordCount = rawRecordCount
        self.resumes = resumes
        self.lastFailure = lastFailure
        self.scrobbles = scrobbles
        self.pins = pins
        self.onTheGoHashes = onTheGoHashes
        self.volumeLimitLevel = volumeLimitLevel
    }
}

/// Why a state partition could not be read.
public enum StateLogReaderError: Error, Equatable, LocalizedError {
    /// Neither bank header had the magic, the version and a matching CRC.
    case corruptPartition
    /// The file cannot hold two banks.
    case fileTooSmall
    /// The file or medium refused a read.
    case unreadable

    public var errorDescription: String? {
        switch self {
        case .corruptPartition:
            return "neither state bank header is valid"
        case .fileTooSmall:
            return "the state partition is shorter than its two banks"
        case .unreadable:
            return "the state partition could not be read"
        }
    }
}

/// Reads §9.5's state partition without writing it.
public enum StateLogReader {

    // `den_state_log.h`'s constants. They are a compatibility promise: the
    // device writes this partition and the companion reads it.
    public static let partitionBytes = 64 * 1024 * 1024
    public static let bankBytes = 32 * 1024 * 1024
    public static let bankCount = 2
    public static let bankHeaderBytes = 20
    public static let frameHeaderBytes = 20
    public static let frameAreaOffset = 512
    public static let maxPayloadBytes = 1024

    /// `DEN_PREFS_PIN_RING_SLOTS`: the firmware's pin ring has 64 slots, and a
    /// pin record is valid only when its frame key is `(sequence - 1) mod 64`.
    public static let pinRingSlots: UInt32 = 64

    /// `DEN_PREFS_TYPE_OTG` / `DEN_PREFS_KEY_OTG` from `firmware/den_prefs.h`
    /// and `firmware/den_prefs_otg.h`: the On-the-Go playlist is one atomic
    /// record, type 10, key 1.
    public static let onTheGoRecordType: UInt16 = 10
    public static let onTheGoRecordKey: UInt32 = 1
    /// `DEN_PREFS_TYPE_SETTING` / `DEN_PREFS_KEY_VOLUME_LIMIT` from
    /// `firmware/den_prefs.h`: the volume limit is a one-byte setting record,
    /// type 1, key 5, written by `den_prefs_save_volume_limit` through
    /// `den_prefs_save_byte`.
    public static let volumeLimitRecordType: UInt16 = 1
    public static let volumeLimitRecordKey: UInt32 = 5
    /// `DEN_PREFS_OTG_HEADER_BYTES`: u32 version, u16 count, u16 reserved.
    public static let onTheGoHeaderBytes = 8
    /// `DEN_PREFS_OTG_MAX_TRACKS`: at most 120 hashes (968 bytes) ride in the
    /// single record.
    public static let onTheGoMaxTracks = 120
    static let onTheGoVersion: UInt32 = 1

    static let bankMagic: UInt32 = 0x3142_4E44 // "DNB1" little-endian
    static let frameMagic: UInt32 = 0x3153_4E44 // "DNS1" little-endian
    static let bankVersion: UInt16 = 1

    /// Read the state partition at `url`.
    ///
    /// `bankSize` exists for the suite: a formatted test image is two small
    /// banks, and the arithmetic is the same at every size. The default is
    /// `DEN_STATE_BANK_BYTES`, 32 MB, so the partition is 64 MB.
    public static func read(from url: URL,
                            bankSize: Int = 32 * 1024 * 1024) throws
        -> StateLogSnapshot {
        precondition(bankSize >= frameAreaOffset + frameHeaderBytes,
                     "a bank must hold its header and at least one frame header")
        precondition(bankSize <= Int(UInt32.max),
                     "the bank's used field is a u32")
        let handle: FileHandle
        do {
            handle = try FileHandle(forReadingFrom: url)
        } catch {
            throw StateLogReaderError.unreadable
        }
        defer { try? handle.close() }

        let size: UInt64
        do {
            size = try handle.seekToEnd()
        } catch {
            throw StateLogReaderError.unreadable
        }
        guard size >= UInt64(bankSize) * UInt64(bankCount) else {
            throw StateLogReaderError.fileTooSmall
        }
        return try read(source: .file(handle), bankSize: bankSize)
    }

    /// Read a partition already held as bytes. The bytes are not copied; every
    /// offset is relative to the data's own start index.
    public static func read(data: Data,
                            bankSize: Int = 32 * 1024 * 1024) throws
        -> StateLogSnapshot {
        precondition(bankSize >= frameAreaOffset + frameHeaderBytes,
                     "a bank must hold its header and at least one frame header")
        precondition(bankSize <= Int(UInt32.max),
                     "the bank's used field is a u32")
        guard data.count >= bankSize * bankCount else {
            throw StateLogReaderError.fileTooSmall
        }
        return try read(source: .memory(data), bankSize: bankSize)
    }

    // MARK: - the On-the-Go record (type 10, key 1)

    /// Decode one On-the-Go payload exactly as `otg_visit` in
    /// `firmware/den_prefs_otg.c` validates it:
    ///
    ///   * at least the 8-byte header, with the little-endian `u32` version
    ///     at offset 0 equal to 1 and the little-endian `u16` reserved field
    ///     at offset 6 equal to zero;
    ///   * the little-endian `u16` count at offset 4 at most 120, and a
    ///     payload length of exactly `8 + count * 8` (968 bytes at most) —
    ///     a truncated or padded payload is refused, not clamped;
    ///   * `count` little-endian `u64` content hashes from offset 8, in play
    ///     order, none of them zero.
    ///
    /// Returns nil when any rule fails: the record is refused. An empty list
    /// is the valid 8-byte header with count zero.
    public static func decodeOnTheGoPayload(_ payload: [UInt8]) -> [UInt64]? {
        guard payload.count >= onTheGoHeaderBytes,
              u32(payload, 0) == onTheGoVersion,
              u16(payload, 6) == 0
        else { return nil }
        let count = Int(u16(payload, 4))
        guard count <= onTheGoMaxTracks,
              payload.count == onTheGoHeaderBytes + count * 8
        else { return nil }
        var hashes: [UInt64] = []
        hashes.reserveCapacity(count)
        for index in 0..<count {
            let hash = u64(payload, onTheGoHeaderBytes + index * 8)
            guard hash != 0 else { return nil }
            hashes.append(hash)
        }
        return hashes
    }

    // MARK: - the walk

    private static func read(source: Source, bankSize: Int) throws
        -> StateLogSnapshot {
        let headers = [try bankHeader(source: source, bank: 0, bankSize: bankSize),
                       try bankHeader(source: source, bank: 1, bankSize: bankSize)]
            .compactMap { $0 }
        guard let first = headers.first else {
            throw StateLogReaderError.corruptPartition
        }
        // `den_state_log_open` chooses the first valid bank and replaces it only
        // for a strictly higher sequence, so a tie keeps bank 0.
        var chosen = first
        for header in headers.dropFirst() where header.sequence > chosen.sequence {
            chosen = header
        }

        let scan = try scan(source: source, bank: chosen.index,
                            bankSize: bankSize)
        return StateLogSnapshot(activeBank: chosen.index,
                                sequence: chosen.sequence,
                                rawRecordCount: scan.rawRecordCount,
                                resumes: scan.resumes,
                                lastFailure: scan.lastFailure,
                                scrobbles: scan.scrobbles,
                                pins: scan.pins,
                                onTheGoHashes: scan.onTheGoHashes,
                                volumeLimitLevel: scan.volumeLimitLevel)
    }

    private struct BankHeader {
        let index: Int
        let sequence: UInt32
        let used: UInt32
    }

    /// One bank header, or nil when any of `den_header_read`'s conditions fail.
    /// `used` is a hint on the device — `open` scans and never trusts it — but a
    /// header whose `used` is outside the bank is not a header the device wrote.
    private static func bankHeader(source: Source, bank: Int, bankSize: Int) throws
        -> BankHeader? {
        let data = try source.read(at: bank * bankSize, length: bankHeaderBytes)
        guard data.count == bankHeaderBytes else { return nil }
        let bytes = [UInt8](data)
        guard u32(bytes, 0) == bankMagic,
              u16(bytes, 4) == bankVersion,
              u32(bytes, 16) == RecordCRC32C.checksum(bytes[0..<16]) else {
            return nil
        }
        let used = u32(bytes, 12)
        guard used >= UInt32(frameAreaOffset), used <= UInt32(bankSize) else {
            return nil
        }
        return BankHeader(index: bank, sequence: u32(bytes, 8), used: used)
    }

    private struct ScanResult {
        var rawRecordCount = 0
        var resumes: [UInt64: UInt32] = [:]
        var lastFailure: StateLogFailure?
        var scrobbles: [StateLogScrobble] = []
        var pins: [DeviceMemoryPin] = []
        var onTheGoHashes: [UInt64] = []
        var volumeLimitLevel: DeviceSettings.VolumeLimitLevel?
    }

    private struct LiveResume {
        let order: Int
        let hash: UInt64
        let elapsed: UInt32
    }

    private struct LiveFailure {
        let order: Int
        let failure: StateLogFailure
    }

    private struct LiveScrobble {
        let order: Int
        let scrobble: StateLogScrobble
    }

    private struct LivePin {
        let order: Int
        let pin: DeviceMemoryPin
    }

    private static func scan(source: Source, bank: Int, bankSize: Int) throws
        -> ScanResult {
        let bankOffset = bank * bankSize
        var offset = frameAreaOffset
        var rawRecordCount = 0
        var resumeLive: [UInt32: LiveResume] = [:]
        var failureLive: [UInt32: LiveFailure] = [:]
        var scrobbleLive: [UInt32: LiveScrobble] = [:]
        var pinLive: [UInt32: LivePin] = [:]
        var newestPinSequence: UInt32 = 0
        var onTheGoHashes: [UInt64] = []
        var volumeLimitLevel: DeviceSettings.VolumeLimitLevel?

        while offset + frameHeaderBytes <= bankSize {
            let headerData = try source.read(at: bankOffset + offset,
                                            length: frameHeaderBytes)
            guard headerData.count == frameHeaderBytes else { break }
            let header = [UInt8](headerData)
            let magic = u32(header, 0)

            // The clean end, and the two refusals that make a torn tail stop
            // rather than turn into a record. `den_frame_read` treats all three
            // as FRAME_END and so does this walk.
            if magic == 0 { break }
            guard magic == frameMagic else { break }

            let type = u16(header, 4)
            let key = u32(header, 8)
            let length = u32(header, 12)
            guard length <= UInt32(maxPayloadBytes),
                  Int(length) <= bankSize - offset - frameHeaderBytes else {
                break
            }

            let payloadData = try source.read(
                at: bankOffset + offset + frameHeaderBytes, length: Int(length))
            // A short payload is the file ending inside a frame: the record is
            // torn, and the prefix in front of it is still the log.
            guard payloadData.count == Int(length) else { break }
            let payload = [UInt8](payloadData)

            // The stored CRC is computed over the first 16 header bytes and then
            // chained through the payload — not over the header with the CRC
            // field zeroed. `den_state_log_append` computes it in that order and
            // `den_frame_read` verifies it the same way.
            let prefixCRC = RecordCRC32C.checksum(header[0..<16])
            let computed = RecordCRC32C.checksum(payload, seed: prefixCRC)
            guard computed == u32(header, 16) else { break }

            rawRecordCount += 1
            let order = rawRecordCount
            decode(type: type, key: key, payload: payload, order: order,
                   resumeLive: &resumeLive, failureLive: &failureLive,
                   scrobbleLive: &scrobbleLive, pinLive: &pinLive,
                   newestPinSequence: &newestPinSequence,
                   onTheGoHashes: &onTheGoHashes,
                   volumeLimitLevel: &volumeLimitLevel)
            offset += frameHeaderBytes + Int(length)
        }

        var result = ScanResult()
        result.rawRecordCount = rawRecordCount
        result.onTheGoHashes = onTheGoHashes
        result.volumeLimitLevel = volumeLimitLevel

        for live in resumeLive.values {
            result.resumes[live.hash] = live.elapsed
        }

        result.lastFailure = failureLive.values
            .max { $0.order < $1.order }?.failure

        result.scrobbles = scrobbleLive.values
            .sorted {
                if $0.scrobble.sequence != $1.scrobble.sequence {
                    return $0.scrobble.sequence < $1.scrobble.sequence
                }
                return $0.order < $1.order
            }
            .map(\.scrobble)

        // `den_prefs_load_pins` emits the live window: the min(newest, 64)
        // most recent sequence numbers, and only when the ring slot still
        // holds exactly that sequence. The loop walks sequences ascending, so
        // the result is already sorted by sequence.
        if newestPinSequence > 0 {
            let live = Int(min(newestPinSequence, pinRingSlots))
            var pins: [DeviceMemoryPin] = []
            for index in 0..<live {
                let sequence = newestPinSequence - UInt32(live - 1 - index)
                let key = (sequence - 1) & (pinRingSlots - 1)
                if let livePin = pinLive[key], livePin.pin.sequence == sequence {
                    pins.append(livePin.pin)
                }
            }
            result.pins = pins
        }

        return result
    }

    /// The payload's meaning, from `den_prefs.c`. A known type with the wrong
    /// payload length is ignored, exactly as `prefs_visit` ignores it: it does
    /// not erase the last record the module could read. Pins add `prefs_visit_pin`'s
    /// own validation and newer-sequence-wins supersession on top.
    private static func decode(type: UInt16, key: UInt32, payload: [UInt8],
                               order: Int,
                               resumeLive: inout [UInt32: LiveResume],
                               failureLive: inout [UInt32: LiveFailure],
                               scrobbleLive: inout [UInt32: LiveScrobble],
                               pinLive: inout [UInt32: LivePin],
                               newestPinSequence: inout UInt32,
                               onTheGoHashes: inout [UInt64],
                               volumeLimitLevel: inout DeviceSettings.VolumeLimitLevel?) {
        switch type {
        case 2 where payload.count == 12: // DEN_PREFS_TYPE_RESUME
            let high = u32(payload, 0)
            let fullHash = UInt64(key) | (UInt64(high) << 32)
            resumeLive[key] = LiveResume(order: order,
                                         hash: fullHash,
                                         elapsed: u32(payload, 4))
        case 4 where payload.count == 16: // DEN_PREFS_TYPE_FAILURE
            failureLive[key] = LiveFailure(
                order: order,
                failure: StateLogFailure(source: u16(payload, 0),
                                         code: u16(payload, 2),
                                         detail: u32(payload, 4),
                                         context: u64(payload, 8)))
        case 5 where payload.count == 24: // DEN_PREFS_TYPE_SCROBBLE
            scrobbleLive[key] = LiveScrobble(
                order: order,
                scrobble: StateLogScrobble(contentHash: u64(payload, 0),
                                           playedMS: u32(payload, 8),
                                           durationMS: u32(payload, 12),
                                           sequence: u32(payload, 16),
                                           flags: u32(payload, 20)))
        case DeviceMemoryPin.stateLogRecordType: // DEN_PREFS_TYPE_PIN
            // `prefs_visit_pin`: a pin record counts only when its hash and
            // sequence are non-zero and its frame key is exactly
            // (sequence - 1) mod DEN_PREFS_PIN_RING_SLOTS (64). Anything else
            // — foreign, sparse or corrupt — is ignored, not stored. The
            // sequence check comes first so `sequence - 1` never underflows.
            guard let pin = DeviceMemoryPin.decode(payload: payload),
                  pin.contentHashLow != 0,
                  pin.sequence != 0,
                  key == ((pin.sequence - 1) & (pinRingSlots - 1))
            else { break }
            if pin.sequence > newestPinSequence {
                newestPinSequence = pin.sequence
            }
            // Newer sequence wins: an older or equal record never replaces
            // the slot, exactly as `sequence > scan->slots[key].sequence`.
            if let existing = pinLive[key], existing.pin.sequence >= pin.sequence {
                break
            }
            pinLive[key] = LivePin(order: order, pin: pin)
        case 10 where key == 1: // DEN_PREFS_TYPE_OTG, DEN_PREFS_KEY_OTG
            // `otg_visit` in firmware/den_prefs_otg.c: every On-the-Go record
            // replaces the last one (the log's live-set rule for this
            // (type, key)), and a record that fails validation refuses the
            // load rather than leaving an older list in place — the visitor
            // resets its status before validating — so a refused record
            // clears the hashes here too. Records of other keys or types are
            // not On-the-Go and never touch this list.
            onTheGoHashes = decodeOnTheGoPayload(payload) ?? []
        case volumeLimitRecordType where key == volumeLimitRecordKey:
            // `prefs_visit_byte` in firmware/den_prefs.c: a setting record
            // counts only when its payload is exactly one byte, and the last
            // such record wins — the same live-set rule the device's own
            // `den_prefs_load_byte` applies. The byte is the level
            // `den_prefs_save_volume_limit` wrote; outside the six levels it
            // decodes to nil rather than a guessed cap.
            guard payload.count == 1 else { break }
            volumeLimitLevel = DeviceSettings.VolumeLimitLevel(rawValue: payload[0])
        default:
            break
        }
    }

    // MARK: - scrobbles as the network client's entries

    /// Turn the live scrobble ring into `ScrobbleEntry` values for the opt-in
    /// scrobble client, and return the watermark the caller stores.
    ///
    /// A scrobble record carries no wall-clock time — only the device's
    /// sequence. Timestamps are therefore synthesised at sync time: the oldest
    /// entry being sent is `baseTimestamp`, and each later entry is one second
    /// after the one before. That keeps the sequence order a listener saw and
    /// never claims a play happened at a time the device did not record.
    ///
    /// A record is skipped when it is at or below `afterSequence`, when the
    /// device marked it spoken (`flags & 1`), or when no index record with its
    /// low 64-bit content hash exists. Skipped records still advance the
    /// returned watermark: replaying a spoken track or a track missing from the
    /// index on every sync would be an infinite queue.
    ///
    /// The hash comparison is `DenPodIndexTrack.contentHashLow`: the low eight
    /// bytes of the SHA-256 digest, digest byte 0 least significant. That is the
    /// same value `den_index` stores and the device's resume record uses, so the
    /// two ends match without a second hash.
    public static func scrobbleEntries(
        from snapshot: StateLogSnapshot,
        indexTracks: [DenPodIndexTrack],
        afterSequence: UInt32 = 0,
        baseTimestamp: UInt64 = UInt64(Date().timeIntervalSince1970)
    ) -> (entries: [ScrobbleEntry], maxSequence: UInt32) {
        var tracksByHash: [UInt64: DenPodIndexTrack] = [:]
        tracksByHash.reserveCapacity(indexTracks.count)
        for track in indexTracks {
            tracksByHash[track.contentHashLow] = track
        }

        var entries: [ScrobbleEntry] = []
        var maxSequence = afterSequence
        var timestampOffset: UInt64 = 0

        for scrobble in snapshot.scrobbles {
            if scrobble.sequence > maxSequence {
                maxSequence = scrobble.sequence
            }
            guard scrobble.sequence > afterSequence else { continue }
            guard scrobble.flags & 1 == 0 else { continue }
            guard let track = tracksByHash[scrobble.contentHash],
                  !track.artist.isEmpty, !track.title.isEmpty else {
                continue
            }

            entries.append(ScrobbleEntry(
                artist: track.artist,
                track: track.title,
                album: track.album.isEmpty ? nil : track.album,
                playedAtUnixSeconds: baseTimestamp + timestampOffset,
                sequence: scrobble.sequence))
            timestampOffset += 1
        }

        return (entries, maxSequence)
    }

    // MARK: - little-endian access

    static func u16(_ bytes: [UInt8], _ offset: Int) -> UInt16 {
        UInt16(bytes[offset]) | (UInt16(bytes[offset + 1]) << 8)
    }

    static func u32(_ bytes: [UInt8], _ offset: Int) -> UInt32 {
        UInt32(u16(bytes, offset)) | (UInt32(u16(bytes, offset + 2)) << 16)
    }

    static func u64(_ bytes: [UInt8], _ offset: Int) -> UInt64 {
        UInt64(u32(bytes, offset)) | (UInt64(u32(bytes, offset + 4)) << 32)
    }
}

/// Writes the state partition's bytes. The device writes the partition; this is
/// the suite's formatter and the app's way to make a test image, and it exists
/// so a fixture and the reader cannot drift: one file spells every offset.
public enum StateLogFormatter {
    public static let bankMagic: UInt32 = StateLogReader.bankMagic
    public static let frameMagic: UInt32 = StateLogReader.frameMagic
    public static let bankVersion: UInt16 = StateLogReader.bankVersion
    public static let bankHeaderBytes = StateLogReader.bankHeaderBytes
    public static let frameHeaderBytes = StateLogReader.frameHeaderBytes
    public static let frameAreaOffset = StateLogReader.frameAreaOffset

    /// The 20-byte bank header: magic, version, reserved, sequence, used, and the
    /// CRC over its own first 16 bytes.
    public static func encodeBankHeader(sequence: UInt32, used: UInt32) -> Data {
        var header = [UInt8](repeating: 0, count: bankHeaderBytes)
        RecordBytes.put(bankMagic, into: &header, at: 0)
        RecordBytes.put(bankVersion, into: &header, at: 4)
        RecordBytes.put(UInt16(0), into: &header, at: 6)
        RecordBytes.put(sequence, into: &header, at: 8)
        RecordBytes.put(used, into: &header, at: 12)
        RecordBytes.put(RecordCRC32C.checksum(header[0..<16]),
                        into: &header, at: 16)
        return Data(header)
    }

    /// One 20-byte frame header followed by its payload. The frame's flags field
    /// is zero: `den_state_log_append` has no flags argument and neither does
    /// this encoder.
    public static func encodeFrame(type: UInt16, key: UInt32,
                                   payload: Data) -> Data {
        var header = [UInt8](repeating: 0, count: frameHeaderBytes)
        RecordBytes.put(frameMagic, into: &header, at: 0)
        RecordBytes.put(type, into: &header, at: 4)
        RecordBytes.put(UInt16(0), into: &header, at: 6)
        RecordBytes.put(key, into: &header, at: 8)
        RecordBytes.put(UInt32(payload.count), into: &header, at: 12)
        let prefix = RecordCRC32C.checksum(header[0..<16])
        RecordBytes.put(RecordCRC32C.checksum(payload, seed: prefix),
                        into: &header, at: 16)

        var frame = Data(header)
        frame.append(payload)
        return frame
    }

    /// A complete two-bank partition. `bank1Sequence == nil` writes the
    /// sequence-zero header `den_state_log_format` writes for the empty bank, so
    /// a partition with only bank 0 supplied still selects bank 0 exactly as the
    /// device's first format does.
    public static func encodePartition(
        bank0Sequence: UInt32 = 1,
        bank0Frames: [(type: UInt16, key: UInt32, payload: Data)] = [],
        bank1Sequence: UInt32? = nil,
        bank1Frames: [(type: UInt16, key: UInt32, payload: Data)] = [],
        bankSize: Int = 65536
    ) -> Data {
        precondition(bankSize >= frameAreaOffset + frameHeaderBytes,
                     "a bank must hold its header and at least one frame header")
        precondition(bankSize <= Int(UInt32.max),
                     "the bank's used field is a u32")
        var partition = Data()
        partition.append(encodeBank(sequence: bank0Sequence,
                                    frames: bank0Frames,
                                    bankSize: bankSize))
        partition.append(encodeBank(sequence: bank1Sequence ?? 0,
                                    frames: bank1Frames,
                                    bankSize: bankSize))
        return partition
    }

    private static func encodeBank(
        sequence: UInt32,
        frames: [(type: UInt16, key: UInt32, payload: Data)],
        bankSize: Int
    ) -> Data {
        var frameArea = Data()
        for frame in frames {
            frameArea.append(encodeFrame(type: frame.type, key: frame.key,
                                         payload: frame.payload))
        }
        let used = frameAreaOffset + frameArea.count
        precondition(used <= bankSize, "the frames do not fit in one bank")

        var bank = [UInt8](repeating: 0, count: bankSize)
        let header = [UInt8](encodeBankHeader(sequence: sequence,
                                              used: UInt32(used)))
        bank.replaceSubrange(0..<bankHeaderBytes, with: header)
        if !frameArea.isEmpty {
            bank.replaceSubrange(frameAreaOffset..<used,
                                 with: [UInt8](frameArea))
        }
        return Data(bank)
    }
}

// MARK: - the medium

/// One read of a byte range. The file case seeks and reads; the memory case
/// slices the `Data` it was given. A short answer is never an error: it is the
/// end of the bytes, which the scan treats as the end of the valid prefix.
private enum Source {
    case memory(Data)
    case file(FileHandle)

    func read(at offset: Int, length: Int) throws -> Data {
        guard offset >= 0, length >= 0 else { return Data() }
        switch self {
        case .memory(let data):
            guard offset <= data.count, length <= data.count - offset else {
                return Data()
            }
            let start = data.startIndex + offset
            return Data(data[start..<(start + length)])
        case .file(let handle):
            do {
                try handle.seek(toOffset: UInt64(offset))
                return try handle.read(upToCount: length) ?? Data()
            } catch {
                throw StateLogReaderError.unreadable
            }
        }
    }
}
