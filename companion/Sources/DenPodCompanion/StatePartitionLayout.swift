// DenPod companion — the 0xDF/DNB1 bytes §8.8's prepare leaves behind (§9.2, §9.5).
//
// `diskutil partitionDisk` creates the 64 MiB DENSTATE gap as ordinary free
// space, which no DenPod reader recognises: the firmware finds the state log
// by MBR entry type `0xDF` (`DEN_STORAGE_TYPE_STATE`,
// `tools/qemu/den_ipod_qemu.py:90`) and opens it by the `DNB1` bank headers
// (`shared/services/state/den_state_log.h`). After partitioning, the helper
// therefore patches entry 1's type byte to `0xDF` and writes one empty bank
// header at each bank start. The layout arithmetic lives here, pure, so a
// unit test can hold the exact bytes to account; the helper's runtime mirror
// is `StatePartitionPatch` in `DenPodHelper` (that target cannot import this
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
    public static let bankBytes = 32 * 1024 * 1024
    public static let emptyBankUsedBytes: UInt32 = 512

    /// Offset of the state entry's type byte, or nil for anything that is
    /// not a signed 512-byte MBR holding four entries.
    public static func stateTypeByteOffset(in mbr: [UInt8]) -> Int? {
        guard mbr.count >= mbrBytes,
              mbr[510] == 0x55, mbr[511] == 0xAA else { return nil }
        return entryTableOffset + stateEntryIndex * entryBytes + 4
    }

    /// The MBR with entry 1's type set to `0xDF` and every other byte
    /// untouched, or nil when the input is not an MBR.
    public static func patchedMBR(_ mbr: Data) -> Data? {
        var bytes = [UInt8](mbr)
        guard let offset = stateTypeByteOffset(in: bytes) else { return nil }
        bytes[offset] = statePartitionType
        return Data(bytes)
    }

    /// Entry 1's start LBA word, in whichever unit `diskutil` wrote the
    /// table (512-byte sectors for the MBR `partitionDisk` creates). The
    /// helper reads the same word back after patching only the type byte,
    /// so the unit question never has to be answered here.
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
