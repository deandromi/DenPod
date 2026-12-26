// DenPod companion — Find Everywhere (⌘F) search/filter state.

import Foundation
import Observation

public enum LibrarySearchSortOrder: String, CaseIterable, Identifiable, Sendable {
    case artist
    case album
    case title
    case filename

    public var id: String { rawValue }

    public var displayName: String {
        switch self {
        case .artist: return "Artist"
        case .album: return "Album"
        case .title: return "Title"
        case .filename: return "Filename"
        }
    }
}

public enum LibrarySearchFilter: String, CaseIterable, Identifiable, Sendable {
    case all
    case staged
    case device
    case music
    case podcasts
    case audiobooks

    public var id: String { rawValue }

    public var displayName: String {
        switch self {
        case .all: return "All"
        case .staged: return "Staged"
        case .device: return "On Device"
        case .music: return "Music"
        case .podcasts: return "Podcasts"
        case .audiobooks: return "Audiobooks"
        }
    }
}

@Observable
@MainActor
public final class LibrarySearchState {
    public var query: String = ""
    public var sortOrder: LibrarySearchSortOrder = .artist
    public var filter: LibrarySearchFilter = .all
    public private(set) var focusRequestCount: Int = 0

    public init(query: String = "",
                sortOrder: LibrarySearchSortOrder = .artist,
                filter: LibrarySearchFilter = .all) {
        self.query = query
        self.sortOrder = sortOrder
        self.filter = filter
    }

    /// Ask the active search field to take focus (⌘F).
    public func requestFocus() {
        focusRequestCount &+= 1
    }
}
