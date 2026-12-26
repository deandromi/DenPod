// DenPod companion — the four precomputed sort orders and their keys.
//
// §9.9 stores every order as a permutation of record numbers, so the device
// never compares two names while drawing. The keys fold ASCII case over the NFD
// decomposition (so an accented name sorts by its base letter), and the album
// order groups a multi-disc album before ordering its tracks. Each group's
// representative and unsorted flag are computed once, outside the sort
// comparator, so ordering stays O(N + G log G) rather than O(N log G).

import Foundation

extension DenPodIndexWriter {

    // MARK: - the orders

    struct Working {
        let track: DenPodIndexTrack
        /// The low eight bytes of the track's hash, parsed once rather than
        /// re-parsed for the hash index and the record.
        let contentHashLow: UInt64
        let artistID: UInt32
        let albumID: UInt32
        let artistSort: [UInt8]
        let artistText: [UInt8]
        let albumSort: [UInt8]
        let albumText: [UInt8]
        let titleSort: [UInt8]
        let titleText: [UInt8]
        /// The record's path in NFD, matching the HFS+ bytes on the volume.
        let path: String
        let pathSort: [UInt8]
        let pathText: [UInt8]
        let bucket: Int
    }

    struct AlbumIdentity: Hashable {
        let artistID: UInt32
        let album: String
        let year: UInt16
    }

    private static func asciiLowercased(_ s: String) -> String {
        var needsFold = false
        for byte in s.utf8 where byte >= UInt8(ascii: "A") && byte <= UInt8(ascii: "Z") {
            needsFold = true
            break
        }
        guard needsFold else { return s }
        var bytes = Array(s.utf8)
        foldASCII(&bytes)
        return String(decoding: bytes, as: UTF8.self)
    }

    private static func foldASCII(_ bytes: inout [UInt8]) {
        for i in bytes.indices where bytes[i] >= UInt8(ascii: "A") && bytes[i] <= UInt8(ascii: "Z") {
            bytes[i] &+= 32
        }
    }

    /// The ASCII-folded UTF-8 bytes of text already in NFD.
    static func asciiFoldedBytes(_ nfdText: String) -> [UInt8] {
        var bytes = Array(nfdText.utf8)
        foldASCII(&bytes)
        return bytes
    }

    /// `canonicalSortKey` as bytes, folding the decomposed UTF-8 directly
    /// instead of bouncing through an intermediate String.
    static func canonicalSortBytes(_ text: String) -> [UInt8] {
        asciiFoldedBytes(text.decomposedStringWithCanonicalMapping)
    }

    /// A canonical sort key: NFD-decomposed, then ASCII case folded.
    ///
    /// Sorting is over the decomposed form so an accented name sorts by its
    /// base letter ("Émile" under E, not after Z as its composed UTF-8 bytes
    /// would), and so two spellings of one name — composed by one tagger,
    /// decomposed by HFS+ — produce one key. Display strings are never
    /// decomposed; only keys are.
    static func canonicalSortKey(_ text: String) -> String {
        asciiLowercased(text.decomposedStringWithCanonicalMapping)
    }

    /// §4.9: the display name, ASCII case folded, with one leading *The*, *A* or *An*
    /// ignored. The articles are tried longest first so "An Apple" loses "An "
    /// and not "A".
    static func artistSortKey(_ artist: String) -> String {
        var key = canonicalSortKey(artist.trimmingCharacters(in: .whitespacesAndNewlines))
        for article in ["the ", "an ", "a "] where key.hasPrefix(article) {
            key.removeFirst(article.count)
            break
        }
        return key.trimmingCharacters(in: .whitespacesAndNewlines)
    }

    /// The album sort key: the canonical (NFD, ASCII-folded) album name.
    static func albumSortKey(_ album: String) -> String {
        canonicalSortKey(album)
    }

    /// The title sort key: the canonical (NFD, ASCII-folded) title.
    static func titleSortKey(_ title: String) -> String {
        canonicalSortKey(title)
    }

    /// A bucket of 0…25 for A–Z, 26 for anything that is not a letter, and 27
    /// for §7.5's `Unknown//Unsorted`, which sorts after every anchored run.
    ///
    /// The bucket is read from the decomposed sort key, so "Émile" (NFD:
    /// `E` + combining acute) lands in E whatever spelling the tag carried.
    static func bucket(for track: DenPodIndexTrack,
                       artistSortBytes: [UInt8]) -> Int {
        if track.isUnsorted { return 27 }
        guard let first = artistSortBytes.first else { return 26 }
        let folded = first >= UInt8(ascii: "A") && first <= UInt8(ascii: "Z")
            ? first &+ 32 : first
        guard folded >= UInt8(ascii: "a"), folded <= UInt8(ascii: "z") else {
            return 26
        }
        return Int(folded - UInt8(ascii: "a"))
    }

    /// §6.2 prints a digit-leading name above the A, so bucket 26 comes first;
    /// A–Z follow, and `Unknown//Unsorted` is last.
    private static func bucketRank(_ bucket: Int) -> Int {
        if bucket == 26 { return 0 }
        if bucket == 27 { return 27 }
        return bucket + 1
    }

    static func artistOrder(_ working: [Working]) -> [Int] {
        working.indices.sorted { left, right in
            let a = working[left]
            let b = working[right]
            if bucketRank(a.bucket) != bucketRank(b.bucket) {
                return bucketRank(a.bucket) < bucketRank(b.bucket)
            }
            if a.artistSort != b.artistSort {
                return a.artistSort.lexicographicallyPrecedes(b.artistSort)
            }
            if a.artistID != b.artistID { return a.artistID < b.artistID }
            if a.artistText != b.artistText {
                return a.artistText.lexicographicallyPrecedes(b.artistText)
            }
            if a.track.year != b.track.year { return a.track.year < b.track.year }
            if a.albumSort != b.albumSort {
                return a.albumSort.lexicographicallyPrecedes(b.albumSort)
            }
            if a.albumID != b.albumID { return a.albumID < b.albumID }
            if a.albumText != b.albumText {
                return a.albumText.lexicographicallyPrecedes(b.albumText)
            }
            if a.track.disc != b.track.disc { return a.track.disc < b.track.disc }
            if a.track.track != b.track.track { return a.track.track < b.track.track }
            if a.pathSort != b.pathSort {
                return a.pathSort.lexicographicallyPrecedes(b.pathSort)
            }
            return left < right
        }
    }

    /// One album group with its sort facts computed once. Representative
    /// selection and the unsorted check used to run inside every comparator
    /// call, which was O(N log G × group_size); precomputing here makes album
    /// ordering O(N + G log G).
    private struct AlbumGroup {
        let indices: [Int]
        let representative: Working
        let isUnsorted: Bool
    }

    static func albumOrder(_ working: [Working]) -> [Int] {
        // Albums are groups, so a multi-disc album stays one contiguous run even
        // though its disc numbers differ. The group's sort key is the first
        // track's artist by §4.9's ordering, then release year, then album name.
        var groups: [UInt32: [Int]] = [:]
        for index in working.indices {
            groups[working[index].albumID, default: []].append(index)
        }

        var albumGroups: [AlbumGroup] = []
        albumGroups.reserveCapacity(groups.count)
        for indices in groups.values {
            albumGroups.append(AlbumGroup(
                indices: indices,
                representative: representative(indices, in: working),
                isUnsorted: groupIsUnsorted(indices, working)))
        }

        albumGroups.sort { left, right in
            let a = left.representative
            let b = right.representative
            let aRank = left.isUnsorted ? 1 : 0
            let bRank = right.isUnsorted ? 1 : 0
            if aRank != bRank { return aRank < bRank }
            if a.artistSort != b.artistSort {
                return a.artistSort.lexicographicallyPrecedes(b.artistSort)
            }
            if a.track.year != b.track.year { return a.track.year < b.track.year }
            if a.albumSort != b.albumSort {
                return a.albumSort.lexicographicallyPrecedes(b.albumSort)
            }
            if a.albumText != b.albumText {
                return a.albumText.lexicographicallyPrecedes(b.albumText)
            }
            return a.albumID < b.albumID
        }

        var order: [Int] = []
        order.reserveCapacity(working.count)
        for group in albumGroups {
            order.append(contentsOf: group.indices.sorted { left, right in
                let a = working[left]
                let b = working[right]
                if a.track.disc != b.track.disc { return a.track.disc < b.track.disc }
                if a.track.track != b.track.track { return a.track.track < b.track.track }
                if a.pathSort != b.pathSort {
                    return a.pathSort.lexicographicallyPrecedes(b.pathSort)
                }
                return left < right
            })
        }
        return order
    }

    private static func representative(_ group: [Int],
                                       in working: [Working]) -> Working {
        var best = group[group.startIndex]
        for index in group.dropFirst() {
            let left = working[index]
            let right = working[best]
            let comesFirst: Bool
            if left.artistSort != right.artistSort {
                comesFirst = left.artistSort.lexicographicallyPrecedes(right.artistSort)
            } else {
                comesFirst = left.artistID < right.artistID
            }
            if comesFirst { best = index }
        }
        return working[best]
    }

    private static func groupIsUnsorted(_ group: [Int], _ working: [Working]) -> Bool {
        group.allSatisfy { working[$0].track.isUnsorted }
    }

    static func titleOrder(_ working: [Working]) -> [Int] {
        working.indices.sorted { left, right in
            let a = working[left]
            let b = working[right]
            let aRank = a.track.isUnsorted ? 1 : 0
            let bRank = b.track.isUnsorted ? 1 : 0
            if aRank != bRank { return aRank < bRank }
            if a.titleSort != b.titleSort {
                return a.titleSort.lexicographicallyPrecedes(b.titleSort)
            }
            if a.titleText != b.titleText {
                return a.titleText.lexicographicallyPrecedes(b.titleText)
            }
            if a.pathSort != b.pathSort {
                return a.pathSort.lexicographicallyPrecedes(b.pathSort)
            }
            return left < right
        }
    }

    static func pathOrder(_ working: [Working]) -> [Int] {
        working.indices.sorted { left, right in
            let a = working[left]
            let b = working[right]
            let aRank = a.track.isUnsorted ? 1 : 0
            let bRank = b.track.isUnsorted ? 1 : 0
            if aRank != bRank { return aRank < bRank }
            if a.pathSort != b.pathSort {
                return a.pathSort.lexicographicallyPrecedes(b.pathSort)
            }
            if a.pathText != b.pathText {
                return a.pathText.lexicographicallyPrecedes(b.pathText)
            }
            return left < right
        }
    }

    struct AnchorValue {
        let first: UInt32
        let count: UInt32
    }

    /// §9.9's anchors, over the artist order the device will read.
    ///
    /// Bucket 26 is written first because §6.2 sorts a digit-leading name above
    /// the A; A–Z follow in order and `Unknown//Unsorted` sits after all of
    /// them, so the anchored runs end at `records - unsorted`. An empty bucket
    /// still exists: its `first` is the next run's start, which is exactly what
    /// the ladder needs, and `count` is zero.
    static func anchors(_ working: [Working]) -> [AnchorValue] {
        var counts = [Int](repeating: 0, count: anchorCount)
        for index in working.indices where !working[index].track.isUnsorted {
            counts[working[index].bucket] += 1
        }

        var values = [AnchorValue](repeating: AnchorValue(first: 0, count: 0),
                                   count: anchorCount)
        var first = 0
        for bucket in [26] + Array(0...25) {
            values[bucket] = AnchorValue(first: UInt32(first),
                                         count: UInt32(counts[bucket]))
            first += counts[bucket]
        }
        return values
    }
}
