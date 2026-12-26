// DenPod companion — one item the library can open.
//
// A track is one row; an album and an artist are groups of rows that share a
// page. The selection carries the tracks themselves, so the detail view can
// show the object without asking the store for a second copy of the library.

import Foundation
import DenPodCompanion

public enum LibrarySelection: Hashable, Sendable {
    case track(Track)
    case album(title: String, artist: String, tracks: [Track])
    case artist(name: String, tracks: [Track])

    public var tracks: [Track] {
        switch self {
        case .track(let track):
            return [track]
        case .album(_, _, let tracks):
            return tracks
        case .artist(_, let tracks):
            return tracks
        }
    }

    public var primaryTrack: Track? { tracks.first }

    public var kindLabel: String {
        switch self {
        case .track: return "Track"
        case .album: return "Album"
        case .artist: return "Artist"
        }
    }

    public var isArtist: Bool {
        if case .artist = self { return true }
        return false
    }

    /// §7.5's place, spelled exactly as the document spells it.
    public var isUnsortedPlace: Bool {
        switch self {
        case .track:
            return false
        case .album(let title, _, _):
            return title == unsortedFolder
        case .artist(let name, _):
            return name == unsortedFolder
        }
    }
}
