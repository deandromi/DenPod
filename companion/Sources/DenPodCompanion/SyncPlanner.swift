// DenPod companion — the arithmetic of §7.7, in one pure function.
//
// Everything the sync decides comes out of here: what is already there, what is
// sent as it is, what is reduced, what is converted, what is removed, what a
// rename costs (nothing), which rename the volume refuses to recognise at all,
// which write would truncate a file the plan still holds, which rename would land
// on a path the plan has already filled, how much room the plan needs, and the
// count §7.6 puts in the corner. Nothing in
// this file touches a disk, a window or a GPU, which is what makes it testable and
// what makes "everything is calculated before anything starts" a fact of the type
// rather than a promise about the code.

import Foundation

public enum SyncPlanner {

    /// Decide a whole sync.
    ///
    /// - Parameters:
    ///   - library: the Mac's library, in the order it should be written (§9.11:
    ///     albums contiguous, in play order). The plan keeps that order inside
    ///     each group of actions.
    ///   - device: what the device holds and how much room is left.
    ///   - transformedBytes: for tracks whose [`Transformation`] is not
    ///     `.none`, what the rewritten file will occupy. A missing entry means
    ///     the size is not known yet, and the plan says so rather than guess.
    ///   - removeUnlistedDeviceEntries: when `true` (the default mirror-library
    ///     mode), device entries absent from `library` are scheduled for
    ///     removal. Pass `false` for additive session staging so pre-existing
    ///     device tracks and their paths stay intact.
    ///   - convertAllToAAC320: §7.7's blanket switch. When `true`, a file the
    ///     device can already play becomes a `.convertToAAC320` line instead of
    ///     a copy or a reduction, with its destination rewritten to `.m4a`.
    ///     The intent rides on the line (`Action.convertToAAC320`), so the
    ///     transcoder, the executor and the index writer all agree the target
    ///     is AAC-LC at 320 kbps whatever the source container was.
    ///   - lyricsByTrack: each track's already-normalised lyrics, keyed by
    ///     the track's content hash. A track with an entry gains a `.lrc`
    ///     line beside its audio line — a copy when the device does not hold
    ///     those bytes at that path, a rename when the audio itself renames
    ///     and the sidecar can move with it, nothing when the device already
    ///     holds exactly those bytes there. Keyed apart from `Track` because
    ///     the lyrics are different bytes with their own identity, written
    ///     beside the track rather than inside it.
    ///   - removeDeviceHashes: explicitly selected device content to remove,
    ///     matched against `DeviceEntry.sourceHash`. Unlike
    ///     `removeUnlistedDeviceEntries`, selection is per entry: in additive
    ///     mode it deletes exactly the chosen device tracks and leaves every
    ///     other existing track alone. A selected track's derived `.lrc`
    ///     sidecar is removed with it. Default empty leaves every existing
    ///     caller's behaviour unchanged.
    ///   - removeDevicePaths: explicitly selected device paths to remove.
    ///     Matching uses §9.4's volume fold — case-insensitive and
    ///     Unicode-canonical (`foldedDevicePath`) — so a selection spelled
    ///     with another case or NFC/NFD composition names the same file.
    ///     Like `removeDeviceHashes`, a selected audio entry's matching `.lrc`
    ///     sidecar is removed too. Default empty.
    ///
    /// When a selected device entry is also named by a library track (same
    /// content and same destination, or explicit hash selection), the
    /// library line is skipped for this plan rather than deleting the chosen
    /// file and immediately writing it back. A different library track at
    /// the same path still runs after the removal, so replacement works.
    public static func plan(library: [Track],
                            device: DeviceSnapshot,
                            transformedBytes: [ContentHash: UInt64] = [:],
                            removeUnlistedDeviceEntries: Bool = true,
                            convertAllToAAC320: Bool = false,
                            lyricsByTrack: [ContentHash: LyricsSupply] = [:],
                            removeDeviceHashes: Set<ContentHash> = [],
                            removeDevicePaths: Set<String> = [])
        -> SyncPlan
    {
        // One entry per source hash. A second device file claiming the same
        // source is a leftover of an interrupted sync, and leaving it there would
        // make the device hold two of one track — so it is removed rather than
        // silently preferred.
        var bySource: [ContentHash: DeviceEntry] = [:]
        var duplicates: [DeviceEntry] = []
        for entry in device.entries {
            if bySource[entry.sourceHash] == nil {
                bySource[entry.sourceHash] = entry
            } else {
                duplicates.append(entry)
            }
        }

        // Explicit selective removals: the entries a person chose on the
        // device browse list. Paths fold exactly as §9.4's volume resolves
        // them, so a selection under another case or Unicode composition
        // still names the file the snapshot holds.
        let selectedFoldedPaths = Set(removeDevicePaths.map(foldedDevicePath))
        let allSelectedEntries = device.entries.filter { entry in
            removeDeviceHashes.contains(entry.sourceHash)
                || selectedFoldedPaths.contains(foldedDevicePath(entry.path))
        }
        let selectedPrimaryKeys = bySource.compactMap { hash, entry -> ContentHash? in
            (removeDeviceHashes.contains(hash)
                || selectedFoldedPaths.contains(foldedDevicePath(entry.path)))
                ? hash : nil
        }
        var selectedEntries: [DeviceEntry] = []
        for hash in selectedPrimaryKeys {
            if let entry = bySource.removeValue(forKey: hash) {
                selectedEntries.append(entry)
            }
        }
        selectedEntries.sort { $0.path < $1.path }
        let selectedHashesOnDevice = Set(
            allSelectedEntries.map(\.sourceHash)
                .filter { removeDeviceHashes.contains($0) })

        // A library track whose destination is one of the selected removals
        // would be deleted and written straight back in the same sync. It is
        // skipped for this plan; a library track with different content at
        // the same path still runs, after the removal vacates the name.
        func libraryTrackWasSelectedForRemoval(_ track: Track) -> Bool {
            if removeDeviceHashes.contains(track.contentHash),
               selectedHashesOnDevice.contains(track.contentHash) {
                return true
            }
            let destination = effectiveDestinationPath(
                for: track, convertAllToAAC320: convertAllToAAC320)
            let foldedDestination = foldedDevicePath(destination)
            return allSelectedEntries.contains { entry in
                entry.sourceHash == track.contentHash
                    && foldedDevicePath(entry.path) == foldedDestination
            }
        }

        var copies: [PlanItem] = []
        var reductions: [PlanItem] = []
        var conversions: [PlanItem] = []
        var renames: [PlanItem] = []
        var replacementRemovals: [PlanItem] = []
        var replacementFreedBytes: UInt64 = 0
        var refusals: [PlanRefusal] = []

        // The device's lyric sidecars by the path the volume resolves them to
        // (§9.4 folds case, as `volumeTreatsAsOnePath` below). The first
        // entry for a folded path is the one the volume holds; a second is a
        // leftover of an interrupted sync, removed below rather than
        // preferred — the same rule the audio duplicates above follow.
        var deviceLyricsByFoldedPath: [String: LyricsDeviceEntry] = [:]
        for entry in device.lyricsEntries.sorted(by: { $0.path < $1.path }) {
            let folded = foldedDevicePath(entry.path)
            if deviceLyricsByFoldedPath[folded] == nil {
                deviceLyricsByFoldedPath[folded] = entry
            }
        }

        var lyricsCopies: [PlanItem] = []
        var lyricsRenames: [PlanItem] = []
        var desiredLyricsFolds: Set<String> = []
        var desiredLyricsHashes: [String: ContentHash] = [:]
        // Folds where the device already holds the exact bytes a kept track
        // supplies, mapped to the device's own spelling. That sidecar occupies
        // its path for the rest of the plan (seeded into `occupied` below), so
        // a second track deriving the same stem is refused by name instead of
        // being admitted over the first track's words — the alternation SC3
        // describes. A track whose update differs from the held bytes plans a
        // copy as always and never lands in this dictionary, so legitimate
        // same-track updates are not refused.
        var deviceHeldLyricsOccupancy: [String: String] = [:]
        // Folds a lyrics rename moves away from: still on the device when the
        // removals run, and the rename needs the file, so the stale-removal
        // pass below must leave them — as a track's own rename is consumed
        // from `bySource` rather than removed. Built from the renames that
        // were actually admitted, after the admission pass: a refused rename
        // moves nothing, and its source is then handled by the same mirror
        // rule as any other unwanted sidecar (SC4).
        var renamedAwayLyricsFolds: Set<String> = []
        var lyricsWarnings: [LyricsWarningRecord] = []

        // Decide one track's `.lrc` line. `held` and `audioWillRename` are
        // what the audio decision above settled: a sidecar already at the
        // desired path with the supply's bytes needs nothing however the
        // audio moved; a sidecar at the old stem of a renaming track moves
        // with it (a rename is not a transfer, §7.7, for the words either);
        // anything else is a copy, sized and fitted like any transfer.
        func decideLyrics(track: Track, held: DeviceEntry?,
                          audioWillRename: Bool) {
            guard let supply = lyricsByTrack[track.contentHash] else { return }
            let desiredPath = DenPodLyrics.devicePath(forTrackPath: track.path)
            let desiredFolded = foldedDevicePath(desiredPath)
            desiredLyricsFolds.insert(desiredFolded)
            desiredLyricsHashes[desiredFolded] = supply.contentHash
            for warning in supply.warnings {
                lyricsWarnings.append(LyricsWarningRecord(
                    trackHash: track.contentHash, lyricsPath: desiredPath,
                    warning: warning))
            }

            if let existing = deviceLyricsByFoldedPath[desiredFolded],
               existing.sourceHash == supply.contentHash {
                // The device already holds this track's words at the desired
                // path, so no line is planned — and the held sidecar occupies
                // the path for every later claimant (SC3).
                deviceHeldLyricsOccupancy[desiredFolded] = existing.path
                return
            }
            if audioWillRename, let held {
                let oldPath = DenPodLyrics.devicePath(forTrackPath: held.path)
                let oldFolded = foldedDevicePath(oldPath)
                if oldFolded != desiredFolded,
                   let stale = deviceLyricsByFoldedPath[oldFolded],
                   stale.sourceHash == supply.contentHash {
                    lyricsRenames.append(PlanItem(
                        action: .rename(from: stale.path),
                        sourceHash: supply.contentHash, path: desiredPath,
                        bytes: nil, kind: track.kind))
                    return
                }
            }
            lyricsCopies.append(PlanItem(action: .copy,
                                         sourceHash: supply.contentHash,
                                         path: desiredPath,
                                         bytes: supply.bytes, kind: track.kind))
        }

        // The paths this plan keeps at the spelling the device has. A matched
        // entry stays there until the renames run, and every transfer runs before
        // them, so a write that the volume resolves onto one of these would
        // truncate a file the plan still needs. A removal's path is absent on
        // purpose: removals run first and vacate theirs.
        //
        // Keyed by the folded path (`lowercased()`, exactly the fold
        // `volumeTreatsAsOnePath` compares with) so a collision check is one
        // dictionary lookup instead of a linear scan over every destination
        // already admitted — O(1) where the scan was O(N) per line. The value
        // is the first spelling inserted for that fold, which is the spelling
        // the old first-match scan named in a refusal.
        var heldPathsByFoldedPath: [String: String] = [:]

        for track in library {
            if libraryTrackWasSelectedForRemoval(track) {
                continue
            }
            let desiredPath = effectiveDestinationPath(
                for: track, convertAllToAAC320: convertAllToAAC320)
            if let held = bySource[track.contentHash] {
                let blanketRequired = convertAllToAAC320
                    && track.blanketConversionApplies
                let deliveredAAC320 = held.path == desiredPath
                    && held.format == .aacLC
                    && (held.bitrateKilobits ?? 0) >= 320
                if blanketRequired && !deliveredAAC320 {
                    // Source identity alone does not prove the delivered format.
                    // Vacate the old file first; the conversion below may then
                    // publish without overwriting bytes a failed removal left.
                    _ = bySource.removeValue(forKey: track.contentHash)
                    replacementRemovals.append(PlanItem(
                        action: .remove, sourceHash: held.sourceHash,
                        path: held.path, bytes: 0, kind: held.kind))
                    replacementFreedBytes += held.bytes
                } else {
                    _ = bySource.removeValue(forKey: track.contentHash)
                    let folded = foldedDevicePath(held.path)
                    if heldPathsByFoldedPath[folded] == nil {
                        heldPathsByFoldedPath[folded] = held.path
                    }

                    // §7.7: the content is what identifies a track, so a different
                    // path is a move and not a transfer.
                    var audioWillRename = false
                    if held.path != desiredPath {
                        // …unless the volume cannot tell the two paths apart. §9.4's
                        // music volume is HFS+, which resolves case-insensitively, so
                        // `Music/A.flac` and `Music/a.flac` are one file and the
                        // executor refuses the move as `destinationOccupied`. Refusing
                        // it here is the honest version: no failure is recorded for a
                        // track that is already on the device under the other case.
                        if volumeTreatsAsOnePath(held.path, desiredPath) {
                            refusals.append(.caseOnlyRename(heldPath: held.path,
                                                            path: desiredPath))
                        } else {
                            renames.append(PlanItem(action: .rename(from: held.path),
                                                    sourceHash: track.contentHash,
                                                    path: desiredPath, bytes: nil,
                                                    kind: track.kind))
                            audioWillRename = true
                        }
                    }
                    decideLyrics(track: track, held: held,
                                 audioWillRename: audioWillRename)
                    continue
                }
            }

            // §7.7's blanket switch: a file the device already plays is
            // re-encoded anyway, because the person wants the space. It is
            // checked before the ordinary transformation so a file that would
            // only have been reduced is converted instead, and it is checked
            // after the held match so a file already on the device is not
            // planned twice under one content hash.
            if convertAllToAAC320, track.blanketConversionApplies {
                conversions.append(PlanItem(
                    action: .convertToAAC320,
                    sourceHash: track.contentHash,
                    path: effectiveDestinationPath(
                        for: track, convertAllToAAC320: convertAllToAAC320),
                    bytes: transformedBytes[track.contentHash],
                    kind: track.kind))
                decideLyrics(track: track, held: nil, audioWillRename: false)
                continue
            }

            switch track.transformation {
            case .none:
                copies.append(PlanItem(action: .copy,
                                       sourceHash: track.contentHash,
                                       path: track.path, bytes: track.bytes,
                                       kind: track.kind))
            case let .reduce(rate, depth):
                reductions.append(PlanItem(action: .reduce(rate: rate,
                                                           depth: depth),
                                            sourceHash: track.contentHash,
                                            path: track.path,
                                            bytes: transformedBytes[track.contentHash],
                                            kind: track.kind))
            case .convert:
                conversions.append(PlanItem(action: .convert,
                                             sourceHash: track.contentHash,
                                             path: effectiveDestinationPath(
                                                 for: track,
                                                 convertAllToAAC320: convertAllToAAC320),
                                             bytes: transformedBytes[track.contentHash],
                                             kind: track.kind))
            }
            decideLyrics(track: track, held: nil, audioWillRename: false)
        }

        // Every transfer runs before every rename, so the paths above are still
        // occupied when the writes happen — and §9.4's volume folds case, so a
        // write to a folded spelling of one of them truncates the file. Refuse
        // that line by name; the plan's order is load-bearing for `fit` (§7.7),
        // so the later line is what gives way. The same pass refuses the second of
        // two transfers that resolve to one file, because the earlier one's bytes
        // would be truncated before the sync could report either. See
        // `PlanRefusal.transferOntoHeldPath`.
        var occupied = heldPathsByFoldedPath
        if !removeUnlistedDeviceEntries {
            for entry in bySource.values.sorted(by: { $0.path < $1.path }) {
                let folded = foldedDevicePath(entry.path)
                if occupied[folded] == nil {
                    occupied[folded] = entry.path
                }
            }
        }
        copies = admitted(copies, occupied: &occupied,
                          refusing: PlanRefusal.transferOntoHeldPath,
                          refusals: &refusals)
        reductions = admitted(reductions, occupied: &occupied,
                              refusing: PlanRefusal.transferOntoHeldPath,
                              refusals: &refusals)
        conversions = admitted(conversions, occupied: &occupied,
                               refusing: PlanRefusal.transferOntoHeldPath,
                               refusals: &refusals)
        // A `.lrc` copy is a transfer like the audio it sits beside, and the
        // stems can collide: `song.flac` and `song.mp3` in one folder both
        // derive `song.lrc`, which on this volume is one file. The earlier
        // line keeps it and the later is refused by name, never truncated
        // over silently — the same rule two audio transfers follow above.
        //
        // A sidecar the device already holds for a track this plan keeps
        // occupies its path too (SC3). Without this seed the track that
        // already holds the path plans no line of its own, so nothing marked
        // it occupied and a second track deriving the same stem was admitted
        // over those bytes — after which the next plan admitted the first
        // track's copy back over the second's, alternating the winner on
        // every sync. The held bytes win consistently now, and the later
        // claimant is refused by name.
        for (folded, path) in deviceHeldLyricsOccupancy
        where occupied[folded] == nil {
            occupied[folded] = path
        }
        lyricsCopies = admitted(lyricsCopies, occupied: &occupied,
                                refusing: PlanRefusal.transferOntoHeldPath,
                                refusals: &refusals)

        // A rename runs after every transfer, so a transfer's destination is
        // occupied when it moves — and the device's paths are too until the renames
        // vacate them. A rename whose destination folds onto any of those would be
        // refused by the executor as `destinationOccupied`, on this plan and on
        // every later one, so it is refused here instead: the earlier line keeps
        // the path. See `PlanRefusal.renameOntoHeldPath`.
        renames = admitted(renames, occupied: &occupied,
                           refusing: PlanRefusal.renameOntoHeldPath,
                           refusals: &refusals)
        // The device's own sidecars occupy their paths for the rename pass
        // (SC4). A lyrics rename whose destination `.lrc` the device already
        // holds would be refused by the executor as `destinationOccupied` on
        // this plan and on every later one, leaving the old and the new
        // sidecar both stale; the conflict is reported here by name instead.
        // A destination already holding the supply's own bytes never reaches
        // this pass — `decideLyrics` returns early for it — and a rename whose
        // destination is free is unaffected, because only folded paths the
        // device actually holds are seeded.
        for (folded, entry) in deviceLyricsByFoldedPath
        where occupied[folded] == nil {
            occupied[folded] = entry.path
        }
        lyricsRenames = admitted(lyricsRenames, occupied: &occupied,
                                 refusing: PlanRefusal.renameOntoHeldPath,
                                 refusals: &refusals)
        // Only an admitted rename protects its source from the removal passes
        // below. A refused rename moves nothing, so its source fold is released
        // and the stale sidecar left at the old stem is removed by the same
        // mirror rule as any other sidecar no supplied track wants (SC4's "old
        // path handled consistently").
        renamedAwayLyricsFolds = Set(lyricsRenames.compactMap { item -> String? in
            if case let .rename(from) = item.action {
                return foldedDevicePath(from)
            }
            return nil
        })

        // Whatever the device still holds was not consumed by a library track:
        // remove unlisted entries only when `removeUnlistedDeviceEntries` is
        // true; leftover duplicates from interrupted syncs are always removed.
        var removals: [PlanItem] = []
        var freed: UInt64 = replacementFreedBytes
        let removalCandidates: [DeviceEntry]
        if removeUnlistedDeviceEntries {
            // Mirror mode keeps its existing order (unlisted sorted, then
            // duplicates), with any explicitly selected primary entries
            // folded into the sorted unlisted group.
            removalCandidates = (bySource.values.sorted(by: { $0.path < $1.path })
                + selectedEntries).sorted(by: { $0.path < $1.path }) + duplicates
        } else {
            // Additive mode removes exactly the explicit selection; pre-existing
            // unselected tracks stay intact, while leftover duplicates still go
            // as §7.3's one-library rule requires.
            removalCandidates = selectedEntries + duplicates
        }
        for entry in removalCandidates {
            removals.append(PlanItem(action: .remove, sourceHash: entry.sourceHash,
                                      path: entry.path, bytes: 0,
                                      kind: entry.kind))
            freed += entry.bytes
        }

        // Sidecars follow the same mirror rule as their tracks: in mirror
        // mode a `.lrc` no supplied track wants — its track left the library,
        // or its lyrics were taken away — is removed with it, before the
        // transfers that spend the room. Additive staging leaves them, as it
        // leaves unlisted audio. A folded duplicate the dictionary above did
        // not keep is removed either way it was found: the volume holds one
        // file at that path, and a second record of it is not a second file
        // to keep.
        var lyricsRemovals: [PlanItem] = []
        var removedLyricsFolds: Set<String> = []
        let keptLyricsPaths = Set(deviceLyricsByFoldedPath.values.map(\.path))
        if removeUnlistedDeviceEntries {
            for entry in device.lyricsEntries.sorted(by: { $0.path < $1.path })
            where !renamedAwayLyricsFolds.contains(foldedDevicePath(entry.path))
                && (!desiredLyricsFolds.contains(foldedDevicePath(entry.path))
                    || !keptLyricsPaths.contains(entry.path)) {
                lyricsRemovals.append(PlanItem(
                    action: .remove, sourceHash: entry.sourceHash,
                    path: entry.path, bytes: 0, kind: entry.kind))
                removedLyricsFolds.insert(foldedDevicePath(entry.path))
                freed += entry.bytes
            }
        }

        // Explicitly selected audio takes its matching `.lrc` sidecar with
        // it, even in additive mode. A directly selected `.lrc` path or hash
        // is honoured as well. If a library track still wants that exact
        // sidecar bytes at the same folded path, it stays: removing it would
        // leave the kept track without the words that were already correct.
        var selectedLyricsFolds: Set<String> = []
        for entry in allSelectedEntries {
            selectedLyricsFolds.insert(foldedDevicePath(
                DenPodLyrics.devicePath(forTrackPath: entry.path)))
        }
        for path in removeDevicePaths {
            selectedLyricsFolds.insert(foldedDevicePath(path))
        }
        for entry in device.lyricsEntries
        where removeDeviceHashes.contains(entry.sourceHash) {
            selectedLyricsFolds.insert(foldedDevicePath(entry.path))
        }
        for entry in device.lyricsEntries.sorted(by: { $0.path < $1.path }) {
            let folded = foldedDevicePath(entry.path)
            guard selectedLyricsFolds.contains(folded),
                  !removedLyricsFolds.contains(folded),
                  !renamedAwayLyricsFolds.contains(folded),
                  desiredLyricsHashes[folded] != entry.sourceHash else { continue }
            lyricsRemovals.append(PlanItem(
                action: .remove, sourceHash: entry.sourceHash,
                path: entry.path, bytes: 0, kind: entry.kind))
            removedLyricsFolds.insert(folded)
            freed += entry.bytes
        }

        // §7.7: "Playable files go first; the queue is then topped up as
        // conversions finish." The order here is that sentence, with one thing in
        // front of it that the sentence does not mention and the arithmetic
        // cannot work without: `fit` counts `freedBytes`, so the removals have to
        // run before the copies that spend what they give back. The plan that only
        // fits because of its removals is then a plan that fits on the disk, not
        // one that fills it halfway — and the removals are exactly the content the
        // library no longer has (§7.3's one library), so moving them earlier never
        // deletes something the sync is about to write. Renames move no data and
        // stay at the end with the other action that does not transfer.
        let items = replacementRemovals + removals + lyricsRemovals + copies
            + reductions + conversions + lyricsCopies + renames + lyricsRenames

        var required: UInt64 = 0
        var unknown = 0
        for item in items where item.transfers {
            if let bytes = item.bytes {
                required += bytes
            } else {
                unknown += 1
            }
        }

        return SyncPlan(items: items, requiredBytes: required, freedBytes: freed,
                        unknownSizes: unknown, freeBytes: device.freeBytes,
                        refusals: refusals, lyricsWarnings: lyricsWarnings)
    }

    /// The path a library track's file will occupy on the device. A blanket
    /// AAC 320 conversion and a low-rate MP3's automatic conversion both
    /// write AAC-LC in `.m4a`, whatever path the track carries — staging
    /// already names the `.m4a` destination, and this makes a directly
    /// constructed track (a plan built by hand, a test) agree with it:
    /// plan item, file on the volume and index record name one container.
    /// Every other track keeps its path, including a refused-format
    /// conversion, whose staging-time extension already is the target's.
    ///
    /// Public so export surfaces (box-set M3U, BA3) can name the same
    /// destination the planner will actually write instead of the raw
    /// staged path.
    public static func effectiveDestinationPath(for track: Track,
                                         convertAllToAAC320: Bool) -> String
    {
        if convertAllToAAC320, track.blanketConversionApplies {
            return blanketAACPath(track.path)
        }
        if track.kind != .games, track.kind != .settings,
           track.format == .mp3,
           !DeviceLimits.isNativePlayableRate(track.sampleRate) {
            return blanketAACPath(track.path)
        }
        return track.path
    }

    /// The destination a blanket AAC 320 conversion writes: the track's path
    /// with its extension replaced by `m4a` (appended when it has none). The
    /// stem is untouched, so the lyric sidecar derived from the track path
    /// still lands beside it.
    static func blanketAACPath(_ path: String) -> String {
        let lastComponentStart = path.lastIndex(of: "/").map { path.index(after: $0) }
            ?? path.startIndex
        let lastComponent = path[lastComponentStart...]
        let stemEnd: String.Index
        if let dot = lastComponent.lastIndex(of: "."), dot != lastComponent.startIndex {
            stemEnd = dot
        } else {
            stemEnd = path.endIndex
        }
        return String(path[..<stemEnd]) + ".m4a"
    }

    /// Keep the lines whose destination the volume does not resolve onto a path the
    /// plan already holds, and refuse the rest by name.
    ///
    /// `occupied` begins with the paths the device keeps and grows with each
    /// admitted line. For transfers that is because the plan runs one write after
    /// another: the second of two writes to a folded spelling would truncate the
    /// first one's bytes before either could be reported. For renames it is because
    /// every transfer has already run and every admitted rename has moved, so their
    /// destinations are as occupied as the device's own paths. `refusing` names the
    /// kind of line that gives way — the refusal case, not a second rule.
    private static func admitted(_ group: [PlanItem],
                                 occupied: inout [String: String],
                                 refusing makeRefusal: (String, String) -> PlanRefusal,
                                 refusals: inout [PlanRefusal]) -> [PlanItem]
    {
        var kept: [PlanItem] = []
        kept.reserveCapacity(group.count)
        for item in group {
            // `occupied` maps the folded destination to the first spelling
            // the plan held for it, so this lookup folds exactly as
            // `volumeTreatsAsOnePath` does (`lowercased()` on both sides)
            // while naming the held spelling a refusal has always named.
            let folded = foldedDevicePath(item.path)
            if let heldPath = occupied[folded] {
                refusals.append(makeRefusal(heldPath, item.path))
            } else {
                kept.append(item)
                occupied[folded] = item.path
            }
        }
        return kept
    }

    /// Does the music volume consider these two spellings one file?
    ///
    /// §9.4's volume is HFS+, whose lookups fold case. Swift's `==` already folds
    /// Unicode composition (it compares canonically), so a pair that reached here
    /// as unequal differs in letters or in something else the volume keeps apart —
    /// and the only folding left to apply is case.
    ///
    /// `lowercased()` and not `.folding(options: .caseInsensitive)`: the latter
    /// expands some letters (ß to ss, ligatures to their parts) and would report
    /// two genuinely different files as one, refusing a rename that would have
    /// worked. `lowercased()` is a per-character mapping, which is the shape of
    /// HFS+'s table, and it is the key this module already folds paths with
    /// (`SortOrder`).
    ///
    /// The two ways this can be wrong are not equal. A false positive refuses a
    /// real rename (the content is still on the device, at a spelling the library
    /// does not use) or a real transfer (the line is refused instead of sent, and
    /// the next plan asks again): both are visible by name and neither loses
    /// content. A false negative is a rename the executor refuses as
    /// `destinationOccupied`, or — worse — a write that truncates a file the plan
    /// still holds. So the comparison is allowed to be slightly too strict and not
    /// too loose.
    private static func volumeTreatsAsOnePath(_ held: String,
                                              _ asked: String) -> Bool
    {
        foldedDevicePath(held) == foldedDevicePath(asked)
    }

    /// The key §9.4's HFS+ music volume resolves two spellings by: Unicode
    /// canonically decomposed and lowercased. Swift's String comparison also
    /// folds canonical composition, but spelling the fold explicitly makes
    /// path selection and collision dictionaries agree with the volume's
    /// normalization-independent identity even before comparison.
    public static func foldedDevicePath(_ path: String) -> String {
        path.decomposedStringWithCanonicalMapping.lowercased()
            .decomposedStringWithCanonicalMapping
    }
}
