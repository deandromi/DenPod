// DenPod companion — the 0xDF/DNB1 bytes §8.8's prepare leaves behind (§9.2, §9.5).
//
// `diskutil partitionDisk` creates the 64 MiB DENSTATE gap as ordinary free
// space, which no DenPod reader recognises: the firmware finds the state log
// by MBR entry type `0xDF` (`DEN_STORAGE_TYPE_STATE`,
// `tools/qemu/den_ipod_qemu.py:90`) and opens it by the `DNB1` bank headers
// (`shared/services/state/den_state_log.h`). After partitioning, the helper
// therefore patches entry 1's type byte to `0xDF` and writes one empty bank
// header at each bank start. On a real Mac `partitionDisk` writes only
// entry 0 (the `0xAF` HFS+ volume) and leaves entries 1...3 zeroed, so an
// empty entry 1 is instead synthesised whole, immediately before the HFS+
// volume. The layout arithmetic lives here, pure, so a unit test can hold
// the exact bytes to account; the helper's runtime mirror is
// `StatePartitionPatch` in `DenPodHelper` (that target cannot import this
// library).

import Foundation

public enum StatePartitionLayout {

    public static let mbrBytes = 512
    public static let entryTableOffset = 446
    public static let entryBytes = 16
    /// DENBOOT is entry 0, DENSTATE entry 1, the JHFS+ music volume entry 2 —
    /// the order `prepare-new-device` passes to `partitionDisk`.
    public static let stateEntryIndex = 1
    public static let statePartitionType: UInt8 = 0xDF
    /// 128 MiB in 512-byte sectors: MBR + records + firmware live below it,
    /// and a synthesised DENSTATE entry must never start inside it.
    public static let minBootSectors: UInt32 = 262_144
    /// 64 MiB in 512-byte sectors (8-sector / 4 KiB aligned): DENSTATE.
    public static let stateSectors: UInt32 = 131_072
    public static let bankBytes = 32 * 1024 * 1024
    public static let emptyBankUsedBytes: UInt32 = 512

    /// Offset of the state entry's type byte, or nil for anything that is
    /// not a signed 512-byte MBR holding four entries.
    public static func stateTypeByteOffset(in mbr: [UInt8]) -> Int? {
        guard mbr.count >= mbrBytes,
              mbr[510] == 0x55, mbr[511] == 0xAA else { return nil }
        return entryTableOffset + stateEntryIndex * entryBytes + 4
    }

    private static func littleEndianUInt32(at offset: Int, in bytes: [UInt8]) -> UInt32 {
        UInt32(bytes[offset])
            | (UInt32(bytes[offset + 1]) << 8)
            | (UInt32(bytes[offset + 2]) << 16)
            | (UInt32(bytes[offset + 3]) << 24)
    }

    private static func writeLittleEndianUInt32(_ value: UInt32,
                                                into bytes: inout [UInt8],
                                                at offset: Int) {
        bytes[offset] = UInt8(truncatingIfNeeded: value)
        bytes[offset + 1] = UInt8(truncatingIfNeeded: value >> 8)
        bytes[offset + 2] = UInt8(truncatingIfNeeded: value >> 16)
        bytes[offset + 3] = UInt8(truncatingIfNeeded: value >> 24)
    }

    /// The MBR with entry 1 typed `0xDF`, or nil when the input is not an
    /// MBR, or when neither the legacy nor the synthesised shape fits.
    ///
    /// Legacy shape: entry 1 already carries a start LBA or a sector count,
    /// so only its type byte changes and every other byte is untouched.
    /// Real `diskutil` shape: `partitionDisk` wrote only entry 0 (`0xAF`
    /// HFS+), leaving entry 1 all zero, so the full 16-byte DENSTATE entry
    /// is synthesised in the free space immediately before that HFS+
    /// volume — 64 MiB ending at or before it, 8-sector aligned, and never
    /// starting below `minBootSectors`.
    public static func patchedMBR(_ mbr: Data) -> Data? {
        var bytes = [UInt8](mbr)
        guard let offset = stateTypeByteOffset(in: bytes) else { return nil }
        let entryStart = entryTableOffset + stateEntryIndex * entryBytes
        let startLBA = littleEndianUInt32(at: entryStart + 8, in: bytes)
        let sectorCount = littleEndianUInt32(at: entryStart + 12, in: bytes)
        if startLBA != 0 || sectorCount != 0 {
            bytes[offset] = statePartitionType
            return Data(bytes)
        }
        guard bytes[entryStart..<(entryStart + entryBytes)]
            .allSatisfy({ $0 == 0 }) else { return nil }

        var hfsStart: UInt32?
        for index in 0..<4 {
            let entry = entryTableOffset + index * entryBytes
            guard bytes[entry + 4] == 0xAF else { continue }
            guard littleEndianUInt32(at: entry + 12, in: bytes) > 0 else { continue }
            hfsStart = littleEndianUInt32(at: entry + 8, in: bytes)
            break
        }
        guard let hfsStart,
              hfsStart >= minBootSectors + stateSectors else { return nil }
        let stateStart = ((hfsStart - stateSectors) / 8) * 8
        guard stateStart >= minBootSectors,
              stateStart + stateSectors <= hfsStart else { return nil }

        bytes[entryStart] = 0x00
        bytes[entryStart + 1] = 0xFE
        bytes[entryStart + 2] = 0xFF
        bytes[entryStart + 3] = 0xFF
        bytes[entryStart + 4] = statePartitionType
        bytes[entryStart + 5] = 0xFE
        bytes[entryStart + 6] = 0xFF
        bytes[entryStart + 7] = 0xFF
        writeLittleEndianUInt32(stateStart, into: &bytes, at: entryStart + 8)
        writeLittleEndianUInt32(stateSectors, into: &bytes, at: entryStart + 12)
        return Data(bytes)
    }

    /// Entry 1's start LBA word, in whichever unit `diskutil` wrote the
    /// table (512-byte sectors for the MBR `partitionDisk` creates). The
    /// helper reads the same word back after patching, so the unit
    /// question never has to be answered here.
    public static func stateStartSector(in mbr: Data) -> UInt32? {
        let bytes = [UInt8](mbr)
        guard let offset = stateTypeByteOffset(in: bytes) else { return nil }
        let at = offset + 4 // start LBA follows the type byte
        return UInt32(bytes[at])
            | (UInt32(bytes[at + 1]) << 8)
            | (UInt32(bytes[at + 2]) << 16)
            | (UInt32(bytes[at + 3]) << 24)
    }

    /// One 512-byte sector holding a `DNB1` bank header for an empty log:
    /// bank 0 carries sequence 1 (the bank `den_state_log_format` opens),
    /// the untouched bank 1 sequence 0. The rest of the sector is the clean
    /// end the reader's scan stops at.
    public static func bankHeaderSector(sequence: UInt32) -> Data {
        var sector = [UInt8](repeating: 0, count: 512)
        let header = [UInt8](StateLogFormatter.encodeBankHeader(
            sequence: sequence, used: emptyBankUsedBytes))
        sector.replaceSubrange(0..<header.count, with: header)
        return Data(sector)
    }

    /// Both banks' empty headers, written at the state partition's start
    /// and at `start + bankBytes` (32 MiB) respectively.
    public static func emptyBankSectors() -> (bank0: Data, bank1: Data) {
        (bankHeaderSector(sequence: 1), bankHeaderSector(sequence: 0))
    }
}
