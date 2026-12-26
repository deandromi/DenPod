// DenPod companion — the editorial block's four quiet states.

import Foundation

enum EditorialState: Equatable {
    /// Empty and waiting.
    case reserved

    /// Lookup in progress.
    case fetching

    /// Text about the music.
    case loaded(String)

    /// Unavailable or turned off.
    case unavailable(String)
}
