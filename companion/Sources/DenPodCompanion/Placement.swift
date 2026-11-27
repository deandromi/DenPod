// DenPod companion — where a file with no tags goes, and why it is last.
//
// §7.5, third rule:
//
//   "Files with no metadata at all are not rejected. They go into a single place
//    called `Unknown//Unsorted`, and that place sorts to the very end of every
//    list and every wall of covers on the device."
//
// Two things are load-bearing here and both are easy to get subtly wrong:
//
//  1. There is no rejected case. `Placement` has exactly two cases, so the only
//     way to add a third is to add it here and be asked why. The exhaustive
//     switch in the suite is a build-time reminder that §7.5 refuses rejection.
//  2. "Sorts to the very end" is not a consequence of the name. A device that
//     sorts alphabetically puts `Unknown//Unsorted` between "U" and "V", which is
//     why `SortOrder` carries a group as its first component and compares it
//     before anything else. The doubled slash in the name is §7.5's own spelling,
//     kept verbatim: it is the artist `Unknown` and the album `Unsorted`, and it
//     is written once, here.
//
// The folder a *tagged* file lands in is not decided in this file. §9 owns what a
// record carries and where the device puts it; inventing a second folder layout
// on the Mac side is how two libraries start to differ (§7.3).

import Foundation

/// Where a file sits in the library, as far as §7.5 is concerned.
public enum Placement: Hashable, Sendable {
    /// No text and no cover: §7.5's single place for files that say nothing.
    case unsorted

    /// The file has tags. Where it is filed is §9's business, not this module's.
    case tagged(artist: String?, album: String?)
}

/// §7.5's one place for files with no metadata. Spelled exactly as the design
/// spells it, doubled slash included.
public let unsortedFolder = "Unknown//Unsorted"

extension Placement {
    /// The folder this file goes into on the device, when this module is the one
    /// that decides it. `.tagged` returns nil on purpose: §9 decides that layout.
    public var folder: String? {
        switch self {
        case .unsorted: return unsortedFolder
        case .tagged: return nil
        }
    }

    public var isUnsorted: Bool {
        if case .unsorted = self { return true }
        return false
    }
}

/// Classify a file's metadata for §7.5. A file that says nothing is not rejected
/// and not hidden: it is placed.
public func placement(of metadata: TrackMetadata) -> Placement {
    if metadata.isEmpty { return .unsorted }
    return .tagged(artist: metadata.artist, album: metadata.album)
}

/// The order a list or a wall of covers is drawn in.
///
/// `group` is the whole point: 0 is every tagged file, 1 is `Unknown//Unsorted`,
/// and it is compared first — so the unsorted files are the tail of every list
/// regardless of what else is in it, including a file called "Zzz". Within a
/// group the order is by artist, then album, then title, case-insensitively, so
/// the same library draws the same way twice.
public struct SortOrder: Hashable, Sendable, Comparable {
    /// 0 for tagged files, 1 for `Unknown//Unsorted`. Lower sorts first.
    public let group: Int

    /// Comparison keys. A missing tag is the empty string, which sorts before
    /// any real name — "unknown artist" first within its group, not last.
    public let artist: String
    public let album: String
    public let title: String

    public init(metadata: TrackMetadata) {
        switch placement(of: metadata) {
        case .unsorted:
            group = 1
        case .tagged:
            group = 0
        }
        artist = Self.key(metadata.artist)
        album = Self.key(metadata.album)
        title = Self.key(metadata.title)
    }

    /// Case-folded so that "the beatles" and "The Beatles" are adjacent. This is
    /// a comparison key only; it is never shown.
    private static func key(_ value: String?) -> String {
        guard let value else { return "" }
        return value.lowercased()
    }

    public static func < (lhs: SortOrder, rhs: SortOrder) -> Bool {
        if lhs.group != rhs.group { return lhs.group < rhs.group }
        if lhs.artist != rhs.artist { return lhs.artist < rhs.artist }
        if lhs.album != rhs.album { return lhs.album < rhs.album }
        return lhs.title < rhs.title
    }
}

extension TrackMetadata {
    /// The order this file is drawn in. Shorthand for `SortOrder(metadata:)`.
    public var sortOrder: SortOrder { SortOrder(metadata: self) }
}
