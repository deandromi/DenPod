// DenPod companion — CompanionStore extension.

import Foundation
import SwiftUI
import DenPodCompanion

extension CompanionStore {
    // MARK: - §9.9's index

    /// Write `denpod-index` at the root of the music volume, from what the
    /// device holds now.
    ///
    /// The records are the device's files (`deviceSnapshot`), not the staged
    /// list: a track someone put on the volume by hand is part of the library
    /// too, and §7.3 forbids the window keeping a second one. A file this
    /// session wrote takes its metadata from the Mac source that produced it; a
    /// file from an earlier session keeps the record the previous index held;
    /// anything else is an ordinary `Unknown//Unsorted` record, which §9.9 says
    /// is exactly what the flag is for.
    ///
    /// Write an empty valid `/denpod-index` (when absent) and a real
    /// `.denpod/device.json` on a mounted volume. The prepare sheet and the
    /// install wizard call this once the volume is mounted, so a freshly
    /// prepared device never boots to E-09 over a missing index.
    public func writeDeviceBootstrapFiles(at mountURL: URL,
                                          deviceName: String,
                                          version: String?,
                                          bootloader: String?,
                                          boardID: UInt32?) throws {
        try DeviceBootstrap.writeBootstrapFiles(at: mountURL,
                                                deviceName: deviceName,
                                                version: version,
                                                bootloader: bootloader,
                                                boardID: boardID)
    }

    private func indexWriteFailure(_ message: String) -> (note: String, ok: Bool) {
        indexWriteError = message
        return (message, false)
    }

    private func indexWriteSuccess(_ note: String) -> (note: String, ok: Bool) {
        indexWriteError = nil
        return (note, true)
    }

    /// Write the index and `device.json`, reporting success separately from
    /// the sentence: a failed index write is a failed sync (§9.9), never a
    /// "Sync complete" with a footnote.
    /// `expectedDeviceID` pins the write to the reported identity a sync
    /// began for: with it set, an identity change during the record-building
    /// awaits below refuses the write instead of landing this sync's index
    /// (built from the captured device's snapshot and session state) on the
    /// newly mounted device at the reused mount path. Callers that have just
    /// read the currently connected device (the resume path) pass nil.
    /// Limitation: the identity is the BSD disk name or mount path, both
    /// reusable — a same-ID replug is not detected here; full mount identity
    /// is a separate task.
    func writeDeviceIndexChecked(
        expectedDeviceID: String? = nil, analyseAudio: Bool = true
    ) async -> (note: String, ok: Bool) {
        guard let device = monitor.connectedDevice else {
            return indexWriteFailure(" The device index could not be written: "
                + "the DenPod is not connected.")
        }
        if let expectedDeviceID, device.id != expectedDeviceID {
            return indexWriteFailure(" The device index could not be written: "
                + "the connected DenPod changed during the sync.")
        }
        // The snapshot gate, at the write itself: an index built from the
        // not-yet-loaded empty snapshot would erase every record on the
        // volume, so refuse here even if a caller reached us ungated.
        guard isSnapshotLoaded else {
            return indexWriteFailure(" The device index could not be written: "
                + "the DenPod has not been read yet.")
        }
        let indexURL = device.mountURL
            .appendingPathComponent(DenPodIndexWriter.fileName)

        let previous = (try? DenPodIndexWriter.readTracks(at: indexURL)) ?? []

        // CC3: never publish an index built from a snapshot that was not read
        // cleanly. An unclean read may be missing entries — a failed directory
        // listing or hash read looks exactly like an absent file — so the
        // records built below could be a strict subset of what the volume
        // holds, and writing them could replace a larger previous index with
        // a smaller one. The only unclean write still allowed publishes
        // nothing over nothing: no entries in the snapshot (the record loop
        // below appends exactly one record per entry, so this is the same
        // fact as an empty record list) and no previous index to lose. A
        // CLEAN read is the opposite fact — the entries are the whole volume
        // — so any write from it, including repairing an index down to zero
        // records, is allowed. The gate sits before the record loop both to
        // refuse before any per-entry metadata work and to keep the loop's
        // `records` flow exactly as a clean read's.
        let snapshotReadCleanly = deviceSnapshot.readWasClean
        let publishesNothingOverNothing =
            deviceSnapshot.entries.isEmpty && previous.isEmpty
        guard snapshotReadCleanly || publishesNothingOverNothing else {
            return indexWriteFailure(" The device index could not be written: "
                + "the DenPod's last read was incomplete, so the previous index was left untouched.")
        }

        // Keyed by folded path: a record written before paths were spelled
        // NFD, or under another case, is still this entry's record. The
        // hash checks below decide whether it may be reused.
        var previousByPath: [String: DenPodIndexTrack] = [:]
        for record in previous {
            previousByPath[Self.foldedPathKey(record.path)] = record
        }

        var stagedByPath: [String: Track] = [:]
        var stagedBySourceHash: [ContentHash: Track] = [:]
        for track in stagedTracks {
            stagedByPath[Self.foldedPathKey(track.path)] = track
            stagedBySourceHash[track.contentHash] = track
        }

        var records: [DenPodIndexTrack] = []
        var covers: [(hash64: UInt64, source: URL?, fallbackData: Data?)] = []
        records.reserveCapacity(deviceSnapshot.entries.count)

        for entry in deviceSnapshot.entries {
            // Hash-verified reuse, both ways:
            //
            //  * Staged metadata is reused only when the entry's effective
            //    source hash is the staged track's own hash — the entry's
            //    `sourceHash`, corrected through `sourceHashByDeviceHash`
            //    for a file this session wrote reduced/converted (whose
            //    device bytes hash differently), or the path-staged track
            //    whose hash the entry carries. A same-path file with
            //    different content keeps the staged tags out of its record.
            //  * A previous index record is reused only when its stored
            //    low hash still matches the bytes at the path now
            //    (`deviceFileHashByPath` first, else the entry's hash) —
            //    a file replaced behind our back does not inherit the old
            //    record's artist and title.
            let deviceFileHash = deviceFileHashByPath[entry.path]
            let effectiveSourceHash = deviceFileHash
                .flatMap { sourceHashByDeviceHash[$0] } ?? entry.sourceHash
            let stagedTrack = stagedBySourceHash[effectiveSourceHash]
                ?? stagedByPath[Self.foldedPathKey(entry.path)]
            let stagedHashMatches = stagedTrack.map {
                effectiveSourceHash == $0.contentHash || entry.sourceHash == $0.contentHash
            } ?? false
            let record: DenPodIndexTrack
            var sourceURL: URL? = nil
            var matchedStagedHash: ContentHash? = nil
            if let track = stagedTrack, stagedHashMatches {
                record = await indexTrack(for: track, entry: entry,
                                          mountURL: device.mountURL)
                sourceURL = stagedRecords[track.contentHash]?.sourceURL
                matchedStagedHash = track.contentHash
            } else if let kept = previousByPath[Self.foldedPathKey(entry.path)],
                      kept.contentHashLow
                          == (deviceFileHashByPath[entry.path] ?? entry.sourceHash)
                              .contentHashLow {
                record = kept
            } else {
                record = await unknownIndexTrack(
                    for: entry, mountURL: device.mountURL)
            }
            records.append(record)

            // §9.10's covers are named by the record's own hash, so the cover
            // written is the one the device will look up from the record it
            // was just given. Cache fallbacks cover both staged and
            // device-only entries, including a cover persisted by a previous
            // session in the editorial cache.
            var lookupHashes: [ContentHash] = []
            if let matchedStagedHash { lookupHashes.append(matchedStagedHash) }
            lookupHashes.append(effectiveSourceHash)
            lookupHashes.append(entry.sourceHash)
            if let deviceFileHash { lookupHashes.append(deviceFileHash) }
            var fallbackData: Data? = nil
            for hash in lookupHashes {
                if let cached = fetchedCovers[hash] {
                    fallbackData = cached
                    break
                }
                if let cached = cachedArtwork(for: hash) {
                    fallbackData = cached
                    break
                }
            }
            if sourceURL != nil || fallbackData != nil {
                covers.append((record.contentHashLow, sourceURL, fallbackData))
            }
        }

        // The record loop above awaited per entry; recheck the pinned
        // device immediately before anything is written.
        if let expectedDeviceID,
           monitor.connectedDevice?.id != expectedDeviceID {
            return indexWriteFailure(" The device index could not be written: "
                + "the connected DenPod changed during the sync.")
        }

        do {
            let summary = try await Task.detached(priority: .utility) {
                try DenPodIndexWriter.write(records, to: indexURL)
            }.value
            let coverNote = await writeCovers(covers, to: device.mountURL)
            let sonicNote = analyseAudio
                ? await writeProfiles(records, mount: device.mountURL, deviceID: device.id) : ""
            guard monitor.connectedDevice?.id == device.id else {
                return indexWriteFailure(" The connected DenPod changed during analysis.")
            }
            // `.denpod/device.json` keeps the connected device's own
            // version report; only an unknown board may fall back to the
            // active manifest. Fields the new record does not know are
            // preserved by the merge.
            try writeDeviceJSON(for: device)
            let linerNotesSynced = syncPersonalLinerNotes(
                to: device.mountURL, store: personalLinerNotesStore)
            let linerNoteNote = linerNotesSynced > 0
                ? " Personal liner notes synced for \(linerNotesSynced) tracks."
                : ""
            return indexWriteSuccess(" Index written: \(summary.records) record"
                + (summary.records == 1 ? "" : "s")
                + ", \(summary.bytes) bytes." + coverNote + sonicNote
                + linerNoteNote)
        } catch {
            return indexWriteFailure(" The device index could not be written: "
                + error.localizedDescription)
        }
    }

    /// Write `.denpod/device.json` for the connected device. Versions come
    /// only from the device's own report: a manifest describes what an
    /// installation could write, not what is running, and must never replace
    /// a newer report with a stale feed or stamp an update before it lands.
    /// Verified installation paths write their manifest versions explicitly
    /// after read-back. The board is the device's own reported board when it
    /// knows one, else the verified manifest's board, else the fallback board
    /// `1` — never the `0` a missing file used to report.
    func writeDeviceJSON(for device: ConnectedDevice) throws {
        let manifest = activeManifest
        let versionText = nonzeroVersionText(device.version)
        let bootloaderText = nonzeroVersionText(device.bootloaderVersion)
        let boardID: UInt32? = {
            if device.boardID != 0 {
                return device.boardID
            }
            if let manifestBoard = manifest?.boardID, manifestBoard != 0 {
                return manifestBoard
            }
            return 1
        }()
        try DeviceBootstrap.writeDeviceJSON(at: device.mountURL,
                                            deviceName: device.name,
                                            version: versionText,
                                            bootloader: bootloaderText,
                                            boardID: boardID)
    }

    /// Write `device.json` on the connected device (firmware flash and
    /// prepare paths call this once the volume is mounted again).
    public func writeDeviceJSONToConnectedDevice() {
        guard let device = monitor.connectedDevice else { return }
        try? writeDeviceJSON(for: device)
    }

    func nonzeroVersionText(_ version: DenPodVersion) -> String? {
        guard version.major != 0 || version.minor != 0 || version.patch != 0 else {
            return nil
        }
        return version.numberText
    }

    func writeSettingsAndPlaylists(to mountURL: URL) async -> String {
        // A pushed settings file is always strictly newer than the last one
        // written (and never timestamp 0), even if it is written twice in
        // the same second or the dirty mark is older than the device's own
        // timestamp — the device picks the newer of its JSON and binary by
        // this number, so a stale one would silently lose.
        advanceSettingsTimestamp()
        let settingsToWrite = deviceSettings
        let playlistsToSync = playlists
        let errorNote: String? = await Task.detached(priority: .utility) {
            do {
                try DeviceSettingsStore.write(settingsToWrite, to: mountURL)
                try PlaylistDirectory.sync(playlistsToSync, to: mountURL)
                return nil
            } catch {
                return " " + error.localizedDescription
            }
        }.value
        if let errorNote {
            return errorNote
        }
        dirtySettingsFields = []
        playlistsDirty = false
        playlistDirtyDeviceID = nil
        settingsAndPlaylistsDirty = false
        return ""
    }

    /// Reuse a local copy only for identical bytes. A converted file must
    /// be analysed in its delivered form, even when the tags are unchanged.
    /// After every profile is written, each track's `.sim` sidecar is built
    /// from the full set so the device's "Find Similar" has neighbours to
    /// name.
    func writeProfiles(_ tracks: [DenPodIndexTrack], mount: URL,
                               deviceID: String) async -> String {
        var seen = Set<UInt64>()
        var failed = 0
        var written = 0
        var allProfiles: [SonicDNA] = []
        let cancelLock = syncCancellationLock
        let cancelled: @Sendable () -> Bool = { cancelLock.withLock { $0 } }
        for (index, track) in tracks.enumerated() {
            if isCancellingSync || Task.isCancelled || monitor.connectedDevice?.id != deviceID { break }
            let hash = track.contentHashLow
            guard seen.insert(hash).inserted else { continue }
            let local = stagedRecords[track.contentHash]?.sourceURL
            setSyncStage(.analysing(completed: index, total: tracks.count))
            statusMessage = "Sonic DNA · " + String(index + 1) + " of " + String(tracks.count)
            let profile = Task.detached(priority: .utility) { () -> SonicDNA? in
                if let cached = SonicDNA.cached(hash: hash, mount: mount) {
                    return cached
                }
                let deviceFile = mount.appendingPathComponent(track.path).standardizedFileURL
                    .resolvingSymlinksInPath()
                guard deviceFile.path.hasPrefix(mount.resolvingSymlinksInPath().path + "/") else {
                    throw CocoaError(.fileReadNoPermission)
                }
                if let local, FileManager.default.isReadableFile(atPath: local.path),
                   (try? ContentHash.of(fileAt: local)) == track.contentHash {
                    return try SonicDNA.analyse(local, hash: hash, cancelled: cancelled)
                }
                return try SonicDNA.analyse(deviceFile, hash: hash, cancelled: cancelled)
            }
            do {
                guard let result = try await profile.value else { continue }
                allProfiles.append(result)
                guard monitor.connectedDevice?.id == deviceID, !isCancellingSync else { break }
                if SonicDNA.cached(hash: hash, mount: mount) == nil {
                    try await Task.detached(priority: .utility) {
                        try result.write(to: mount)
                    }.value
                    written += 1
                }
            } catch is CancellationError {
                break
            } catch {
                failed += 1
            }
        }

        // Build and write the `.sim` match sidecars now that every profile
        // is known. Only when at least two profiles exist does "Find
        // Similar" have anything to compare.
        var linksWritten = 0
        if !isCancellingSync, !Task.isCancelled,
           monitor.connectedDevice?.id == deviceID, allProfiles.count >= 2 {
            for profile in allProfiles {
                if isCancellingSync || Task.isCancelled
                    || monitor.connectedDevice?.id != deviceID { break }
                let built = SonicDNAMatches.build(for: profile, in: allProfiles)
                guard SonicDNAMatches.cached(hash: profile.hash, mount: mount) != built
                else { continue }
                do {
                    try await Task.detached(priority: .utility) {
                        try built.write(to: mount)
                    }.value
                    linksWritten += 1
                } catch is CancellationError {
                    break
                } catch {
                    // A `.sim` that cannot be written is not a sync failure:
                    // the `.dna` profiles are already on the volume.
                }
            }
        }

        // Write `.denpod/mood-compass.bin` from the same fingerprints once at
        // least two are available so the device's compass has a table.
        var moodCount = 0
        if !isCancellingSync, !Task.isCancelled,
           monitor.connectedDevice?.id == deviceID, allProfiles.count >= 2 {
            let profilesForCompass = allProfiles
            moodCount = (try? await Task.detached(priority: .utility) {
                try CompanionStore.writeMoodCompassTable(
                    for: profilesForCompass, to: mount)
            }.value) ?? 0
        }

        var note = written > 0 ? " Sonic DNA analysed " + String(written) + " tracks." : ""
        if failed > 0 { note += " Sonic DNA unavailable for " + String(failed) + " tracks." }
        if linksWritten > 0 {
            note += " Sonic DNA match links written for "
                + String(linksWritten) + " tracks."
        }
        if moodCount > 0 {
            note += " Mood compass written for "
                + String(moodCount) + " tracks."
        }
        return note
    }

    /// Build the compact mood-compass table from Sonic DNA fingerprints and
    /// write it to `<mount>/.denpod/mood-compass.bin`. Returns the number of
    /// tracks in the table, or 0 when fewer than two distinct profiles exist
    /// (the compass has nothing to compare). Duplicate profile hashes are
    /// considered once.
    @discardableResult
    internal nonisolated static func writeMoodCompassTable(
        for profiles: [SonicDNA],
        to mount: URL
    ) throws -> Int {
        var seen = Set<UInt64>()
        var entries: [MoodEntry] = []
        for profile in profiles where seen.insert(profile.hash).inserted {
            entries.append(MoodEntry(
                hash: profile.hash,
                coordinate: MoodCompass.map(profile)))
        }
        guard entries.count >= 2 else { return 0 }
        let table = MoodCompassTable(entries: entries)
        if MoodCompassTable.load(from: mount) != table {
            try table.write(to: mount)
        }
        return entries.count
    }

    /// §9.10's covers: one `Covers/<hash>.rgb68` and one `.rgb112` per record
    /// whose Mac source this session still holds, written after the index
    /// because the file name is the record's own `content_hash`.
    ///
    /// The art is the file's own, or a `cover.jpg`/`cover.png`/`folder.jpg`
    /// beside it — §7.5's order, with no database consulted. A track with no art
    /// is skipped, because a missing cover is not a failure; a cover that cannot
    /// be written is reported in the run's message rather than hidden behind
    /// "Sync complete".
    func writeCovers(_ covers: [(hash64: UInt64, source: URL?, fallbackData: Data?)],
                             to mountURL: URL) async -> String {
        guard !covers.isEmpty else { return "" }
        return await Task.detached(priority: .utility) {
            var written = 0
            var failed = 0
            for cover in covers {
                // §7.5 priority: file's own embedded art or folder art first,
                // then opt-in cached cover art fetched by user request.
                var art: Data? = nil
                if let source = cover.source {
                    art = await CoverArt.imageData(for: source)
                }
                if art == nil {
                    art = cover.fallbackData
                }
                guard let art else {
                    continue
                }
                guard let images = DenPodCoverWriter.coverData(from: art) else {
                    failed += 1
                    continue
                }
                do {
                    try DenPodCoverWriter.write(images, hash64: cover.hash64,
                                               to: mountURL)
                    written += 1
                } catch {
                    failed += 1
                }
            }
            guard written > 0 || failed > 0 else { return "" }
            var note = written > 0
                ? " \(written) cover" + (written == 1 ? "" : "s") + " written."
                : ""
            if failed > 0 {
                note += " \(failed) cover"
                    + (failed == 1 ? "" : "s") + " could not be written."
            }
            return note
        }.value
    }

    /// One staged file's record, with the metadata its Mac source carries.
    ///
    /// The format comes from the device path's extension rather than the
    /// source's: a file reduced or converted at sync is on the device in a
    /// different container than the Mac file that produced it, and the index
    /// describes the device (§7.7, §11.3).
    func indexTrack(for track: Track,
                            entry: DeviceEntry,
                            mountURL: URL) async -> DenPodIndexTrack {
        let facts: IndexFacts
        if let file = stagedRecords[track.contentHash]?.sourceURL {
            facts = await AudioInspection.indexFacts(for: file)
        } else {
            facts = IndexFacts(title: "", artist: "", albumArtist: "", album: "",
                               year: 0, track: 0, disc: 0,
                               durationMilliseconds: 0)
        }

        // The codec actually on the device wins over the Mac source and
        // over the blanket toggle: a `.m4a` written as ALAC in an earlier
        // session must not be labelled AAC-LC just because the toggle is
        // on now. `actualFormat` is the device file's own format
        // description; nil (unreadable in a pure unit test) falls back to
        // the extension/source rules in `resolvedIndexFormat`.
        let deviceURL = mountURL.appendingPathComponent(entry.path)
        let inspectedDeviceFormat = await AudioInspection.actualFormat(
            for: deviceURL)
        let format = Self.resolvedIndexFormat(
            for: track, entryPath: entry.path,
            blanketAAC320: convertAllToAAC320,
            deviceFormat: inspectedDeviceFormat)
        let deviceHash = deviceFileHashByPath[entry.path] ?? track.contentHash

        var bitrate: UInt16 = 0
        if facts.durationMilliseconds > 0 {
            let bitsPerSecond = Double(entry.bytes) * 8 * 1000
                / Double(facts.durationMilliseconds)
            bitrate = UInt16(clamping: Int((bitsPerSecond / 1000).rounded()))
        }

        let seekAnchors: [UInt64]?
        if format == .mp3 {
            let fallbackURL = stagedRecords[track.contentHash]?.sourceURL
            seekAnchors = await Task.detached(priority: .utility) {
                MP3SeekTableBuilder.anchors(at: deviceURL)
                    ?? fallbackURL.flatMap(MP3SeekTableBuilder.anchors(at:))
            }.value
        } else {
            seekAnchors = nil
        }

        return DenPodIndexTrack(contentHash: deviceHash,
                                path: entry.path,
                                artist: facts.displayArtist,
                                album: facts.album,
                                title: facts.title,
                                lengthBytes: entry.bytes,
                                durationMilliseconds: facts.durationMilliseconds,
                                track: facts.track,
                                disc: facts.disc,
                                year: facts.year,
                                format: format,
                                bitrateKilobits: bitrate,
                                seekAnchors: seekAnchors)
    }

    /// A file the companion has no metadata for: §7.5's `Unknown//Unsorted`,
    /// carrying its path, its bytes and its identity, and nothing invented.
    /// The format still comes from the extension, so a file the device can
    /// decode is not flagged unplayable just because its tags are missing.
    /// The format for a device file with no staged/previous metadata: the
    /// codec inspected from the mounted file itself when that is available
    /// (ALAC in an `.m4a` stays ALAC), else the extension's format.
    internal static func unknownIndexFormat(
        entryPath: String,
        deviceFormat: AudioFormat?
    ) -> AudioFormat {
        if let deviceFormat, deviceFormat != .unknown {
            return deviceFormat
        }
        return AudioInspection.format(
            forExtension: (entryPath as NSString).pathExtension)
    }

    func unknownIndexTrack(for entry: DeviceEntry,
                                   mountURL: URL) async -> DenPodIndexTrack {
        let deviceHash = deviceFileHashByPath[entry.path] ?? entry.sourceHash
        let deviceURL = mountURL.appendingPathComponent(entry.path)
        let inspected = await AudioInspection.actualFormat(for: deviceURL)
        let format = Self.unknownIndexFormat(entryPath: entry.path,
                                             deviceFormat: inspected)
        let seekAnchors: [UInt64]? = format == .mp3
            ? MP3SeekTableBuilder.anchors(at: deviceURL)
            : nil
        return DenPodIndexTrack(contentHash: deviceHash,
                                path: entry.path,
                                lengthBytes: entry.bytes,
                                format: format,
                                seekAnchors: seekAnchors)
    }
    // MARK: - destination paths

    /// The format an index record must carry for a device file.
    ///
    /// The codec inspected from the file on the device (`deviceFormat`,
    /// from its own format description) is the truth the index describes
    /// and wins over everything else: an `.m4a`/`.m4b`/`.mp4` holding ALAC
    /// is ALAC even when the blanket switch has since been turned on.
    /// Only when no inspection is available (a pure unit test, an
    /// unreadable file) does the older inference apply: a blanket AAC 320
    /// conversion lands in `.m4a`, so with the switch on and an
    /// `.m4a`/`.m4b`/`.mp4` device path the record is AAC-LC (format
    /// byte 6) even though the Mac source was decodable.
    internal static func resolvedIndexFormat(
        for track: Track,
        entryPath: String,
        blanketAAC320: Bool = false,
        deviceFormat: AudioFormat? = nil
    ) -> AudioFormat {
        if let deviceFormat, deviceFormat != .unknown {
            return deviceFormat
        }
        let ext = (entryPath as NSString).pathExtension.lowercased()
        if blanketAAC320, ext == "m4a" || ext == "m4b" || ext == "mp4" {
            return .aacLC
        }
        // The automatic counterpart of the blanket row: a non-native-rate
        // MP3 is converted to AAC-LC at sync (the planner's `.convert`),
        // so its `.m4a` device file is AAC-LC even with the switch off.
        // Without this row the fallback below would label AAC bytes MP3
        // (format byte 5) whenever the device file could not be inspected.
        if track.format == .mp3,
           !DeviceLimits.isNativePlayableRate(track.sampleRate),
           ext == "m4a" || ext == "m4b" || ext == "mp4" {
            return .aacLC
        }
        if track.format.deviceDecodable {
            return track.format
        }
        if track.format != .unknown {
            return TranscodePolicy.conversionContainer(for: track.format)
        }
        return AudioInspection.format(
            forExtension: (entryPath as NSString).pathExtension)
    }
    /// The folded spelling two destination paths collide under: decomposed
    /// (NFD, the volume's spelling) and case-folded, so a composed name and
    /// its decomposed twin, in either case, are one path here as they are
    /// on HFS+ (§9.4).
    internal static func foldedPathKey(_ path: String) -> String {
        path.decomposedStringWithCanonicalMapping.lowercased()
    }

    /// Sizes of the regular files under `<mountURL>/Covers` for
    /// `StorageBreakdown.compute(snapshot:coverFileSizes:)`. A missing or
    /// unreadable Covers directory is no cover files, never an error.
    nonisolated static func coverFileSizes(at mountURL: URL) -> [String: UInt64] {
        let covers = mountURL.appendingPathComponent("Covers", isDirectory: true)
        let keys: Set<URLResourceKey> = [
            .isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey,
        ]
        guard let items = try? FileManager.default.contentsOfDirectory(
            at: covers, includingPropertiesForKeys: Array(keys),
            options: [.skipsHiddenFiles]) else {
            return [:]
        }
        var sizes: [String: UInt64] = [:]
        for url in items {
            guard let values = try? url.resourceValues(forKeys: keys),
                  values.isRegularFile == true,
                  values.isSymbolicLink != true,
                  let size = values.fileSize else {
                continue
            }
            sizes[url.lastPathComponent] = UInt64(max(0, size))
        }
        return sizes
    }
}
