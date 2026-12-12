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

    public static func fileURL(for mountURL: URL) -> URL {
        mountURL
            .appendingPathComponent(directoryName, isDirectory: true)
            .appendingPathComponent(fileName)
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

    public static func clear(at mountURL: URL) throws {
        let url = fileURL(for: mountURL)
        guard FileManager.default.fileExists(atPath: url.path) else { return }
        try write([], to: mountURL)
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
