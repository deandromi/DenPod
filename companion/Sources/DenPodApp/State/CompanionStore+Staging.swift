// DenPod companion — CompanionStore extension.

import Foundation
import SwiftUI
import DenPodCompanion

extension CompanionStore {
    /// Compatibility view over the one canonical `stagedRecords` map, in
    /// staging order. The source URL is the exact Mac file behind a staged
    /// track; views use `sourceURL(for:)` instead of guessing from its path.
    public var stagedTracks: [Track] {
        stagedOrder.compactMap { stagedRecords[$0]?.track }
    }

    /// The exact Mac file behind a staged track, by content hash.
    public func sourceURL(for hash: ContentHash) -> URL? {
        stagedRecords[hash]?.sourceURL
    }

    /// Every staged track's Mac source, keyed by content hash.
    public var stagedSourceURLs: [ContentHash: URL] {
        Dictionary(uniqueKeysWithValues: stagedRecords.map {
            ($0.key, $0.value.sourceURL)
        })
    }

    func setStagedLyrics(_ lyrics: LyricsPreparation?, for hash: ContentHash) {
        stagedRecords[hash]?.lyrics = lyrics
    }

    var stagedLyricsByHash: [ContentHash: LyricsPreparation] {
        Dictionary(uniqueKeysWithValues: stagedRecords.compactMap { key, value in
            value.lyrics.map { (key, $0) }
        })
    }

    public var simulatorStagedFiles: [ContentHash: URL] {
        stagedSourceURLs
    }

    /// Device entries projected as tracks for the library browser and the
    /// batch actions. The hash is the entry's source identity so the planner
    /// and the cover cache agree with what the device already holds; the
    /// format comes from the path's extension and the rate/depth are the
    /// neutral defaults the device plays natively.
    public var deviceTracks: [Track] {
        deviceSnapshot.entries.map { entry in
            Track(contentHash: entry.sourceHash,
                  path: entry.path,
                  bytes: entry.bytes,
                  format: AudioInspection.format(
                      forExtension: (entry.path as NSString).pathExtension),
                  sampleRate: 48_000,
                  bitDepth: 16,
                  kind: entry.kind)
        }
    }

    /// Staged tracks plus device-only tracks, deduplicated by content hash and
    /// folded path, with the staged copy winning on either match.
    public var libraryTracks: [Track] {
        var result = stagedTracks
        let stagedHashes = Set(stagedTracks.map(\.contentHash))
        let stagedPaths = Set(stagedTracks.map { Self.foldedPathKey($0.path) })
        for track in deviceTracks {
            if stagedHashes.contains(track.contentHash) { continue }
            if stagedPaths.contains(Self.foldedPathKey(track.path)) { continue }
            result.append(track)
        }
        return result
    }

    /// True when this track is represented by a staged copy (by content
    /// identity or by the same folded path). Device-only entries are false.
    public func isStaged(_ track: Track) -> Bool {
        let folded = Self.foldedPathKey(track.path)
        return stagedTracks.contains { staged in
            staged.contentHash == track.contentHash
                || Self.foldedPathKey(staged.path) == folded
        }
    }
    public func removeFromLibrary(_ tracks: [Track]) {
        guard !tracks.isEmpty else { return }
        guard !isSyncing, !isSyncStarting else {
            statusMessage = "Wait for the current sync to finish."
            return
        }
        var scheduledDeviceRemovals = 0
        for track in tracks {
            if isStaged(track) {
                let ids = stagedTracks.filter { staged in
                    staged.contentHash == track.contentHash
                        || Self.foldedPathKey(staged.path)
                            == Self.foldedPathKey(track.path)
                }.map(\.contentHash)
                for id in ids {
                    removeStagedTrack(id: id)
                }
            } else {
                let foldedTrackPath = SyncPlanner.foldedDevicePath(track.path)
                let matchedEntry = deviceSnapshot.entries.first { entry in
                    SyncPlanner.foldedDevicePath(entry.path) == foldedTrackPath
                } ?? deviceSnapshot.entries.first { entry in
                    entry.sourceHash == track.contentHash
                }
                // Only schedule a path that is actually in the snapshot; an
                // entry already gone must not become a removal of whatever
                // later takes its name.
                guard let matchedEntry else { continue }
                let currentDeviceID = monitor.connectedDevice?.id
                if pendingDeviceRemovalDeviceID != currentDeviceID {
                    clearPendingDeviceRemovals()
                }
                if pendingDeviceRemovalDeviceID == nil {
                    pendingDeviceRemovalDeviceID = currentDeviceID
                }
                let foldedPath = SyncPlanner.foldedDevicePath(matchedEntry.path)
                pendingDeviceRemovalIdentities[foldedPath] = matchedEntry.sourceHash
                if pendingDeviceRemovalPaths.insert(matchedEntry.path).inserted {
                    scheduledDeviceRemovals += 1
                }
                if selectedTrackID == track.contentHash.hex {
                    selectedTrackID = nil
                }
            }
        }
        if scheduledDeviceRemovals > 0 {
            recomputePlan()
            statusMessage = scheduledDeviceRemovals == 1
                ? "Removal scheduled for the next sync."
                : "\(scheduledDeviceRemovals) removals scheduled for the next sync."
        }
    }

    /// Withdraw every device removal that has not run yet and recompute the
    /// plan so nothing on the device is deleted.
    public func cancelPendingDeviceRemovals() {
        guard !pendingDeviceRemovalPaths.isEmpty else { return }
        guard !isSyncing, !isSyncStarting else {
            statusMessage = "Wait for the current sync to finish."
            return
        }
        clearPendingDeviceRemovals()
        recomputePlan()
        statusMessage = "Pending device removals cancelled."
    }

    func clearPendingDeviceRemovals() {
        if pendingDeviceRemovalPaths.isEmpty {
            pendingDeviceRemovalIdentities.removeAll()
            pendingDeviceRemovalDeviceID = nil
        } else {
            pendingDeviceRemovalPaths.removeAll()
            pendingDeviceRemovalIdentities.removeAll()
            pendingDeviceRemovalDeviceID = nil
        }
    }

    /// Removals that belong to the device connected right now. A stale
    /// removal from a previous device is ignored even before the next reload
    /// gets a chance to clear it.
    var activePendingDeviceRemovalPaths: Set<String> {
        guard let deviceID = monitor.connectedDevice?.id,
              pendingDeviceRemovalDeviceID == deviceID else { return [] }
        return pendingDeviceRemovalPaths
    }
    // MARK: - staging files

    /// Audio container extensions recognised while expanding a chosen folder.
    nonisolated static let audioFileExtensions: Set<String> = [
        "flac", "alac", "m4a", "m4b", "mp4", "aac", "wav", "wave",
        "aif", "aiff", "aifc", "mp3", "ogg", "oga", "opus", "wma",
        "ape", "dsf", "dff",
    ]

    /// Expand local files and folders into the files `addFiles` should stage.
    /// Folders are walked recursively and filtered to audio containers (or
    /// any regular file for games/settings); hidden entries are skipped.
    nonisolated static func expandedImportURLs(_ urls: [URL],
                                                       kind: LibraryKind) -> [URL] {
        let fm = FileManager.default
        var collected: [URL] = []
        var seen = Set<String>()

        func append(_ url: URL) {
            let key = url.standardizedFileURL.path
            if seen.insert(key).inserted {
                collected.append(url)
            }
        }

        for input in urls {
            if Task.isCancelled { break }
            let url = input.standardizedFileURL
            var isDirectory: ObjCBool = false
            guard fm.fileExists(atPath: url.path, isDirectory: &isDirectory) else {
                continue
            }
            if !isDirectory.boolValue {
                append(url)
                continue
            }
            let keys: [URLResourceKey] = [
                .isRegularFileKey, .isDirectoryKey, .isSymbolicLinkKey,
            ]
            guard let enumerator = fm.enumerator(
                at: url,
                includingPropertiesForKeys: keys,
                options: [.skipsHiddenFiles, .skipsPackageDescendants]
            ) else { continue }
            for case let item as URL in enumerator {
                if Task.isCancelled { break }
                guard let values = try? item.resourceValues(forKeys: Set(keys)),
                      values.isRegularFile == true,
                      values.isSymbolicLink != true else {
                    continue
                }
                if kind == .games || kind == .settings
                    || Self.audioFileExtensions.contains(item.pathExtension.lowercased()) {
                    append(item)
                }
            }
            if Task.isCancelled { break }
        }
        return collected.sorted {
            $0.path.localizedStandardCompare($1.path) == .orderedAscending
        }
    }

    /// Expand chosen files/folders (with security-scoped access), remember
    /// recent folders, and hand the resulting files to `addFiles`.
    public func addURLs(_ urls: [URL], kind: LibraryKind = .music) async {
        guard !isSyncing, !isSyncStarting else {
            statusMessage = "Wait for the current sync to finish."
            return
        }
        guard !urls.isEmpty else { return }
        activeImports += 1
        defer { activeImports -= 1 }
        monitor.startMonitoring()

        var scopedURLs: [URL] = []
        for url in urls where url.startAccessingSecurityScopedResource() {
            scopedURLs.append(url)
        }
        defer {
            for url in scopedURLs {
                url.stopAccessingSecurityScopedResource()
            }
        }

        let fm = FileManager.default
        var folderInputs: [String] = []
        for url in urls {
            var isDirectory: ObjCBool = false
            if fm.fileExists(atPath: url.path, isDirectory: &isDirectory),
               isDirectory.boolValue {
                folderInputs.append(url.standardizedFileURL.path)
            }
        }
        if !folderInputs.isEmpty {
            var updated = recentFolders.filter { !folderInputs.contains($0) }
            for path in folderInputs.reversed() where !updated.contains(path) {
                updated.insert(path, at: 0)
            }
            if updated.count > 12 { updated = Array(updated.prefix(12)) }
            if updated != recentFolders { recentFolders = updated }
        }

        statusMessage = "Scanning for audio files…"
        // Directory enumeration is filesystem work: keep it off the main actor
        // while the security-scoped access started above stays held. The
        // detached task is cancelled with this call so a huge folder walk can
        // stop promptly.
        let expansionTask = Task.detached(priority: .utility) {
            Self.expandedImportURLs(urls, kind: kind)
        }
        let expanded = await withTaskCancellationHandler(operation: {
            await expansionTask.value
        }, onCancel: {
            expansionTask.cancel()
        })
        if Task.isCancelled {
            statusMessage = "Import cancelled."
            return
        }
        guard !expanded.isEmpty else {
            statusMessage = "No audio files were found."
            return
        }
        statusMessage = "Adding \(expanded.count) file"
            + (expanded.count == 1 ? "…" : "s…")
        await addFiles(urls: expanded, kind: kind)
    }

    /// Add Mac files to the staged library and recompute the plan.
    ///
    /// The path is placed under the folder for `kind` because the device infers
    /// its kinds from those prefixes (`Music/`, `Podcasts/`, `Audiobooks/`,
    /// `Games/`). The bytes, format, rate and depth come from the file itself; a
    /// file whose hash cannot be read is left out rather than given an identity
    /// that would make it compare equal to something else. Returns how many
    /// files were actually staged.
    @discardableResult
    public func addFiles(urls: [URL], kind: LibraryKind = .music) async -> Int {
        guard !isSyncing, !isSyncStarting else {
            statusMessage = "Wait for the current sync to finish."
            return 0
        }
        guard !urls.isEmpty else { return 0 }
        activeImports += 1
        defer { activeImports -= 1 }

        // The panel can be the first thing the app does; idempotently make sure
        // the monitor has looked at /Volumes before the plan is computed.
        monitor.startMonitoring()

        var added = 0
        var skipped = 0
        for url in urls {
            if Task.isCancelled { break }

            guard let facts = await AudioInspection.inspect(url) else {
                skipped += 1
                continue
            }
            if Task.isCancelled { break }
            // A second import can finish while inspection awaits the file.
            if stagedRecords[facts.hash] != nil {
                skipped += 1
                continue
            }

            let path = destinationPath(for: url, kind: kind,
                                       hash: facts.hash,
                                       format: facts.format,
                                       sampleRate: facts.sampleRate)
            let track = Track(contentHash: facts.hash,
                              path: path,
                              bytes: facts.bytes,
                              format: facts.format,
                              sampleRate: facts.sampleRate,
                              bitDepth: facts.bitDepth,
                              kind: kind)
            // M10: insert the record and append the order BEFORE any await,
            // so a concurrent import can never append the same ContentHash
            // twice to stagedOrder. The lyrics are prepared after the insert
            // and set onto the record in place.
            stagedRecords[facts.hash] = StagedTrack(
                track: track,
                sourceURL: url,
                channels: facts.channels,
                lyrics: nil)
            stagedOrder.append(facts.hash)
            let lyrics = await prepareLyrics(for: url)
            if Task.isCancelled { break }
            if let lyrics {
                setStagedLyrics(lyrics, for: facts.hash)
            }
            added += 1
        }

        recomputePlan()

        if Task.isCancelled {
            statusMessage = "Import cancelled. Kept \(added) added files."
        } else if added > 0 && skipped > 0 {
            statusMessage = "Added \(added); skipped \(skipped)."
        } else if added > 0 {
            statusMessage = added == 1 ? "Added 1 file." : "Added \(added) files."
        } else if skipped > 0 {
            statusMessage = "No files were added."
        }
        return added
    }
    /// Remove one staged track by the only identity it has (§7.7).
    public func removeStagedTrack(id: ContentHash) {
        guard !isSyncing, !isSyncStarting else {
            statusMessage = "Wait for the current sync to finish."
            return
        }

        stagedRecords.removeValue(forKey: id)
        stagedOrder.removeAll { $0 == id }
        if selectedTrackID == id.hex {
            selectedTrackID = nil
        }
        recomputePlan()
    }

    /// Re-hash, re-stage and invalidate caches after the Tag Editor rewrites
    /// staged files (H4 + H5).
    ///
    /// For each edited file URL, finds the matching `stagedRecords` entry by
    /// `sourceURL.standardizedFileURL`, re-runs `AudioInspection.inspect(url:)`
    /// off the main actor to compute the NEW `ContentHash`, new size and
    /// metadata, then replaces the `StagedTrack` under the new hash —
    /// preserving its exact position in `stagedOrder`, playlist references
    /// (which are path-based and unchanged), and staged lyrics. The old hash
    /// entry is removed. Both old and new hashes are evicted from
    /// `LibraryCatalog.shared` and `fetchedCovers` so no view reads stale
    /// facts or artwork. Finally the plan is recomputed.
    ///
    /// Observation: `stagedRecords` and `stagedOrder` are `@Observable` store
    /// properties, so mutating them here is what re-renders every view that
    /// reads the staged library — no separate generation counter is needed.
    public func refreshEditedTracks(urls: [URL]) async {
        guard !urls.isEmpty else { return }
        guard !isSyncing, !isSyncStarting else {
            statusMessage = "Wait for the current sync to finish."
            return
        }

        var changed = false

        for url in urls {
            if Task.isCancelled { break }
            let standardizedURL = url.standardizedFileURL

            // Find the staged record whose Mac source is this file.
            guard let (oldHash, record) = stagedRecords.first(where: {
                $0.value.sourceURL.standardizedFileURL == standardizedURL
            }) else { continue }

            // Re-inspect off the main actor to compute the new content hash,
            // byte size, format, rate, depth and channel count.
            guard let facts = await AudioInspection.inspect(standardizedURL) else {
                continue
            }
            if Task.isCancelled { break }
            let newHash = facts.hash

            let updatedTrack = Track(
                contentHash: newHash,
                path: record.track.path,
                bytes: facts.bytes,
                format: facts.format,
                sampleRate: facts.sampleRate,
                bitDepth: facts.bitDepth,
                kind: record.track.kind
            )

            if newHash == oldHash {
                // Same bytes — refresh size and technical facts in place.
                stagedRecords[oldHash] = StagedTrack(
                    track: updatedTrack,
                    sourceURL: record.sourceURL,
                    channels: facts.channels,
                    lyrics: record.lyrics
                )
            } else {
                // Hash changed — re-key the record, preserving the exact
                // position in stagedOrder. Playlist references are path-based
                // and the path is unchanged, so they need no rewrite.
                if let index = stagedOrder.firstIndex(of: oldHash) {
                    stagedOrder[index] = newHash
                }
                stagedRecords.removeValue(forKey: oldHash)
                stagedRecords[newHash] = StagedTrack(
                    track: updatedTrack,
                    sourceURL: record.sourceURL,
                    channels: facts.channels,
                    lyrics: record.lyrics
                )

                // Evict both old and new hashes from every cache so no view
                // reads facts or artwork computed from the pre-edit bytes.
                LibraryCatalog.shared.invalidate(contentHash: oldHash)
                LibraryCatalog.shared.invalidate(contentHash: newHash)
                fetchedCovers.removeValue(forKey: oldHash)
                fetchedCovers.removeValue(forKey: newHash)

                // Keep the store-level selection pointing at the live hash.
                if selectedTrackID == oldHash.hex {
                    selectedTrackID = newHash.hex
                }
            }
            changed = true
        }

        guard changed, !Task.isCancelled else { return }
        recomputePlan()
    }
    internal static func plannedDestinationExtension(
        for urlExtension: String,
        kind: LibraryKind,
        format: AudioFormat,
        blanketAAC320: Bool = false,
        sampleRate: UInt32 = 44_100
    ) -> String {
        // The blanket switch is on at staging time: every audio kind it
        // applies to lands as AAC `.m4a`, whatever the source extension was.
        if blanketAAC320, kind != .games, kind != .settings,
           format.deviceDecodable {
            return "m4a"
        }
        // A non-native-rate MP3 is converted to AAC-LC at sync (see
        // `Track.transformation`): its destination is `.m4a` from staging,
        // so plan item, file and index record all name the container the
        // device will actually decode. The default rate is native, so a
        // caller that did not measure one keeps the source extension.
        if kind != .games, kind != .settings, format == .mp3,
           !DeviceLimits.isNativePlayableRate(sampleRate) {
            return "m4a"
        }
        if kind != .games && kind != .settings && !format.deviceDecodable {
            switch TranscodePolicy.conversionContainer(for: format) {
            case .alac, .aacLC:
                return "m4a"
            case .mp3:
                return "mp3"
            case .flac:
                return "flac"
            case .wav:
                return "wav"
            case .aiff:
                return "aiff"
            case .vorbis, .opus, .heAAC, .wma, .ape, .dsd, .unknown:
                break
            }
        }
        return urlExtension
    }
    func destinationPath(for url: URL, kind: LibraryKind,
                                 hash: ContentHash,
                                 format: AudioFormat = .unknown,
                                 sampleRate: UInt32 = 44_100,
                                 excludingStagedHash: ContentHash? = nil,
                                 additionalTakenPaths: Set<String> = []) -> String {
        let folder = Self.folder(for: kind)
        let base = url.deletingPathExtension().lastPathComponent
        // The blanket switch is a staging-time fact: a file staged while
        // "convert everything to AAC 320" is on lands as `.m4a` from the
        // first plan, so the plan item, the index record and the file on
        // the volume all name the AAC container.
        let extensionName = Self.plannedDestinationExtension(
            for: url.pathExtension,
            kind: kind,
            format: format,
            blanketAAC320: convertAllToAAC320,
            sampleRate: sampleRate)
        let safeBase = base.isEmpty ? "track-\(hash.hex.prefix(8))" : base
        let initialName = extensionName.isEmpty
            ? safeBase
            : "\(safeBase).\(extensionName)"

        // Cross-session dedup: a destination taken only on the device —
        // written by an earlier session, so no staged track names it —
        // collides just as much as one taken in this session. Without this
        // check the new file would be planned onto the device's path and
        // refused (or, worse, overwrite it). The one exception is the
        // device entry that already holds *this* content: its path is
        // this track's path, and renaming the staged track away from it
        // would turn a no-op held match into a pointless move.
        func taken(_ folded: String) -> Bool {
            if additionalTakenPaths.contains(folded) { return true }
            if stagedTracks.contains(where: {
                $0.contentHash != excludingStagedHash
                    && Self.foldedPathKey($0.path) == folded
            }) { return true }
            return deviceSnapshot.entries.contains(where: { entry in
                guard Self.foldedPathKey(entry.path) == folded else {
                    return false
                }
                // The device entry holding THIS content keeps its path —
                // by its (identity-corrected) source hash, or by the raw
                // device hash through the merged identity map, which is
                // what makes cross-session dedup work for a file an
                // earlier session wrote reduced/converted.
                if entry.sourceHash == hash { return false }
                let rawDeviceHash = deviceFileHashByPath[entry.path]
                    ?? entry.sourceHash
                if sourceHashByDeviceHash[rawDeviceHash] == hash {
                    return false
                }
                return true
            })
        }

        var candidate = "\(folder)/\(initialName)"
        var counter = 2
        while taken(Self.foldedPathKey(candidate)) {
            let name = extensionName.isEmpty
                ? "\(safeBase) \(counter)"
                : "\(safeBase) \(counter).\(extensionName)"
            candidate = "\(folder)/\(name)"
            counter += 1
        }
        // HFS+ stores names decomposed, and the index paths and playlist
        // paths are built the same way, so the destination is spelled NFD:
        // a composed Mac name would otherwise name a file the volume holds
        // under its decomposed bytes.
        return candidate.decomposedStringWithCanonicalMapping
    }

    /// Re-derive every staged track's destination path after the blanket AAC
    /// switch changes (CC13). The staged path is a staging-time fact, but the
    /// planner picks the container from the switch as it stands at plan time:
    /// a track staged as `.m4a` while the switch was on, and planned after it
    /// was turned off, would have its original bytes copied under an `.m4a`
    /// name. Re-deriving through the same `destinationPath` rule keeps the
    /// staged path, the plan item and the index record naming one container
    /// in both directions. Playlist rows name tracks by path, so references
    /// to a path that changed are rewritten to its new spelling.
    func rederiveStagedDestinationPaths() {
        guard !stagedOrder.isEmpty else { return }
        var claimed: Set<String> = []
        var remapped: [String: String] = [:]    // folded old path -> new path
        for hash in stagedOrder {
            guard let record = stagedRecords[hash] else { continue }
            let track = record.track
            let newPath = destinationPath(for: record.sourceURL,
                                          kind: track.kind,
                                          hash: track.contentHash,
                                          format: track.format,
                                          sampleRate: track.sampleRate,
                                          excludingStagedHash: hash,
                                          additionalTakenPaths: claimed)
            claimed.insert(Self.foldedPathKey(newPath))
            guard newPath != track.path else { continue }
            remapped[Self.foldedPathKey(track.path)] = newPath
            stagedRecords[hash] = StagedTrack(
                track: Track(contentHash: track.contentHash,
                             path: newPath,
                             bytes: track.bytes,
                             format: track.format,
                             sampleRate: track.sampleRate,
                             bitDepth: track.bitDepth,
                             kind: track.kind),
                sourceURL: record.sourceURL,
                channels: record.channels,
                lyrics: record.lyrics)
        }
        guard !remapped.isEmpty else { return }
        var playlistsChanged = false
        for index in playlists.indices {
            var list = playlists[index]
            var changed = false
            for pathIndex in list.trackPaths.indices {
                if let newPath = remapped[Self.foldedPathKey(list.trackPaths[pathIndex])] {
                    list.trackPaths[pathIndex] = newPath
                    changed = true
                }
            }
            if changed {
                playlists[index] = list
                playlistsChanged = true
            }
        }
        if playlistsChanged {
            markPlaylistsDirty()
        }
    }

    static func folder(for kind: LibraryKind) -> String {
        switch kind {
        case .music: return "Music"
        case .podcasts: return "Podcasts"
        case .audiobooks: return "Audiobooks"
        case .games: return "Games"
        case .settings: return "Settings"
        }
    }
    /// §7.7's "this is 14 GB too much", with the number a person can read.
    static func byteText(_ bytes: UInt64) -> String {
        let formatter = ByteCountFormatter()
        formatter.countStyle = .file
        formatter.allowedUnits = bytes >= 1_000_000_000
            ? [.useGB] : [.useMB, .useKB]
        return formatter.string(fromByteCount: Int64(clamping: bytes))
    }
}
