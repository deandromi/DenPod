// DenPod companion — Box Sets & X-Ray helpers.
//
// Pure shaping for the two Studio & Archive tools: building a box set draft
// from the library, rendering its exported M3U, formatting item summaries and
// appending a credit record without duplicates.

import Foundation
import DenPodCompanion

struct XRayPersonSummary: Identifiable {
    let person: String
    let recordingCount: Int
    let roles: [CreditRole]

    var id: String { person }
}

enum BoxSetDraftError: Error, Equatable, LocalizedError {
    case emptyTitle
    case emptyLibrary
    case noMatchingTracks

    var errorDescription: String? {
        switch self {
        case .emptyTitle: return "Enter a title for the box set."
        case .emptyLibrary: return "Your library is empty."
        case .noMatchingTracks: return "No music tracks match that artist."
        }
    }
}

enum BoxSetDraftBuilder {
    static func makeBoxSet(title rawTitle: String,
                           artistQuery rawArtist: String,
                           library: [Track],
                           infos: [ContentHash: DiscoverTrackInfo]) throws -> DigitalBoxSet {
        let title = rawTitle.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !title.isEmpty else { throw BoxSetDraftError.emptyTitle }
        guard !library.isEmpty else { throw BoxSetDraftError.emptyLibrary }
        let artistQuery = rawArtist.trimmingCharacters(in: .whitespacesAndNewlines)

        var byAlbum: [String: [Track]] = [:]
        for track in library where track.kind == .music {
            let info = infos[track.contentHash]
            let artist = info?.artist ?? ""
            if !artistQuery.isEmpty,
               !artist.localizedCaseInsensitiveContains(artistQuery) {
                continue
            }
            let album = info?.albumValue ?? "Singles & Unfiled"
            byAlbum[album, default: []].append(track)
        }

        let items: [BoxSetItem] = byAlbum.keys.sorted().compactMap { album in
            guard let tracks = byAlbum[album], !tracks.isEmpty else { return nil }
            return BoxSetItem(
                id: UUID().uuidString,
                kind: .studioAlbum,
                title: album,
                subtitle: artistQuery.isEmpty ? nil : artistQuery,
                year: nil,
                trackHashes: tracks.map { $0.contentHash.hex },
                assetRelativePath: nil,
                noteText: nil
            )
        }
        guard !items.isEmpty else { throw BoxSetDraftError.noMatchingTracks }

        return DigitalBoxSet(
            id: UUID().uuidString,
            title: title,
            artist: artistQuery.isEmpty ? "Various Artists" : artistQuery,
            era: nil,
            description: "Assembled from the current library.",
            coverAssetPath: nil,
            items: items
        )
    }
}

enum BoxSetPlaylistExporter {
    /// Returns the extended M3U text only when at least one audio track resolves
    /// to a path in the current library. Paths are the effective device
    /// destinations the sync planner will write (BA3), not the raw staged
    /// paths, so a post-staging AAC-toggle change cannot export a nonexistent
    /// `.mp3` after the device received `.m4a`.
    static func playlistText(boxSet: DigitalBoxSet,
                             library: [Track],
                             convertAllToAAC320: Bool,
                             store: DigitalBoxSetStore) -> String? {
        var pathByHash: [String: String] = [:]
        for track in library {
            pathByHash[track.contentHash.hex] = SyncPlanner.effectiveDestinationPath(
                for: track, convertAllToAAC320: convertAllToAAC320)
        }
        let playlistText = store.exportDevicePlaylist(boxSet) { hash in
            pathByHash[hash.lowercased()]
        }
        let resolvedLines = playlistText.split(separator: "\n").filter {
            !$0.isEmpty && !$0.hasPrefix("#")
        }
        return resolvedLines.isEmpty ? nil : playlistText
    }
}

enum BoxSetsXRayFormat {
    static func sectionSummary(for boxSet: DigitalBoxSet) -> String {
        let counts = boxSet.sectionCounts
        return BoxSetItemKind.allCases.compactMap { kind -> String? in
            guard let count = counts[kind], count > 0 else { return nil }
            return "\(count) \(kind.displayName.lowercased())\(count == 1 ? "" : "s")"
        }.joined(separator: " · ")
    }

    static func itemSubtitle(_ item: BoxSetItem) -> String? {
        let parts = [item.subtitle, item.year.map(String.init)]
            .compactMap { $0 }
            .filter { !$0.isEmpty }
        return parts.isEmpty ? nil : parts.joined(separator: " · ")
    }
}

struct XRayCreditOutcome {
    let records: [TrackCreditsRecord]
    let message: String
    let addedPerson: String?
}

enum MusicalXRayEditor {
    static func addCredit(records: [TrackCreditsRecord],
                          hashHex: String,
                          info: DiscoverTrackInfo,
                          person rawPerson: String,
                          role: CreditRole,
                          detail rawDetail: String) -> XRayCreditOutcome {
        let person = rawPerson.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !person.isEmpty else {
            return XRayCreditOutcome(
                records: records,
                message: "Enter a credited person’s name.",
                addedPerson: nil
            )
        }
        let detail = rawDetail.trimmingCharacters(in: .whitespacesAndNewlines)
        let credit = TrackCredit(
            person: person,
            role: role,
            detail: detail.isEmpty ? nil : detail
        )
        var updated = records

        if let index = updated.firstIndex(where: {
            $0.contentHashHex.lowercased() == hashHex.lowercased()
        }) {
            var credits = updated[index].credits
            let duplicate = credits.contains { existing in
                existing.person.caseInsensitiveCompare(person) == .orderedSame
                    && existing.role == role
                    && (existing.detail ?? "") == (credit.detail ?? "")
            }
            if duplicate {
                return XRayCreditOutcome(
                    records: records,
                    message: "That credit is already recorded.",
                    addedPerson: nil
                )
            }
            credits.append(credit)
            updated[index] = TrackCreditsRecord(
                contentHashHex: hashHex,
                title: info.displayTitle,
                artist: info.artist,
                album: info.album,
                credits: credits
            )
        } else {
            updated.append(TrackCreditsRecord(
                contentHashHex: hashHex,
                title: info.displayTitle,
                artist: info.artist,
                album: info.album,
                credits: [credit]
            ))
        }

        return XRayCreditOutcome(
            records: updated,
            message: "Added \(person) — \(role.displayName) to “\(info.displayTitle)”.",
            addedPerson: person
        )
    }
}
