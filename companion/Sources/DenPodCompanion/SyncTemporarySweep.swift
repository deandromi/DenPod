// DenPod companion — sweeping orphaned temporary files from a music volume.
//
// The writers that publish by rename leave a hidden temporary sibling behind
// when a cable comes out mid-write. The sweep runs at sync start, while no
// sync is in flight, and removes only regular, non-symlink files whose names
// match the companion's temporary shapes.

import Foundation

extension SyncExecutor {

    // MARK: - stale temporaries

    /// Is `name` one of this companion's hidden temporary file names?
    ///
    /// The writers that publish by rename all leave a hidden sibling behind
    /// when the cable comes out mid-write: the executor's `.denpod-tmp-*`
    /// copies, the index writer's `.denpod-index-*.tmp`, `DeviceSettings`'s
    /// `.<name>-tmp-*` atomic writes (settings files and the sync-identity
    /// map), and the cover writer's `.<name>.<uuid>.tmp`. Matching on those
    /// exact shapes — never on a user file's name — is what makes the sweep
    /// below safe to run over a whole volume.
    public static func isStaleTemporaryName(_ name: String) -> Bool {
        func canonicalUUID(_ text: Substring) -> Bool {
            guard text.count == 36, let uuid = UUID(uuidString: String(text)) else {
                return false
            }
            return uuid.uuidString == String(text)
        }
        func suffixedUUID(_ prefix: String, _ suffix: String = "") -> Bool {
            guard name.hasPrefix(prefix), name.hasSuffix(suffix),
                  name.count >= prefix.count + suffix.count else { return false }
            return canonicalUUID(name.dropFirst(prefix.count).dropLast(suffix.count))
        }

        if suffixedUUID(".denpod-tmp-") { return true }
        if suffixedUUID(".denpod-index-", ".tmp") { return true }
        // The only DeviceSettingsStore destinations on a music volume.
        for prefix in [".settings.bin-tmp-", ".settings.json-tmp-",
                       ".sync-identities.json-tmp-"] {
            if suffixedUUID(prefix) { return true }
        }
        // DenPodCoverWriter: ".<16 lowercase hex>.rgb68|rgb112.<uuid>.tmp".
        guard name.hasPrefix("."), name.hasSuffix(".tmp") else { return false }
        let parts = name.dropFirst().dropLast(4).split(
            separator: ".", omittingEmptySubsequences: false)
        guard parts.count == 3, parts[0].count == 16,
              parts[0].allSatisfy({ $0.isHexDigit && !$0.isUppercase }),
              parts[1] == "rgb68" || parts[1] == "rgb112" else { return false }
        return canonicalUUID(parts[2])
    }

    /// Remove orphaned temporary files under `root`, recursively, hidden
    /// files included. Returns how many regular files were removed.
    ///
    /// A cable pull between a writer's temp file and its rename leaves the
    /// bytes on the volume forever unless something collects them: the
    /// `.denpod-tmp-*` copy of a song is album-sized. The sweep runs at sync
    /// start, while no sync is in flight (so no live temporary can be swept
    /// from under its writer), and it touches only regular, non-symlink
    /// files whose names match `isStaleTemporaryName` — directories and
    /// symlinks are descended past, never removed.
    @discardableResult
    public static func sweepStaleTemporaries(at root: URL) -> Int {
        let fm = FileManager.default
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: root.path, isDirectory: &isDir),
              isDir.boolValue,
              let enumerator = fm.enumerator(
                  at: root,
                  includingPropertiesForKeys: [.isRegularFileKey,
                                               .isSymbolicLinkKey],
                  options: []) else {
            return 0
        }
        var removed = 0
        for url in enumerator {
            guard let url = url as? URL,
                  isStaleTemporaryName(url.lastPathComponent),
                  let values = try? url.resourceValues(
                      forKeys: [.isRegularFileKey, .isSymbolicLinkKey]),
                  values.isRegularFile == true,
                  values.isSymbolicLink != true else {
                continue
            }
            do {
                try fm.removeItem(at: url)
                removed += 1
            } catch {
                continue
            }
        }
        return removed
    }
}
