// DenPod companion — a content hash, and the only identity a track has.
//
// §7.7: "What differs is computed from a content hash, so a renamed file is not
// a new transfer." That sentence makes the hash the primary key of the whole
// sync, so it gets a type rather than a string that any caller may fill with
// anything. A hash is 64 lowercase hexadecimal characters — SHA-256, the same
// function §10.3 uses on the device — and a value that is not that is not a
// hash, which is a bug worth failing on at the boundary instead of inside a
// comparison that silently never matches.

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

    public var description: String { hex }
}

extension ContentHash: Comparable {
    public static func < (lhs: ContentHash, rhs: ContentHash) -> Bool {
        lhs.hex < rhs.hex
    }
}
