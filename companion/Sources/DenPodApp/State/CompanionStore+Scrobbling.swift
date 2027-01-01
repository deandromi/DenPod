// DenPod companion — CompanionStore extension.

import Foundation
import SwiftUI
import DenPodCompanion

extension CompanionStore {
    public func saveScrobbleCredentials() {
        do {
            if listenBrainzToken.isEmpty {
                try secretStore.delete(account: "listenbrainz.token")
            } else {
                try secretStore.write(listenBrainzToken, account: "listenbrainz.token")
            }
            if lastFMAPIKey.isEmpty {
                try secretStore.delete(account: "lastfm.apiKey")
            } else {
                try secretStore.write(lastFMAPIKey, account: "lastfm.apiKey")
            }
            if lastFMSessionKey.isEmpty {
                try secretStore.delete(account: "lastfm.sessionKey")
            } else {
                try secretStore.write(lastFMSessionKey, account: "lastfm.sessionKey")
            }
            if lastFMAPISecret.isEmpty {
                try secretStore.delete(account: "lastfm.apiSecret")
            } else {
                try secretStore.write(lastFMAPISecret, account: "lastfm.apiSecret")
            }
            statusMessage = "Scrobble credentials saved to Keychain."
        } catch {
            statusMessage = error.localizedDescription
        }
    }

    /// Flush the pending plays to the connected service, at-least-once.
    ///
    /// The outbox is `.denpod/scrobbles.json` on the mounted volume plus this
    /// session's `importedScrobbles`. Three rules keep a retry honest:
    ///
    ///   * **Accepted plays are never re-sent.** The identities the service
    ///     accepted are recorded as tombstones (`scrobble-sent.json`) before
    ///     any local cleanup runs, so a cleanup that fails afterwards — a
    ///     pulled cable, a full volume — leaves a record a later flush reads
    ///     to skip the wire and retry only the removal. This is best-effort
    ///     deduplication, not exactly-once delivery: the window between the
    ///     service's acceptance and the tombstone write can still lose the
    ///     record, and no service-side idempotency key is claimed.
    ///   * **A corrupt store fails closed.** An unreadable outbox or
    ///     tombstone file stops the flush before anything is sent; reading
    ///     either as empty would re-send plays already accepted.
    ///   * **One flush at a time.** A second flush mid-flight would read the
    ///     same outbox and duplicate the send, so it is refused.
    @discardableResult
    public func flushPendingScrobbles(
        transport: any HTTPTransport = URLSessionHTTPTransport()
    ) async -> Int {
        guard scrobblingEnabled else { return 0 }
        guard !isFlushingScrobbles else {
            statusMessage = "A scrobble flush is already running."
            return 0
        }
        guard !isImportingStateLog else {
            statusMessage = "Wait for the state-log import to finish before flushing scrobbles."
            return 0
        }
        isFlushingScrobbles = true
        defer { isFlushingScrobbles = false }

        let mountURL = monitor.connectedDevice?.mountURL

        var mountedEntries: [ScrobbleEntry] = []
        var sentIdentities: Set<String> = sessionSentIdentities
        if let mountURL {
            do {
                mountedEntries = try await Task.detached(priority: .utility) {
                    try ScrobbleHistoryStore.read(from: mountURL)
                }.value
                sentIdentities.formUnion(try await Task.detached(priority: .utility) {
                    try ScrobbleHistoryStore.readSentIdentities(from: mountURL)
                }.value)
            } catch {
                statusMessage = "Could not read device scrobble history: \(error.localizedDescription)"
                return 0
            }
        }

        let sessionEntries = importedScrobbles
        let entries = mountedEntries + sessionEntries
        pendingScrobbleCount = entries.count

        // Tombstones whose plays are no longer in the outbox belong to a
        // cleanup that already succeeded (or a play that is gone); retiring
        // them keeps the record bounded and stops an old identity from
        // suppressing a future, genuinely new play with the same key. This
        // runs even when the outbox is empty: returning before the
        // retirement used to leave a stale tombstone on the volume forever
        // after a failed `retireSent`, suppressing a genuinely new play that
        // later reused the same (sequence, artist, track) identity (CC5).
        let staleIdentities = sentIdentities.subtracting(
            Set(entries.map(\.identity)))
        if !staleIdentities.isEmpty {
            sentIdentities.subtract(staleIdentities)
            sessionSentIdentities.subtract(staleIdentities)
            if let mountURL {
                try? await Task.detached(priority: .utility) {
                    try ScrobbleHistoryStore.retireSent(staleIdentities, from: mountURL)
                }.value
            }
        }

        guard !entries.isEmpty else { return 0 }

        // Plays the service already accepted are never put on the wire
        // again; only their local cleanup is retried below.
        let toSend = entries.filter { !sentIdentities.contains($0.identity) }

        var sentCount = 0
        do {
            if !toSend.isEmpty {
                let service: ScrobbleService
                switch scrobbleProvider {
                case .listenBrainz:
                    guard !listenBrainzToken.isEmpty else {
                        statusMessage = "Enter a ListenBrainz user token to flush scrobbles."
                        return 0
                    }
                    service = .listenBrainz(token: listenBrainzToken)
                case .lastFM:
                    guard !lastFMAPIKey.isEmpty, !lastFMSessionKey.isEmpty, !lastFMAPISecret.isEmpty else {
                        statusMessage = "Enter Last.fm credentials to flush scrobbles."
                        return 0
                    }
                    service = .lastFM(apiKey: lastFMAPIKey,
                                      sessionKey: lastFMSessionKey,
                                      apiSecret: lastFMAPISecret)
                }

                let client = ScrobbleClient(isEnabled: true, service: service,
                                            transport: transport)
                for entry in toSend {
                    client.enqueue(entry)
                }
                sentCount = try await client.flushPending()

                // Record what the service accepted BEFORE any cleanup, so a
                // cleanup failure afterwards cannot put these plays back on
                // the wire. Verified by read-back, like the watermark; a
                // record that cannot be written or verified leaves every
                // play in place and says so, rather than claiming a dedup
                // that was never persisted.
                let acceptedIdentities = Set(toSend.map(\.identity))
                if let mountURL {
                    try await Task.detached(priority: .utility) {
                        try ScrobbleHistoryStore.recordSent(toSend, to: mountURL)
                    }.value
                    let persisted = try await Task.detached(priority: .utility) {
                        try ScrobbleHistoryStore.readSentIdentities(from: mountURL)
                    }.value
                    guard acceptedIdentities.isSubset(of: persisted) else {
                        throw ScrobbleError.apiError(
                            "the scrobble sent record could not be verified; sent plays were kept and may be sent again")
                    }
                }
                sentIdentities.formUnion(acceptedIdentities)
                sessionSentIdentities.formUnion(acceptedIdentities)

                if let mountURL {
                    let recorded = ScrobbleHistoryStore.readWatermark(
                        from: mountURL, storedEntries: mountedEntries)
                    let highest = max(
                        max(recorded, lastScrobbledSequence),
                        entries.compactMap(\.sequence).max() ?? 0)
                    if highest > 0 {
                        try ScrobbleHistoryStore.writeWatermark(highest, to: mountURL)
                        let persisted = ScrobbleHistoryStore.readWatermark(from: mountURL)
                        guard persisted >= highest else {
                            throw ScrobbleError.apiError(
                                "the scrobble watermark could not be verified; sent plays were kept")
                        }
                    }
                }
            }

            // Local cleanup of everything accepted — this run's sends and any
            // earlier run whose cleanup failed. Entries appended while the
            // request was in flight are not touched: removeSent removes one
            // stored copy of each named entry and no other.
            let accepted = entries.filter { sentIdentities.contains($0.identity) }
            var remainingMounted: [ScrobbleEntry] = mountedEntries
            if let mountURL, !accepted.isEmpty {
                remainingMounted = try await Task.detached(priority: .utility) {
                    try ScrobbleHistoryStore.removeSent(accepted, from: mountURL)
                }.value
            }
            for entry in accepted {
                if let index = importedScrobbles.firstIndex(of: entry) {
                    importedScrobbles.remove(at: index)
                }
            }

            // Retire the tombstones only once the removal has run, so a
            // cleanup failure leaves them in place for the next flush.
            let retired = Set(accepted.map(\.identity))
            if !retired.isEmpty {
                sentIdentities.subtract(retired)
                sessionSentIdentities.subtract(retired)
                if let mountURL {
                    try await Task.detached(priority: .utility) {
                        try ScrobbleHistoryStore.retireSent(retired, from: mountURL)
                    }.value
                }
            }

            pendingScrobbleCount = remainingMounted.count + importedScrobbles.count
            rebuildListeningHistory(
                storedEntries: remainingMounted + importedScrobbles)
            if sentCount > 0 {
                statusMessage = "Scrobbled \(sentCount) play" + (sentCount == 1 ? "." : "s.")
                    + (pendingScrobbleCount > 0 ? " Newer plays remain pending." : "")
            } else {
                statusMessage = "Cleared \(accepted.count) already-sent play"
                    + (accepted.count == 1 ? "" : "s")
                    + " without re-sending."
                    + (pendingScrobbleCount > 0 ? " Newer plays remain pending." : "")
            }
            return sentCount
        } catch {
            if sentCount > 0 {
                statusMessage = "Scrobbled \(sentCount) play" + (sentCount == 1 ? "" : "s")
                    + ", but the local sent record or cleanup failed: \(error.localizedDescription)"
                    + " Pending plays were kept and may be sent again; delivery is at-least-once."
                return sentCount
            }
            statusMessage = "Scrobble failed: \(error.localizedDescription)"
            return 0
        }
    }

    public func importStateLogScrobbles(from stateImageURL: URL) async -> String {
        // Single flight, and never alongside a flush: both sides mutate the
        // same store files across independent awaits, and an overlap could
        // resurrect a sent entry or drop a newly appended one (PI4/CC12).
        // The check-and-set runs synchronously before the first await, so two
        // callers on the main actor cannot both pass.
        guard !isImportingStateLog else {
            let message = "A state-log import is already running."
            statusMessage = message
            return message
        }
        guard !isFlushingScrobbles else {
            let message = "Wait for the scrobble flush to finish before importing a state log."
            statusMessage = message
            return message
        }
        isImportingStateLog = true
        defer { isImportingStateLog = false }

        let snapshot: StateLogSnapshot
        do {
            snapshot = try await Task.detached(priority: .utility) {
                try StateLogReader.read(from: stateImageURL)
            }.value
        } catch {
            let message = "Could not read 0xDF state log: \(error.localizedDescription)"
            statusMessage = message
            return message
        }

        lastStateLogFailure = snapshot.lastFailure

        var tracks: [DenPodIndexTrack] = []
        if let mountURL = monitor.connectedDevice?.mountURL {
            let indexURL = mountURL.appendingPathComponent(DenPodIndexWriter.fileName)
            do {
                let mountedTracks = try await Task.detached(priority: .utility) {
                    try DenPodIndexWriter.readTracks(at: indexURL)
                }.value
                tracks.append(contentsOf: mountedTracks)
            } catch {
                // PI1: never fall back to `lastHistoryIndexTracks` here. That
                // cache belongs to an earlier, successful import; resolving
                // this image's pins against it would permanently save pins
                // carrying another index's titles, and retaining this snapshot
                // beside the old tracks would corrupt every later history
                // rebuild. Nothing is imported and no retained state changes.
                let message = "Could not read the device index; scrobble and pin import stopped before anything changed: \(error.localizedDescription)"
                statusMessage = message
                return message
            }
        }

        var seenLowHashes = Set(tracks.map(\.contentHashLow))
        for track in stagedTracks {
            guard let staged = stagedRecords[track.contentHash] else {
                continue
            }
            let facts = await AudioInspection.indexFacts(for: staged.sourceURL)
            let record = DenPodIndexTrack(
                contentHash: track.contentHash,
                path: track.path,
                artist: facts.displayArtist,
                album: facts.album,
                title: facts.title,
                lengthBytes: track.bytes,
                durationMilliseconds: facts.durationMilliseconds,
                track: facts.track,
                disc: facts.disc,
                year: facts.year,
                format: track.format
            )
            if seenLowHashes.insert(record.contentHashLow).inserted {
                tracks.append(record)
            }
        }

        // The snapshot is retained only now, beside the index records it was
        // actually joined against (PI1): an import that stopped earlier
        // leaves the previous snapshot/tracks pair untouched, so no later
        // history rebuild can join a rejected image to a stale index.
        lastStateLogSnapshot = snapshot
        lastHistoryIndexTracks = tracks

        // Sync the iPod's own 6-level volume limit from the 0xDF state log
        // when the person has not edited it on the Mac this session, so a
        // device-chosen ceiling (e.g. 60%) survives the next Mac settings sync.
        if let deviceLimit = snapshot.volumeLimitLevel,
           !dirtySettingsFields.contains(.volumeLimit) {
            isApplyingDeviceSettings = true
            volumeLimitLevel = deviceLimit
            isApplyingDeviceSettings = false
        }

        // V12: a pin-save failure is surfaced in the status, never swallowed
        // into a silent 0 — the scrobbles still import, but the person is
        // told the pins did not persist.
        var pinNote = ""
        do {
            let importedPins = try importStateLogPins(snapshot.pins,
                                                      indexTracks: tracks)
            if importedPins > 0 {
                pinNote = " Imported \(importedPins) memory pin"
                    + (importedPins == 1 ? "." : "s.")
            }
        } catch {
            pinNote = " Memory pins could not be saved: \(error.localizedDescription)"
        }

        // A relaunch starts with the watermark at 0; continue from what the
        // volume already records, or the same ring is imported all over
        // again (Oscar bug 3).
        if let mountURL = monitor.connectedDevice?.mountURL {
            do {
                let stored = try await Task.detached(priority: .utility) {
                    try ScrobbleHistoryStore.read(from: mountURL)
                }.value
                loadScrobbleWatermark(from: mountURL, storedEntries: stored)
            } catch {
                let message = "Could not read stored scrobbles; import stopped before its watermark changed: \(error.localizedDescription)" + pinNote
                statusMessage = message
                return message
            }
        }

        let imported = StateLogReader.scrobbleEntries(
            from: snapshot,
            indexTracks: tracks,
            afterSequence: lastScrobbledSequence
        )
        if !imported.entries.isEmpty {
            var storedEverywhere = true
            if let mountURL = monitor.connectedDevice?.mountURL {
                do {
                    try await Task.detached(priority: .utility) {
                        for entry in imported.entries {
                            try ScrobbleHistoryStore.append(entry, to: mountURL)
                        }
                    }.value
                    let mountedCount = (try? ScrobbleHistoryStore.read(from: mountURL).count) ?? 0
                    pendingScrobbleCount = mountedCount + importedScrobbles.count
                } catch {
                    storedEverywhere = false
                    appendSessionScrobbles(imported.entries)
                    pendingScrobbleCount += imported.entries.count
                }
            } else {
                storedEverywhere = false
                appendSessionScrobbles(imported.entries)
                pendingScrobbleCount = importedScrobbles.count
            }

            // The watermark advances only over plays that are durably
            // stored (or skipped by rule). A failed append must be retried
            // from the old watermark — advancing past plays that never
            // landed would lose them on the next launch — and the sequence
            // each stored entry carries keeps the retry from appending what
            // did land.
            if storedEverywhere {
                if imported.maxSequence > lastScrobbledSequence {
                    lastScrobbledSequence = imported.maxSequence
                }
                persistScrobbleWatermarkIfMounted()
                // Plays this session held only because the volume refused
                // them are durably stored now; drop the session copies so
                // the pending count and the next flush do not see the same
                // play twice (the flush also dedups by identity on the
                // wire, but the count must be honest before that).
                let storedIdentities = Set(imported.entries.map(\.identity))
                importedScrobbles.removeAll {
                    storedIdentities.contains($0.identity)
                }
                if let mountURL = monitor.connectedDevice?.mountURL {
                    let mountedCount = (try? ScrobbleHistoryStore.read(from: mountURL).count) ?? 0
                    pendingScrobbleCount = mountedCount + importedScrobbles.count
                } else {
                    pendingScrobbleCount = importedScrobbles.count
                }
            }

            rebuildListeningHistory(
                storedEntries: await storedScrobbleEntriesForHistory())

            let count = imported.entries.count
            let message = "Imported \(count) scrobble" + (count == 1 ? "" : "s")
                + " from 0xDF bank \(snapshot.activeBank) (seq \(imported.maxSequence))." + pinNote
            statusMessage = message
            return message
        }

        // Nothing new to import, but the snapshot's ring and resumes are
        // still history worth showing (e.g. after a flush cleared the
        // stored entries, or a state image is re-imported). The watermark
        // may still have advanced past records that were skipped (spoken,
        // or no index match); persisting it stops them being replayed.
        // Nothing was left unstored on this path, so advancing cannot lose
        // a play.
        if imported.maxSequence > lastScrobbledSequence {
            lastScrobbledSequence = imported.maxSequence
        }
        persistScrobbleWatermarkIfMounted()
        // The pending count is refreshed from the store even when nothing
        // new was imported: after a relaunch the stored plays are still
        // pending, and a count left at its session value would under-report
        // them.
        if let mountURL = monitor.connectedDevice?.mountURL {
            let mountedCount = (try? ScrobbleHistoryStore.read(from: mountURL).count) ?? 0
            pendingScrobbleCount = mountedCount + importedScrobbles.count
        } else {
            pendingScrobbleCount = importedScrobbles.count
        }
        rebuildListeningHistory(
            storedEntries: await storedScrobbleEntriesForHistory())

        let message: String
        if snapshot.scrobbles.isEmpty {
            message = "Read 0xDF bank \(snapshot.activeBank): no scrobble records found." + pinNote
        } else {
            message = "Read 0xDF bank \(snapshot.activeBank): \(snapshot.scrobbles.count) scrobble"
                + (snapshot.scrobbles.count == 1 ? "" : "s")
                + " (seq \(imported.maxSequence)), 0 new matched tracks." + pinNote
        }
        statusMessage = message
        return message
    }

    /// Import the device's memory pins from a state-log snapshot into the
    /// permanent `MemoryPinStore`, resolving each pin's display facts from the
    /// loaded index records by low content hash. Re-imports are no-ops: the
    /// store deduplicates on the device pin's `(hash, position, sequence)`
    /// tuple.
    ///
    /// Throws when the permanent store refuses the save: the caller reports
    /// the failure rather than converting it into a silent zero (V12).
    @discardableResult
    func importStateLogPins(_ pins: [DeviceMemoryPin],
                            indexTracks: [DenPodIndexTrack]) throws -> Int {
        guard !pins.isEmpty else { return 0 }
        var tracksByLowHash: [UInt64: DenPodIndexTrack] = [:]
        for track in indexTracks where tracksByLowHash[track.contentHashLow] == nil {
            tracksByLowHash[track.contentHashLow] = track
        }
        return try memoryPinStore.importDevicePins(pins) { lowHash in
            guard let track = tracksByLowHash[lowHash] else { return nil }
            let filename = URL(fileURLWithPath: track.path)
                .deletingPathExtension().lastPathComponent
            let title = track.title.isEmpty
                ? (filename.isEmpty ? track.path : filename)
                : track.title
            let artist = track.artist.isEmpty ? "Unknown Artist" : track.artist
            return (title: title,
                    artist: artist,
                    album: track.album.isEmpty ? nil : track.album)
        }
    }

    /// Append imported plays to the session list, skipping any whose stable
    /// identity is already there. A store failure leaves the watermark where
    /// it was, so the next import re-reads the same ring records; without
    /// this dedup the session list would hold the same play twice (the
    /// history merge dedups by sequence for display, but the flush count and
    /// the outbox must not double either).
    func appendSessionScrobbles(_ entries: [ScrobbleEntry]) {
        for entry in entries {
            guard !importedScrobbles.contains(where: {
                $0.identity == entry.identity
            }) else { continue }
            importedScrobbles.append(entry)
        }
    }

    /// Stored plays as the history merge sees them: the mounted
    /// `.denpod/scrobbles.json` entries plus any session imports that never
    /// reached the volume — the same sum `pendingScrobbleCount` reports.
    func storedScrobbleEntriesForHistory() async -> [ScrobbleEntry] {
        guard let mountURL = monitor.connectedDevice?.mountURL else {
            return importedScrobbles
        }
        let mounted = await Task.detached(priority: .utility) {
            (try? ScrobbleHistoryStore.read(from: mountURL)) ?? []
        }.value
        return mounted + importedScrobbles
    }

    /// Continue the import watermark from what the volume records: the
    /// persisted watermark and the sequences of the plays stored beside it.
    /// The session value only ever rises, so an import this session that
    /// already advanced does not go backwards.
    func loadScrobbleWatermark(from mountURL: URL,
                                       storedEntries: [ScrobbleEntry]) {
        let recorded = ScrobbleHistoryStore.readWatermark(
            from: mountURL, storedEntries: storedEntries)
        if recorded > lastScrobbledSequence {
            lastScrobbledSequence = recorded
        }
    }

    /// Save the watermark next to `scrobbles.json`, when a volume is mounted
    /// to save it on. A failed write is not fatal: the stored entries carry
    /// their sequences, so the next import still recognises them.
    func persistScrobbleWatermarkIfMounted() {
        guard lastScrobbledSequence > 0,
              let mountURL = monitor.connectedDevice?.mountURL else { return }
        try? ScrobbleHistoryStore.writeWatermark(lastScrobbledSequence, to: mountURL)
    }

    /// Rebuild `listeningHistory` from the retained snapshot (if any), the
    /// index records it was joined against, and the stored plays. The merge
    /// rule itself — no play counted twice — lives in
    /// `ListeningHistory.build`; this only gathers its inputs.
    func rebuildListeningHistory(storedEntries: [ScrobbleEntry]) {
        listeningHistory = ListeningHistory.build(
            snapshot: lastStateLogSnapshot,
            indexTracks: lastHistoryIndexTracks,
            storedEntries: storedEntries,
            importedThroughSequence: lastScrobbledSequence)
    }
}
