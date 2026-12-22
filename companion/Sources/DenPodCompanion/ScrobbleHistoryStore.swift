// DenPod companion — reads and clears `.denpod/scrobbles.json` on mounted volumes,
// and keeps the import watermark that makes a re-import a no-op.
//
// Two files, one pair of facts. `scrobbles.json` holds the plays the companion
// imported from the device's state log; `scrobble-watermark.json` holds the
// highest ring sequence already imported into it. Without the second file the
// watermark was session memory only, and every relaunch re-appended the whole
// 32-slot ring: play counts inflated, and an opt-in flush would have re-sent
// plays. Both files live beside each other so they travel (and are lost) as
// the one record they are.

import Foundation

public enum ScrobbleHistoryStore {
    public static let directoryName = ".denpod"
    public static let fileName = "scrobbles.json"
    public static let watermarkFileName = "scrobble-watermark.json"

    public static let sentFileName = "scrobble-sent.json"

    public static func fileURL(for mountURL: URL) -> URL {
        mountURL
            .appendingPathComponent(directoryName, isDirectory: true)
            .appendingPathComponent(fileName)
    }

    public static func sentURL(for mountURL: URL) -> URL {
        mountURL
            .appendingPathComponent(directoryName, isDirectory: true)
            .appendingPathComponent(sentFileName)
    }

    public static func watermarkURL(for mountURL: URL) -> URL {
        mountURL
            .appendingPathComponent(directoryName, isDirectory: true)
            .appendingPathComponent(watermarkFileName)
    }

    public static func read(from mountURL: URL) throws -> [ScrobbleEntry] {
        let url = fileURL(for: mountURL)
        guard FileManager.default.fileExists(atPath: url.path) else {
            return []
        }
        let data = try Data(contentsOf: url)
        guard !data.isEmpty else { return [] }
        return try JSONDecoder().decode([ScrobbleEntry].self, from: data)
    }

    public static func write(_ entries: [ScrobbleEntry], to mountURL: URL) throws {
        let url = fileURL(for: mountURL)
        try FileManager.default.createDirectory(
            at: url.deletingLastPathComponent(),
            withIntermediateDirectories: true
        )
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        let data = try encoder.encode(entries)
        try data.write(to: url, options: .atomic)
    }

    /// Append one imported play, unless the volume already stores it.
    ///
    /// A ring record has exactly one device sequence, so an entry whose
    /// sequence is already present is the same play re-imported, not a second
    /// listen: appending it again would double the history and an opt-in
    /// flush would send it twice. The artist and title are compared too, so a
    /// sequence counter that restarted (a wiped device) cannot swallow a
    /// different track's first play.
    public static func append(_ entry: ScrobbleEntry, to mountURL: URL) throws {
        var existing = try read(from: mountURL)
        if let sequence = entry.sequence,
           existing.contains(where: {
               $0.sequence == sequence
                   && $0.artist == entry.artist
                   && $0.track == entry.track
           }) {
            return
        }
        existing.append(entry)
        try write(existing, to: mountURL)
    }

    /// Remove exactly one stored copy of each sent entry and return what remains.
    /// Entries appended while the network request was in flight are not cleared.
    @discardableResult
    public static func removeSent(_ sent: [ScrobbleEntry], from mountURL: URL) throws -> [ScrobbleEntry] {
        var remaining = try read(from: mountURL)
        for entry in sent {
            if let index = remaining.firstIndex(of: entry) {
                remaining.remove(at: index)
            }
        }
        try write(remaining, to: mountURL)
        return remaining
    }

    public static func clear(at mountURL: URL) throws {
        let url = fileURL(for: mountURL)
        guard FileManager.default.fileExists(atPath: url.path) else { return }
        try write([], to: mountURL)
    }

    // MARK: - sent-entry tombstones
    //
    // A flush is accepted by the service before the local cleanup runs, and
    // the cleanup can fail (a pulled cable, a full volume, a torn write).
    // Without a record of what was accepted, the next flush re-sends those
    // plays and the service counts them twice. The tombstone file holds the
    // stable identities of the plays the service accepted but whose removal
    // from `scrobbles.json` is not yet confirmed; a later flush skips them
    // on the wire and retries only the local cleanup, then retires them.
    //
    // This is best-effort deduplication, not exactly-once delivery: the
    // window between the service's acceptance and the tombstone write can
    // still lose the record, and no service-side idempotency key is claimed
    // here. The file travels with the volume beside the plays it guards, so
    // losing the volume loses the tombstones with them.

    /// The identities of plays the service accepted whose local cleanup is
    /// unconfirmed. Empty when no flush is mid-recovery.
    ///
    /// Fail-closed: a corrupt file throws rather than reading as empty,
    /// because an empty read would send already-accepted plays again.
    public static func readSentIdentities(from mountURL: URL) throws -> Set<String> {
        let url = sentURL(for: mountURL)
        guard FileManager.default.fileExists(atPath: url.path) else {
            return []
        }
        let data = try Data(contentsOf: url)
        guard !data.isEmpty else { return [] }
        let identities = try JSONDecoder().decode([String].self, from: data)
        return Set(identities)
    }

    /// Record the identities a service just accepted, merged with any
    /// already recorded, atomically beside the plays they guard.
    public static func recordSent(_ entries: [ScrobbleEntry], to mountURL: URL) throws {
        guard !entries.isEmpty else { return }
        var identities = try readSentIdentities(from: mountURL)
        for entry in entries {
            identities.insert(entry.identity)
        }
        try writeSentIdentities(identities, to: mountURL)
    }

    /// Forget the identities whose entries are confirmed gone from the
    /// outbox, so a later flush does not treat a future play with the same
    /// identity as already sent.
    public static func retireSent(_ identities: Set<String>, from mountURL: URL) throws {
        guard !identities.isEmpty else { return }
        let remaining = try readSentIdentities(from: mountURL)
            .subtracting(identities)
        try writeSentIdentities(remaining, to: mountURL)
    }

    private static func writeSentIdentities(_ identities: Set<String>, to mountURL: URL) throws {
        let url = sentURL(for: mountURL)
        try FileManager.default.createDirectory(
            at: url.deletingLastPathComponent(),
            withIntermediateDirectories: true
        )
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        let data = try encoder.encode(identities.sorted())
        try data.write(to: url, options: .atomic)
    }

    // MARK: - the import watermark

    /// The last ring sequence imported into `scrobbles.json`; 0 when nothing
    /// was ever imported.
    ///
    /// The persisted value is raised by the highest sequence the stored
    /// entries themselves carry: entries are written with their device
    /// sequence, so a volume whose watermark file was lost still does not
    /// re-import plays it already holds.
    public static func readWatermark(from mountURL: URL,
                                     storedEntries: [ScrobbleEntry] = []) -> UInt32 {
        var watermark = storedEntries.compactMap(\.sequence).max() ?? 0
        if let data = try? Data(contentsOf: watermarkURL(for: mountURL)),
           let record = try? JSONDecoder().decode(ImportWatermark.self, from: data) {
            watermark = max(watermark, record.lastScrobbledSequence)
        }
        return watermark
    }

    /// Persist the watermark atomically beside the plays it guards. A failed
    /// write is not fatal: the entries carry their sequences, so the next
    /// import still recognises what is already stored.
    public static func writeWatermark(_ sequence: UInt32, to mountURL: URL) throws {
        let url = watermarkURL(for: mountURL)
        try FileManager.default.createDirectory(
            at: url.deletingLastPathComponent(),
            withIntermediateDirectories: true
        )
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        let data = try encoder.encode(ImportWatermark(lastScrobbledSequence: sequence))
        try data.write(to: url, options: .atomic)
    }

    /// What `.denpod/scrobble-watermark.json` holds.
    private struct ImportWatermark: Codable {
        var lastScrobbledSequence: UInt32
    }
}
