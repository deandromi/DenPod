// DenPod companion — reads and clears `.denpod/scrobbles.json` on mounted volumes.

import Foundation

public enum ScrobbleHistoryStore {
    public static let directoryName = ".denpod"
    public static let fileName = "scrobbles.json"

    public static func fileURL(for mountURL: URL) -> URL {
        mountURL
            .appendingPathComponent(directoryName, isDirectory: true)
            .appendingPathComponent(fileName)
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

    public static func append(_ entry: ScrobbleEntry, to mountURL: URL) throws {
        var existing = try read(from: mountURL)
        existing.append(entry)
        try write(existing, to: mountURL)
    }

    public static func clear(at mountURL: URL) throws {
        let url = fileURL(for: mountURL)
        guard FileManager.default.fileExists(atPath: url.path) else { return }
        try write([], to: mountURL)
    }
}
