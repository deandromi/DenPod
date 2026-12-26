// DenPod companion — the facts a row needs beyond `Track`'s own fields.
//
// `Track` is the sync's model and deliberately carries only what the planner
// needs. A browser also needs the tags and the embedded cover, which live in
// the file. They are read once per content hash, and never written back:
// §7.3 says the library is the truth, not a second database.

import Foundation
import DenPodCompanion

/// The tags and average bitrate read from a file.
struct TrackFacts: Hashable, Sendable {
    let metadata: TrackMetadata
    let bitrateKbps: Int?

    static let empty = TrackFacts(metadata: TrackMetadata(), bitrateKbps: nil)
}
