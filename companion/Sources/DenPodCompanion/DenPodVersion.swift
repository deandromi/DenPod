// DenPod companion — §15.6's one version vocabulary, and its order.
//
// §15.6 fixes both halves before any release exists, so that a later argument does
// not get to reinterpret a number:
//
//   "The string is `DenPod 0.0.0` — name, space, three numbers, nothing else.
//    Semantic versioning, with the meanings fixed in advance rather than argued
//    about per release:
//      major — the boot partition's records or the image format change in a way
//              an older companion cannot read.
//      minor — a feature.
//      patch — a fix."
//
// Three consequences are load-bearing here:
//
//  1. **Only three numbers, and the name.** Semver's pre-release and build
//     metadata are not part of this vocabulary: §15.6 says "nothing else", so
//     `DenPod 1.2.3-beta.1` is not a version this project can hold. Refusing it at
//     the boundary is what keeps a later release from adding a second meaning to
//     the fourth component.
//  2. **Comparison is semver precedence and nothing else**: major, then minor,
//     then patch, numerically. There is no build-order tie-breaker, because two
//     versions that compare equal are the same version (§15.6 has one place a
//     version appears, and it must not disagree with itself).
//  3. **The components are the update record's field width.** The companion's
//     update manifest (§7.8) stores each component in a 16-bit field, so a
//     component above 65535 cannot be carried by the format and is refused when
//     it is parsed rather than silently truncated when it is written. The upper
//     bound is the record's, not a release policy.
//
// This file reads the string and compares two values. It does not decide whether
// an update is due — that is §7.8's flow decision, in `UpdateDecision.swift` — and
// it does not name an image or a board.

import Foundation

/// The companion's reading of §15.6's `DenPod 0.0.0`.
///
/// `description` is the document's own spelling, with the name; `numberText` is
/// the three numbers alone, which is what a file name's `<version>` position uses
/// (§15.5, `denpod-<board>-<version>.img`).
public struct DenPodVersion: Hashable, Sendable, Comparable, CustomStringConvertible {
    public let major: UInt16
    public let minor: UInt16
    public let patch: UInt16

    public init(major: UInt16, minor: UInt16, patch: UInt16) {
        self.major = major
        self.minor = minor
        self.patch = patch
    }

    /// Parse §15.6's exact string: `DenPod`, one space, then `major.minor.patch`.
    ///
    /// The failure is a named refusal rather than `nil` because the malformed
    /// shape is what a person sees when a release is built wrong, and "which part
    /// was wrong" is the difference between a fix and a guess. Every check is
    /// here rather than in a regex: semver's no-leading-zero rule and the
    /// record's 16-bit width are both facts this type owns.
    public static func parse(_ text: String) throws -> DenPodVersion {
        let name = "DenPod "
        guard text.hasPrefix(name) else {
            throw DenPodVersionRefusal.missingName
        }

        let numbers = text.dropFirst(name.count)
        let components = numbers.split(separator: ".", omittingEmptySubsequences: false)
        guard components.count == 3 else {
            throw DenPodVersionRefusal.notThreeNumbers(components.count)
        }

        var values: [UInt16] = []
        values.reserveCapacity(3)
        for component in components {
            guard !component.isEmpty else {
                throw DenPodVersionRefusal.emptyComponent
            }

            // ASCII digits only. `Character.isNumber` would also accept digits
            // from other scripts, which are not semver's numeric identifiers and
            // would make two spellings of the same version compare differently.
            let digits = component.utf8
            guard digits.allSatisfy({ $0 >= 0x30 && $0 <= 0x39 }) else {
                throw DenPodVersionRefusal.notNumeric(String(component))
            }
            if digits.count > 1, digits.first == 0x30 {
                throw DenPodVersionRefusal.leadingZero(String(component))
            }
            guard let value = UInt16(component) else {
                throw DenPodVersionRefusal.outOfRange(String(component))
            }
            values.append(value)
        }

        return DenPodVersion(major: values[0], minor: values[1], patch: values[2])
    }

    /// The three numbers without the name, for §15.5's file name.
    public var numberText: String {
        "\(major).\(minor).\(patch)"
    }

    /// §15.6's string exactly: name, space, three numbers, nothing else.
    public var description: String {
        "DenPod \(numberText)"
    }

    public static func < (lhs: DenPodVersion, rhs: DenPodVersion) -> Bool {
        if lhs.major != rhs.major { return lhs.major < rhs.major }
        if lhs.minor != rhs.minor { return lhs.minor < rhs.minor }
        return lhs.patch < rhs.patch
    }
}

/// Why a string is not §15.6's version.
public enum DenPodVersionRefusal: Error, Equatable, Sendable {
    /// The string does not begin with `DenPod `, including `denpod `.
    case missingName

    /// The remainder is not exactly three dot-separated numbers.
    case notThreeNumbers(Int)

    /// One of the three components is empty, as in `DenPod 1..3`.
    case emptyComponent

    /// A component carries something other than ASCII digits, such as a
    /// pre-release suffix, a space, or a minus sign.
    case notNumeric(String)

    /// A multi-digit component begins with `0`, which semver forbids because
    /// `01` and `1` would otherwise be two spellings of one number.
    case leadingZero(String)

    /// A component does not fit the 16-bit field the update record uses.
    case outOfRange(String)
}
