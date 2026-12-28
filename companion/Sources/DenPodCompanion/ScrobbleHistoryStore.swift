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
//
// Three hardening rules every access below follows:
//
//   * **Containment (C2/CC7).** Every read, write and clear goes through
//     `SafeMountPath`: a `.denpod` parent symlink, a symlinked final file or
//     a lexical escape is refused before any byte is read or written, and
//     reads are capped so a hostile file is never loaded whole into memory.
//     Throwing APIs propagate `SafeMountPathError`.
//   * **Serialization (CC12).** One static lock makes each read-modify-write
//     cycle (`append`, `removeSent`, `recordSent`, `retireSent`) a single
//     step, so a concurrent import and flush can neither resurrect a sent
//     entry nor drop a newly appended one. Files are also written
//     atomically; the lock closes the read-modify-write window between
//     callers in this process.
//   * **Fail-closed watermark (CC6).** A watermark file that EXISTS but
//     cannot be read or decoded is an explicit error
//     (`readWatermarkChecked`), never a silent fallback to the stored
//     entries' maximum — or to zero once the outbox was cleared — which
//     would re-import the whole ring on the next launch and duplicate
//     outbound scrobbles. The non-throwing `readWatermark` keeps its
//     signature but saturates to `UInt32.max` on such a failure, suppressing
//     the re-import instead of risking it; `writeWatermark` refuses to
//     overwrite a corrupt existing file so a saturating read can never be
//     persisted. Deleting the corrupt file rebuilds the watermark from the
//     stored entries' own sequences on the next import.

import Foundation

/// Errors the scrobble store surfaces explicitly instead of failing open.
public enum ScrobbleHistoryStoreError: Error, Equatable, LocalizedError {
    /// The watermark file exists but could not be read as a bounded regular
    /// file or could not be decoded. Treating it as absent would re-import
    /// the whole ring; the file must be repaired or deleted deliberately.
    case corruptWatermark(path: String)

    public var errorDescription: String? {
        switch self {
        case .corruptWatermark(let path):
            return "the scrobble watermark at \(path) exists but is unreadable or corrupt; delete it to rebuild the watermark from the stored plays' own sequences"
        }
    }
}

public enum ScrobbleHistoryStore {
    public static let directoryName = ".denpod"
    public static let fileName = "scrobbles.json"
    public static let watermarkFileName = "scrobble-watermark.json"

    public static let sentFileName = "scrobble-sent.json"

    // Byte caps for verified reads (C2/CC7): the size is checked BEFORE the
    // bytes are loaded into memory. The entries file accumulates plays until
    // an opt-in flush, so its cap is generous (~150k pretty-printed plays);
    // the watermark is one small record.
    private static let maximumEntriesFileBytes = 32 * 1024 * 1024
    private static let maximumSentFileBytes = 8 * 1024 * 1024
    private static let maximumWatermarkFileBytes = 4 * 1024

    /// Serialises every public access to the store files across all callers
    /// in the process (CC12). Each public method takes the lock exactly once
    /// and runs its private unlocked core, so no core ever re-enters it.
    private static let mutationLock = NSLock()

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

    // MARK: - verified path helpers (C2/CC7)

    /// The verified, standardized URL of an existing-or-future file under
    /// the mount. Throws `SafeMountPathError` when any existing component of
    /// the chain is a symlink, the final component is an existing symlink,
    /// or the path escapes the mount.
    private static func verifiedFile(_ file: URL, relativeTo mount: URL) throws -> URL {
        try SafeMountPath.verifiedFileURL(file, relativeTo: mount)
    }

    /// Verify the file's parent chain, create the directory (verified before
    /// AND after creation), and return the verified file URL beneath it.
    private static func verifiedFileCreatingDirectory(_ file: URL,
                                                      relativeTo mount: URL) throws -> URL {
        let directory = try SafeMountPath.createVerifiedDirectory(
            file.deletingLastPathComponent(), relativeTo: mount)
        return try SafeMountPath.verifiedFileURL(
            directory.appendingPathComponent(file.lastPathComponent),
            relativeTo: mount)
    }

    /// Read an existing regular file under the mount with the byte cap
    /// checked before the bytes load. The caller checks existence first so a
    /// missing file keeps its established meaning (empty), not an error.
    private static func readVerified(_ file: URL, relativeTo mount: URL,
                                     maximumBytes: Int) throws -> Data {
        try SafeMountPath.readVerifiedFile(file, relativeTo: mount,
                                           maximumBytes: maximumBytes)
    }

    // MARK: - the outbox (scrobbles.json)

    public static func read(from mountURL: URL) throws -> [ScrobbleEntry] {
        mutationLock.lock()
        defer { mutationLock.unlock() }
        return try readEntriesUnlocked(from: mountURL)
    }

    private static func readEntriesUnlocked(from mountURL: URL) throws -> [ScrobbleEntry] {
        let url = try verifiedFile(fileURL(for: mountURL), relativeTo: mountURL)
        guard FileManager.default.fileExists(atPath: url.path) else {
            return []
        }
        let data = try readVerified(url, relativeTo: mountURL,
                                    maximumBytes: maximumEntriesFileBytes)
        guard !data.isEmpty else { return [] }
        return try JSONDecoder().decode([ScrobbleEntry].self, from: data)
    }

    public static func write(_ entries: [ScrobbleEntry], to mountURL: URL) throws {
        mutationLock.lock()
        defer { mutationLock.unlock() }
        try writeEntriesUnlocked(entries, to: mountURL)
    }

    private static func writeEntriesUnlocked(_ entries: [ScrobbleEntry],
                                             to mountURL: URL) throws {
        let url = try verifiedFileCreatingDirectory(fileURL(for: mountURL),
                                                    relativeTo: mountURL)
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
    ///
    /// The read-modify-write cycle runs under the store's static lock
    /// (CC12), so a concurrent `removeSent` cannot resurrect a sent entry or
    /// drop this append.
    public static func append(_ entry: ScrobbleEntry, to mountURL: URL) throws {
        mutationLock.lock()
        defer { mutationLock.unlock() }
        var existing = try readEntriesUnlocked(from: mountURL)
        if let sequence = entry.sequence,
           existing.contains(where: {
               $0.sequence == sequence
                   && $0.artist == entry.artist
                   && $0.track == entry.track
           }) {
            return
        }
        existing.append(entry)
        try writeEntriesUnlocked(existing, to: mountURL)
    }

    /// Remove exactly one stored copy of each sent entry and return what remains.
    /// Entries appended while the network request was in flight are not cleared.
    ///
    /// The read-modify-write cycle runs under the store's static lock
    /// (CC12), so a concurrent `append` is either fully before or fully after
    /// this removal — never interleaved inside it.
    @discardableResult
    public static func removeSent(_ sent: [ScrobbleEntry], from mountURL: URL) throws -> [ScrobbleEntry] {
        mutationLock.lock()
        defer { mutationLock.unlock() }
        var remaining = try readEntriesUnlocked(from: mountURL)
        for entry in sent {
            if let index = remaining.firstIndex(of: entry) {
                remaining.remove(at: index)
            }
        }
        try writeEntriesUnlocked(remaining, to: mountURL)
        return remaining
    }

    public static func clear(at mountURL: URL) throws {
        mutationLock.lock()
        defer { mutationLock.unlock() }
        let url = try verifiedFile(fileURL(for: mountURL), relativeTo: mountURL)
        guard FileManager.default.fileExists(atPath: url.path) else { return }
        try writeEntriesUnlocked([], to: mountURL)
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
    //
    // Retirement is reachable from the library: `readSentIdentities` and
    // `retireSent` are public, and `retireSent` forgets exactly the
    // identities whose entries are confirmed gone, so a stale tombstone
    // cannot suppress a genuinely new play once the caller retires it. The
    // read-modify-write cycles here take the same static lock as the outbox
    // (CC12).

    /// The identities of plays the service accepted whose local cleanup is
    /// unconfirmed. Empty when no flush is mid-recovery.
    ///
    /// Fail-closed: a corrupt file throws rather than reading as empty,
    /// because an empty read would send already-accepted plays again.
    public static func readSentIdentities(from mountURL: URL) throws -> Set<String> {
        mutationLock.lock()
        defer { mutationLock.unlock() }
        return try readSentIdentitiesUnlocked(from: mountURL)
    }

    private static func readSentIdentitiesUnlocked(from mountURL: URL) throws -> Set<String> {
        let url = try verifiedFile(sentURL(for: mountURL), relativeTo: mountURL)
        guard FileManager.default.fileExists(atPath: url.path) else {
            return []
        }
        let data = try readVerified(url, relativeTo: mountURL,
                                    maximumBytes: maximumSentFileBytes)
        guard !data.isEmpty else { return [] }
        let identities = try JSONDecoder().decode([String].self, from: data)
        return Set(identities)
    }

    /// Record the identities a service just accepted, merged with any
    /// already recorded, atomically beside the plays they guard.
    public static func recordSent(_ entries: [ScrobbleEntry], to mountURL: URL) throws {
        guard !entries.isEmpty else { return }
        mutationLock.lock()
        defer { mutationLock.unlock() }
        var identities = try readSentIdentitiesUnlocked(from: mountURL)
        for entry in entries {
            identities.insert(entry.identity)
        }
        try writeSentIdentitiesUnlocked(identities, to: mountURL)
    }

    /// Forget the identities whose entries are confirmed gone from the
    /// outbox, so a later flush does not treat a future play with the same
    /// identity as already sent.
    public static func retireSent(_ identities: Set<String>, from mountURL: URL) throws {
        guard !identities.isEmpty else { return }
        mutationLock.lock()
        defer { mutationLock.unlock() }
        let remaining = try readSentIdentitiesUnlocked(from: mountURL)
            .subtracting(identities)
        try writeSentIdentitiesUnlocked(remaining, to: mountURL)
    }

    private static func writeSentIdentitiesUnlocked(_ identities: Set<String>,
                                                    to mountURL: URL) throws {
        let url = try verifiedFileCreatingDirectory(sentURL(for: mountURL),
                                                    relativeTo: mountURL)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        let data = try encoder.encode(identities.sorted())
        try data.write(to: url, options: .atomic)
    }

    // MARK: - the import watermark

    /// The persisted watermark record, nil when the file does not exist.
    ///
    /// Fail-closed (CC6): an existing file that cannot be read within the
    /// byte cap or does not decode throws `corruptWatermark` instead of
    /// reading as absent. Path-safety failures propagate as
    /// `SafeMountPathError`.
    private static func readExistingWatermarkRecord(at file: URL,
                                                    mount: URL) throws -> ImportWatermark? {
        let url = try verifiedFile(file, relativeTo: mount)
        guard FileManager.default.fileExists(atPath: url.path) else { return nil }
        let data: Data
        do {
            data = try readVerified(url, relativeTo: mount,
                                    maximumBytes: maximumWatermarkFileBytes)
        } catch let error as SafeMountPathError {
            throw error
        } catch {
            throw ScrobbleHistoryStoreError.corruptWatermark(path: url.path)
        }
        guard !data.isEmpty,
              let record = try? JSONDecoder().decode(ImportWatermark.self, from: data) else {
            throw ScrobbleHistoryStoreError.corruptWatermark(path: url.path)
        }
        return record
    }

    /// The last ring sequence imported into `scrobbles.json`; 0 when nothing
    /// was ever imported.
    ///
    /// The persisted value is raised by the highest sequence the stored
    /// entries themselves carry: entries are written with their device
    /// sequence, so a volume whose watermark file was lost still does not
    /// re-import plays it already holds.
    ///
    /// Fail-closed (CC6): when the watermark file EXISTS but cannot be read
    /// or decoded, this throws `ScrobbleHistoryStoreError.corruptWatermark`
    /// rather than silently falling back to the stored entries' maximum (or
    /// to zero after the outbox was cleared) — either fallback re-imports
    /// the whole ring on the next launch and can duplicate outbound
    /// scrobbles. A MISSING file is not an error; the stored entries' own
    /// sequences answer, as before. Use this throwing API wherever the
    /// caller can surface the error.
    public static func readWatermarkChecked(from mountURL: URL,
                                            storedEntries: [ScrobbleEntry] = []) throws -> UInt32 {
        mutationLock.lock()
        defer { mutationLock.unlock() }
        return try readWatermarkUnlocked(from: mountURL,
                                         storedEntries: storedEntries)
    }

    private static func readWatermarkUnlocked(from mountURL: URL,
                                              storedEntries: [ScrobbleEntry]) throws -> UInt32 {
        let storedMaximum = storedEntries.compactMap(\.sequence).max() ?? 0
        guard let record = try readExistingWatermarkRecord(
            at: watermarkURL(for: mountURL), mount: mountURL) else {
            return storedMaximum
        }
        return max(storedMaximum, record.lastScrobbledSequence)
    }

    /// The last ring sequence imported into `scrobbles.json`; 0 when nothing
    /// was ever imported. Non-throwing companion to
    /// `readWatermarkChecked(from:storedEntries:)`.
    ///
    /// Fail-closed (CC6): an existing but unreadable, corrupt or unsafe
    /// watermark file never reads as zero or absent here — that would
    /// re-import the whole ring and duplicate outbound scrobbles. Instead
    /// the value saturates to `UInt32.max`, which suppresses the re-import.
    /// Callers that can surface the failure should use
    /// `readWatermarkChecked(from:storedEntries:)`; recovery is deliberate —
    /// delete the corrupt file and the watermark rebuilds from the stored
    /// entries' own sequences.
    public static func readWatermark(from mountURL: URL,
                                     storedEntries: [ScrobbleEntry] = []) -> UInt32 {
        mutationLock.lock()
        defer { mutationLock.unlock() }
        do {
            return try readWatermarkUnlocked(from: mountURL,
                                             storedEntries: storedEntries)
        } catch {
            return UInt32.max
        }
    }

    /// Persist the watermark atomically beside the plays it guards.
    ///
    /// Fail-closed (CC6): an existing watermark file that cannot be read or
    /// decoded is NOT silently overwritten — that would destroy the evidence
    /// of corruption and could persist a saturating value read from it
    /// (`readWatermark`'s `UInt32.max`). The throw names the file; deleting
    /// it rebuilds the watermark from the stored entries' sequences on the
    /// next import. A missing or valid existing file is written as before.
    /// A failed write is otherwise not fatal: the entries carry their
    /// sequences, so the next import still recognises what is already stored.
    public static func writeWatermark(_ sequence: UInt32, to mountURL: URL) throws {
        mutationLock.lock()
        defer { mutationLock.unlock() }
        // Refuse to clobber a corrupt existing watermark (CC6); a missing or
        // valid file writes through.
        _ = try readExistingWatermarkRecord(at: watermarkURL(for: mountURL),
                                            mount: mountURL)
        let url = try verifiedFileCreatingDirectory(watermarkURL(for: mountURL),
                                                    relativeTo: mountURL)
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
