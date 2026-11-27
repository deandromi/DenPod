// DenPod companion — what a file says about itself, and which cover is used.
//
// §7.5 gives three rules and this file is the first two:
//
//   "Cover art comes from the file's own metadata first, and only for files that
//    have none does the app look it up in a metadata database. Nothing overwrites
//    a cover a person put there."
//
// The precedence is therefore person, then the file, then the database — and the
// person first is not decoration: a person's cover is the only one that is a
// decision, and the sentence says nothing overwrites it. A lookup is allowed
// only when nothing local exists, so a file with embedded art costs no network
// call and a file the person has covered costs none either.
//
// Nothing here fetches, draws or stores. `resolveCover` is a pure decision so the
// rule can be tested without a database behind it, which is the only way to show
// that the database is never consulted for a file that does not need it (§7.4:
// no telemetry, nothing automatic that changes the device).

import Foundation

/// What a file's own metadata holds. Every field is optional, because most of
/// them usually are.
public struct TrackMetadata: Hashable, Sendable {
    public let title: String?
    public let artist: String?
    public let album: String?

    /// Whether the file carries its own cover art.
    public let hasEmbeddedCover: Bool

    public init(title: String? = nil, artist: String? = nil, album: String? = nil,
                hasEmbeddedCover: Bool = false) {
        self.title = Self.normalised(title)
        self.artist = Self.normalised(artist)
        self.album = Self.normalised(album)
        self.hasEmbeddedCover = hasEmbeddedCover
    }

    /// A tag that is empty or only spaces is not a tag. This is the difference
    /// between a file whose artist field is blank and a file with no artist, and
    /// it decides whether the file is unsorted (§7.5) — so the whitespace case is
    /// settled here, once, rather than at each call site.
    private static func normalised(_ value: String?) -> String? {
        guard let value else { return nil }
        let trimmed = value.trimmingCharacters(in: .whitespacesAndNewlines)
        return trimmed.isEmpty ? nil : trimmed
    }

    /// No text and no cover: the file says nothing at all about itself. §7.5
    /// sends exactly these files to `Unknown//Unsorted`, and sends nothing else
    /// there — a file with a cover but no tags still has something to show.
    public var isEmpty: Bool {
        title == nil && artist == nil && album == nil && !hasEmbeddedCover
    }
}

/// Where a cover came from, in the order §7.5 prefers them.
public enum CoverSource: String, Hashable, Sendable, CaseIterable {
    /// A cover a person put there. Never overwritten.
    case person

    /// The file's own embedded art.
    case embedded

    /// A metadata database's answer, fetched only when the two above are absent.
    case lookedUp
}

/// What to draw, and whether a lookup is still allowed.
public enum CoverResolution: Hashable, Sendable {
    /// Draw this cover.
    case use(CoverSource)

    /// Nothing local exists and no lookup has been made: the app may make one.
    /// Until it answers, the tile is drawn empty — never a wrong cover.
    case lookUp

    /// A lookup was made and found nothing. The tile is drawn empty and the
    /// lookup is not repeated.
    case placeholder
}

/// The three facts the decision needs, gathered by the caller. `lookupAttempted`
/// is separate from `hasLookedUpCover` so that "asked and found nothing" is not
/// retried on every scroll.
public struct CoverInputs: Hashable, Sendable {
    public let personChose: Bool
    public let hasEmbeddedCover: Bool
    public let hasLookedUpCover: Bool
    public let lookupAttempted: Bool

    public init(personChose: Bool = false, hasEmbeddedCover: Bool = false,
                hasLookedUpCover: Bool = false, lookupAttempted: Bool = false) {
        self.personChose = personChose
        self.hasEmbeddedCover = hasEmbeddedCover
        self.hasLookedUpCover = hasLookedUpCover
        self.lookupAttempted = lookupAttempted
    }

    /// The inputs for a file with this metadata and no lookup yet.
    public init(metadata: TrackMetadata, personChose: Bool) {
        self.init(personChose: personChose,
                  hasEmbeddedCover: metadata.hasEmbeddedCover,
                  hasLookedUpCover: false,
                  lookupAttempted: false)
    }
}

/// §7.5's precedence, as one function. A person's cover wins; then the file's;
/// then a database's, and only if nothing above exists.
public func resolveCover(_ inputs: CoverInputs) -> CoverResolution {
    if inputs.personChose { return .use(.person) }
    if inputs.hasEmbeddedCover { return .use(.embedded) }
    if inputs.hasLookedUpCover { return .use(.lookedUp) }
    // Nothing local: this is the only path on which the app may ask a database.
    if inputs.lookupAttempted { return .placeholder }
    return .lookUp
}

/// §7.5's resolved precedence as a list, so a test can state it once rather than
/// spelling the order out again. Highest priority first.
public let coverPrecedence: [CoverSource] = [.person, .embedded, .lookedUp]
