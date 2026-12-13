// DenPod companion — §7.8's firmware-part verification, in one place.
//
// `UpdatesAndRepairView.verifyFirmwarePart(at:against:)` is the preserved
// internal hook the install wizard and the suites call; it forwards here.
// The check itself is unchanged: a `DENPUPD1` dual-slot package verifies as
// a package, otherwise the `.part` must carry a `DENPBOOT` record whose
// board, slot, length and payload SHA-256 all match the release manifest.

import CryptoKit
import Foundation
import DenPodCompanion

enum FirmwareVerification {

    /// Which manifest a verification runs against. A bundled file is
    /// verified against the bundled manifest first, so an online feed that
    /// has drifted ahead of this build never blocks the image this build
    /// actually ships; any other file prefers the active (feed) manifest.
    static func preferredManifest(bundled: UpdateManifest?,
                                  active: UpdateManifest?,
                                  isBundledFile: Bool) -> UpdateManifest? {
        if isBundledFile {
            return bundled ?? active
        }
        return active ?? bundled
    }

    static func verifyFirmwarePart(at partURL: URL,
                                   against manifest: UpdateManifest) -> String? {
        // A DENPUPD1 dual-slot package verifies as a package: envelope,
        // both slot manifests and the payload digest, then the release
        // comparison (skipped for a placeholder manifest, inside `verify`).
        do {
            let sniff = try FileHandle(forReadingFrom: partURL)
            defer { try? sniff.close() }
            try sniff.seek(toOffset: 0)
            if let first = try sniff.read(upToCount: 8),
               Array(first) == Array("DENPUPD1".utf8) {
                return FirmwareUpdatePackage.verify(at: partURL, against: manifest)
            }
        } catch {
            return "The firmware image could not be verified: \(error.localizedDescription)"
        }

        let expectedHash = manifest.imageSHA256(for: .firmware)
        let expectedLength = manifest.imageLength(for: .firmware)
        if expectedHash.hex == String(repeating: "0", count: 64) || expectedLength == 0 {
            return nil
        }

        do {
            let handle = try FileHandle(forReadingFrom: partURL)
            defer { try? handle.close() }

            let totalSize = try handle.seekToEnd()

            // Records-origin (`DENPBOOT` at 0) or partition-origin
            // (`DENPBOOT` at sector 0x4000, the prefix skipped): the helper
            // writes either without touching the MBR/Apple area, and this
            // check reads the manifest where the image actually carries it.
            let partitionBase: UInt64 = 0x4000 * UInt64(BootManifestRecord.sectorBytes)
            func magicAt(_ offset: UInt64) throws -> [UInt8] {
                try handle.seek(toOffset: offset)
                guard let data = try handle.read(upToCount: 8) else { return [] }
                return [UInt8](data)
            }
            let base: UInt64
            if totalSize >= 8, try magicAt(0) == Array("DENPBOOT".utf8) {
                base = 0
            } else if totalSize >= partitionBase + 8,
                      (try? magicAt(partitionBase)) == Array("DENPBOOT".utf8) {
                base = partitionBase
            } else {
                return "Refused firmware image: the file does not begin with the DENPBOOT record header (offset 0 or sector 0x4000)."
            }

            try handle.seek(toOffset: base + 512)
            guard let sector1 = try handle.read(upToCount: BootManifestRecord.sectorBytes),
                  sector1.count == BootManifestRecord.sectorBytes else {
                return "The firmware .part is too short to hold a boot manifest record."
            }

            let record = try BootManifestRecord.decode([UInt8](sector1))
            // §7.8/§10.3: a firmware for another board is refused, not
            // attempted. The update decision already refuses a wrong-board
            // release, but this is the last check before sectors are written and
            // it holds the record the bytes actually carry, so it compares them
            // again rather than trusting that the two came from one source.
            guard record.boardID == manifest.boardID else {
                return "Refused firmware image: boot manifest is for board \(record.boardID), the release is for board \(manifest.boardID)."
            }
            guard record.slot == manifest.firmware.slot else {
                return "Refused firmware image: boot manifest is for slot \(record.slot.rawValue), the release is for slot \(manifest.firmware.slot.rawValue)."
            }
            guard record.imageLength == expectedLength else {
                return "Refused firmware image: record length \(record.imageLength) bytes, expected \(expectedLength) bytes."
            }

            let payloadOffset: UInt64 = base + 256 * UInt64(BootManifestRecord.sectorBytes)
            let requiredEnd = payloadOffset + UInt64(expectedLength)
            guard totalSize >= requiredEnd else {
                return "Refused firmware image: .part is truncated (\(totalSize) bytes, need \(requiredEnd) bytes)."
            }

            try handle.seek(toOffset: payloadOffset)
            var remaining = Int(expectedLength)
            var hasher = SHA256()
            while remaining > 0 {
                let toRead = min(64 * 1024, remaining)
                guard let chunk = try handle.read(upToCount: toRead), !chunk.isEmpty else {
                    return "Refused firmware image: unexpected end of payload while hashing."
                }
                hasher.update(data: chunk)
                remaining -= chunk.count
            }

            let actualHex = hasher.finalize().map { String(format: "%02x", $0) }.joined()
            if actualHex != record.imageSHA256.hex {
                return "Refused firmware image: payload SHA-256 \(actualHex.prefix(12))… disagrees with boot manifest \(record.imageSHA256.hex.prefix(12))…."
            }
            if actualHex != expectedHash.hex {
                return "Refused firmware image: payload SHA-256 \(actualHex.prefix(12))… does not match release \(expectedHash.hex.prefix(12))…."
            }
            return nil
        } catch {
            return "The firmware image could not be verified: \(error.localizedDescription)"
        }
    }
}
