// DenPod companion — a content hash, and the only identity a track has.
//
// §7.7: "What differs is computed from a content hash, so a renamed file is not
// a new transfer." That sentence makes the hash the primary key of the whole
// sync, so it gets a type rather than a string that any caller may fill with
// anything. A hash is 64 lowercase hexadecimal characters — SHA-256, the same
// function §10.3 uses on the device — and a value that is not that is not a
// hash, which is a bug worth failing on at the boundary instead of inside a
// comparison that silently never matches.

import Foundation
import CryptoKit

/// A SHA-256 digest, lowercase hexadecimal, exactly 64 characters.
public struct ContentHash: Hashable, Sendable, CustomStringConvertible {
    public let hex: String

    /// Fails on anything that is not 64 lowercase hex characters.
    public init?(_ hex: String) {
        guard hex.count == 64 else { return nil }
        for character in hex.utf8 {
            let isDigit = character >= 0x30 && character <= 0x39
            let isLower = character >= 0x61 && character <= 0x66
            guard isDigit || isLower else { return nil }
        }
        self.hex = hex
    }

    /// For the digest this file just produced. SHA-256's output is 32 bytes, so
    /// the hex string is 64 lowercase characters by construction; the unchecked
    /// initialiser exists so that assembling one does not need a force unwrap in
    /// library code, where a crash during a sync is worse than a refused value.
    private init(unchecked hex: String) {
        self.hex = hex
    }

    /// The hash of a file's bytes, read in chunks.
    ///
    /// This is the one definition of "the content hash of a file" in the
    /// companion: the planner compares hashes, the executor verifies writes with
    /// one, and the index (§9.9) records one. It streams so that a 200 MB ALAC
    /// costs 64 KB of memory rather than a second copy of the album; §12.10's
    /// no-heap rule is about the device, but an unbounded read on the Mac is the
    /// same mistake with a larger budget.
    ///
    /// Throws what the filesystem throws, so a caller that cannot read the file
    /// reports that rather than an empty hash.
    public static func of(fileAt url: URL) throws -> ContentHash {
        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }

        var hasher = SHA256()
        while let chunk = try handle.read(upToCount: 64 * 1024), !chunk.isEmpty {
            hasher.update(data: chunk)
        }

        let hex = hasher.finalize().map { String(format: "%02x", $0) }.joined()
        return ContentHash(unchecked: hex)
    }

    public var description: String { hex }
}

extension ContentHash: Comparable {
    public static func < (lhs: ContentHash, rhs: ContentHash) -> Bool {
        lhs.hex < rhs.hex
    }
}
