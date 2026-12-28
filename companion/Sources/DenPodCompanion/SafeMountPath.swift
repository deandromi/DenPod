// DenPod companion — canonical mounted-volume path containment.
//
// Every `.denpod` / `Covers` / lyric sidecar read or write on a mounted
// device volume must stay inside that volume. Checking only the final path
// component is not enough: an intermediate directory (`.denpod`, `Covers`,
// a music folder) can be a symlink that points outside the mount, and a
// lexical `..` can walk out before any symlink is even consulted.
//
// `SafeMountPath` is the single place that answers "is this path safe under
// this mount?". It refuses:
//   - paths that are not lexically inside the mount (after standardization),
//   - any existing symlink component between the mount and the target,
//   - targets whose fully resolved path escapes the resolved mount,
//   - (for reads) non-regular files and files over a caller-supplied byte cap,
//     checked BEFORE the bytes are loaded into memory.
//
// Always use the URL the helper returns for the actual file operation: it is
// the standardized form that was verified, so a lexically-collapsed `..`
// cannot be re-interpreted by the filesystem through a symlink.

import Foundation

public enum SafeMountPathError: Error, Equatable, LocalizedError {
    /// The path is not inside the mount, lexically or after resolution.
    case outsideMount(path: String, mount: String)
    /// An existing component between the mount and the target is a symlink.
    case symlinkComponent(path: String)
    /// The final component exists and is a symlink.
    case symlinkTarget(path: String)
    /// The target exists but is not a regular file.
    case notRegularFile(path: String)
    /// The file exceeds the caller's byte cap (checked before reading).
    case fileTooLarge(path: String, bytes: Int64, maximumBytes: Int)

    public var errorDescription: String? {
        switch self {
        case .outsideMount(let path, let mount):
            return "path \(path) escapes the mounted volume \(mount)"
        case .symlinkComponent(let path):
            return "path component \(path) is a symlink inside a mounted volume"
        case .symlinkTarget(let path):
            return "refusing to follow symlink \(path) on a mounted volume"
        case .notRegularFile(let path):
            return "refusing non-regular file \(path) on a mounted volume"
        case .fileTooLarge(let path, let bytes, let maximumBytes):
            return "file \(path) is \(bytes) bytes, over the \(maximumBytes)-byte cap"
        }
    }
}

public enum SafeMountPath {

    // MARK: - verification

    /// Verify `directory` is contained in `mount` and that no existing
    /// component of the chain from `mount` to `directory` is a symlink.
    /// Returns the standardized directory URL that was verified; use it for
    /// the subsequent operation. The directory does not need to exist yet.
    public static func verifiedDirectory(
        _ directory: URL,
        relativeTo mount: URL,
        fileManager: FileManager = .default
    ) throws -> URL {
        let standardizedMount = mount.standardizedFileURL
        let standardizedDirectory = directory.standardizedFileURL
        try requireLexicallyContained(standardizedDirectory,
                                      mount: standardizedMount)
        try requireNoSymlinkComponents(from: standardizedMount,
                                       to: standardizedDirectory,
                                       fileManager: fileManager)
        try requireResolvedContainment(standardizedDirectory,
                                       mount: standardizedMount)
        return standardizedDirectory
    }

    /// Verify a file target under `mount`: the parent chain must satisfy
    /// `verifiedDirectory`, and the final component must not be an existing
    /// symlink. Returns the standardized file URL that was verified. The file
    /// does not need to exist yet (write targets).
    public static func verifiedFileURL(
        _ file: URL,
        relativeTo mount: URL,
        fileManager: FileManager = .default
    ) throws -> URL {
        let standardizedMount = mount.standardizedFileURL
        let standardizedFile = file.standardizedFileURL
        _ = try verifiedDirectory(standardizedFile.deletingLastPathComponent(),
                                  relativeTo: standardizedMount,
                                  fileManager: fileManager)
        if let values = try? standardizedFile.resourceValues(
            forKeys: [.isSymbolicLinkKey]),
           values.isSymbolicLink == true {
            throw SafeMountPathError.symlinkTarget(path: standardizedFile.path)
        }
        return standardizedFile
    }

    /// Create `directory` (with intermediates) only after verifying it is
    /// contained in `mount`, then verify again after creation so a raced
    /// symlink swap is caught before any file is written through it.
    /// Returns the verified standardized directory URL.
    @discardableResult
    public static func createVerifiedDirectory(
        _ directory: URL,
        relativeTo mount: URL,
        fileManager: FileManager = .default
    ) throws -> URL {
        let verified = try verifiedDirectory(directory,
                                             relativeTo: mount,
                                             fileManager: fileManager)
        try fileManager.createDirectory(at: verified,
                                        withIntermediateDirectories: true)
        return try verifiedDirectory(verified,
                                     relativeTo: mount,
                                     fileManager: fileManager)
    }

    /// Read an existing regular file under `mount` without following any
    /// symlink and without loading more than `maximumBytes` into memory.
    /// The size is checked from the file's attributes BEFORE the read, and
    /// the loaded data is checked again after it.
    public static func readVerifiedFile(
        _ file: URL,
        relativeTo mount: URL,
        maximumBytes: Int,
        fileManager: FileManager = .default
    ) throws -> Data {
        precondition(maximumBytes >= 0)
        let verified = try verifiedFileURL(file,
                                           relativeTo: mount,
                                           fileManager: fileManager)
        guard let values = try? verified.resourceValues(forKeys: [
            .isRegularFileKey, .isSymbolicLinkKey, .fileSizeKey
        ]) else {
            throw SafeMountPathError.notRegularFile(path: verified.path)
        }
        guard values.isSymbolicLink != true else {
            throw SafeMountPathError.symlinkTarget(path: verified.path)
        }
        guard values.isRegularFile == true else {
            throw SafeMountPathError.notRegularFile(path: verified.path)
        }
        if let size = values.fileSize {
            guard size <= maximumBytes else {
                throw SafeMountPathError.fileTooLarge(
                    path: verified.path,
                    bytes: Int64(size),
                    maximumBytes: maximumBytes)
            }
        }
        let data = try Data(contentsOf: verified)
        guard data.count <= maximumBytes else {
            throw SafeMountPathError.fileTooLarge(
                path: verified.path,
                bytes: Int64(data.count),
                maximumBytes: maximumBytes)
        }
        return data
    }

    /// Non-throwing containment probe for read paths whose API returns an
    /// optional: true only when the path is lexically inside the mount, no
    /// existing chain component is a symlink, and the resolved path stays
    /// inside the resolved mount.
    public static func isContained(
        _ url: URL,
        relativeTo mount: URL,
        fileManager: FileManager = .default
    ) -> Bool {
        (try? verifiedFileURL(url,
                              relativeTo: mount,
                              fileManager: fileManager)) != nil
    }

    // MARK: - primitives

    private static func requireLexicallyContained(
        _ path: URL,
        mount: URL
    ) throws {
        let mountPath = mount.path
        let pathPath = path.path
        let prefix = mountPath.hasSuffix("/") ? mountPath : mountPath + "/"
        guard pathPath == mountPath || pathPath.hasPrefix(prefix) else {
            throw SafeMountPathError.outsideMount(path: pathPath,
                                                  mount: mountPath)
        }
    }

    /// Walk every existing component from `mount` (exclusive) down to `target`
    /// (inclusive) and refuse symlinks. Components that do not exist yet end
    /// the walk — nothing below a missing component can exist.
    private static func requireNoSymlinkComponents(
        from mount: URL,
        to target: URL,
        fileManager: FileManager
    ) throws {
        let mountPath = mount.path
        let targetPath = target.path
        guard targetPath != mountPath else { return }
        let prefix = mountPath.hasSuffix("/") ? mountPath : mountPath + "/"
        guard targetPath.hasPrefix(prefix) else { return }
        let relative = String(targetPath.dropFirst(prefix.count))
        var current = mount
        for component in relative.split(separator: "/", omittingEmptySubsequences: true) {
            current = current.appendingPathComponent(String(component))
            guard let values = try? current.resourceValues(
                forKeys: [.isSymbolicLinkKey])
            else {
                // Does not exist (or unreadable): deeper components cannot
                // exist either, so the walk is done.
                return
            }
            if values.isSymbolicLink == true {
                throw SafeMountPathError.symlinkComponent(path: current.path)
            }
        }
    }

    private static func requireResolvedContainment(
        _ path: URL,
        mount: URL
    ) throws {
        let resolvedMount = mount.resolvingSymlinksInPath().standardizedFileURL
        let resolvedPath = path.resolvingSymlinksInPath().standardizedFileURL
        let mountPath = resolvedMount.path
        let pathPath = resolvedPath.path
        let prefix = mountPath.hasSuffix("/") ? mountPath : mountPath + "/"
        guard pathPath == mountPath || pathPath.hasPrefix(prefix) else {
            throw SafeMountPathError.outsideMount(path: pathPath,
                                                  mount: mountPath)
        }
    }
}
