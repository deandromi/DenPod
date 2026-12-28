// DenPod helper — capture a whole-disk raw image in-process, without `dd`
// (§8.7 step 2).
//
// The `rawImageDisk` command's allowlist vector still names `/bin/dd` —
// that vector is what the guardrails, the tests and the spelling of the
// refusal share — but the run itself streams the raw device here instead:
// read the exact device byte count (`FirmwareImageWriter.targetByteCount`,
// the ioctl-backed size a block/character device never reports through
// `st_size`), refuse before creating anything when the destination volume
// cannot hold it, stream in 256 KiB chunks hashing as it writes, flush,
// then read the finished file back and prove its SHA-256 matches what was
// written. A failed capture removes its partial file: no corrupt image is
// ever left looking like a backup.

import CryptoKit
import Darwin
import Foundation

/// In-process whole-disk capture: source device → image file, verified.
public enum RawImageCapturer {

    /// A capture that landed and read back clean: how many bytes, their
    /// SHA-256 (lowercase hex), and where the image lives.
    public struct Result: Equatable, Sendable {
        public let bytes: UInt64
        public let sha256: String
        public let destinationPath: String

        public init(bytes: UInt64, sha256: String, destinationPath: String) {
            self.bytes = bytes
            self.sha256 = sha256
            self.destinationPath = destinationPath
        }
    }

    /// Why a capture was refused. Every case is raised before a partial
    /// image can survive: the destination is removed unless the read-back
    /// proved it.
    public enum CaptureError: Error, Equatable, LocalizedError, Sendable {
        case insufficientFreeSpace(requiredBytes: UInt64, availableBytes: UInt64)
        case cannotOpenSource(String)
        case cannotOpenDestination(String)
        case ioError(String)
        case readBackMismatch(expected: String, actual: String)
        case emptyDevice

        public var errorDescription: String? {
            switch self {
            case .insufficientFreeSpace(let requiredBytes, let availableBytes):
                let requiredMB = (requiredBytes + 1024 * 1024 - 1) / (1024 * 1024)
                let availableMB = availableBytes / (1024 * 1024)
                return "not enough free space for the raw image: the capture needs "
                    + "\(requiredBytes) bytes (\(requiredMB) MB) but only "
                    + "\(availableBytes) bytes (\(availableMB) MB) are free "
                    + "at the destination — free space on the destination "
                    + "volume and try again"
            case .cannotOpenSource(let path):
                return "the source device could not be opened for reading: \(path)"
            case .cannotOpenDestination(let path):
                return "the destination image could not be opened for writing: \(path)"
            case .ioError(let detail):
                return detail
            case .readBackMismatch(let expected, let actual):
                return "raw image read-back SHA-256 \(actual) does not match "
                    + "the bytes written (\(expected)); the image was discarded"
            case .emptyDevice:
                return "the source device is empty (0 bytes); refusing to "
                    + "capture an image of nothing"
            }
        }
    }

    /// Free bytes on the volume that would hold `path`, from `statfs` on
    /// its parent directory, or nil when the volume cannot be asked.
    public static func volumeFreeBytes(forDestination path: String) -> UInt64? {
        var parent = (path as NSString).deletingLastPathComponent
        if parent.isEmpty { parent = "." }
        var volume = statfs()
        guard statfs(parent, &volume) == 0 else { return nil }
        return UInt64(volume.f_bavail) * UInt64(volume.f_bsize)
    }

    /// Stream `sourcePath` (a raw device `/dev/r<disk>`, or a regular file
    /// in tests) to `destinationPath`, byte-exact, then prove the file by
    /// reading it back.
    ///
    /// `expectedBytes` sizes a bounded stream without asking the source;
    /// without it the source is sized by
    /// `FirmwareImageWriter.targetByteCount(forPath:atFileDescriptor:)`.
    /// `availableSpaceBytes` overrides the `statfs` free-space check (the
    /// seam the tests use). The check runs before the destination is
    /// created, and any failure after it removes the partial file.
    public static func capture(sourcePath: String,
                               destinationPath: String,
                               expectedBytes: UInt64? = nil,
                               availableSpaceBytes: UInt64? = nil,
                               chunkBytes: Int = 256 * 1024) throws -> Result {
        guard chunkBytes > 0 else {
            throw CaptureError.ioError("chunk size must be positive, got \(chunkBytes)")
        }

        let srcFD = Darwin.open(sourcePath, O_RDONLY)
        guard srcFD >= 0 else {
            let openedErrno = errno
            if openedErrno == EPERM {
                throw CaptureError.cannotOpenSource(
                    "could not open \(sourcePath) for reading (errno \(openedErrno)): "
                    + String(cString: strerror(openedErrno))
                    + ". macOS blocked raw-device access (Operation not permitted): "
                    + "grant Full Disk Access to DenPod in System Settings → "
                    + "Privacy & Security → Full Disk Access, or choose "
                    + "\"Skip backup — repair directly\".")
            }
            throw CaptureError.cannotOpenSource(
                "could not open \(sourcePath) for reading (errno \(openedErrno)): "
                + String(cString: strerror(openedErrno)))
        }
        defer { Darwin.close(srcFD) }

        let totalBytes: UInt64
        if let expectedBytes {
            totalBytes = expectedBytes
        } else {
            // An empty regular file is an empty device, not an I/O
            // failure: `targetByteCount` refuses zero sizes by design, so
            // name that case here where the refusal belongs.
            var sourceStat = stat()
            if fstat(srcFD, &sourceStat) == 0,
               (sourceStat.st_mode & S_IFMT) == S_IFREG,
               sourceStat.st_size == 0 {
                throw CaptureError.emptyDevice
            }
            do {
                totalBytes = try FirmwareImageWriter.targetByteCount(
                    forPath: sourcePath, atFileDescriptor: srcFD)
            } catch {
                throw CaptureError.ioError(error.localizedDescription)
            }
        }
        guard totalBytes > 0 else { throw CaptureError.emptyDevice }

        // Free space first, before the destination exists: a 160 GB
        // capture that runs out midway leaves nothing behind to mistake
        // for a backup.
        let available = availableSpaceBytes
            ?? volumeFreeBytes(forDestination: destinationPath)
        if let available, available < totalBytes {
            throw CaptureError.insufficientFreeSpace(requiredBytes: totalBytes,
                                                     availableBytes: available)
        }

        // Stage inside a private directory beside the destination rather
        // than directly in it (CC1). The helper runs as root, so the
        // directory is root-owned mode 0700: a same-user watcher of a
        // user-writable destination directory cannot enter it, and the
        // staged name cannot be swapped between verification and
        // publication. The directory sits inside the destination's parent
        // so the final rename stays on one volume. O_EXCL and O_NOFOLLOW
        // still refuse links and collisions; the old destination is not
        // opened, truncated, or removed on any failure path.
        let stagingDirectory = try makePrivateStagingDirectory(beside: destinationPath)
        let stagedName = (destinationPath as NSString).lastPathComponent
            + ".tmp.\(UUID().uuidString)"
        let temporaryPath = (stagingDirectory as NSString)
            .appendingPathComponent(stagedName)
        var dstFD = Darwin.open(temporaryPath,
                                O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW,
                                0o600)
        guard dstFD >= 0 else {
            let openedErrno = errno
            Darwin.rmdir(stagingDirectory)
            throw CaptureError.cannotOpenDestination(
                "could not open a temporary image beside \(destinationPath) "
                + "for writing (errno \(openedErrno)): "
                + String(cString: strerror(openedErrno)))
        }
        var keepFile = false
        defer {
            if dstFD >= 0 { Darwin.close(dstFD) }
            if !keepFile {
                try? FileManager.default.removeItem(atPath: temporaryPath)
            }
            // Removed on every path; after a successful publish the rename
            // already emptied it.
            Darwin.rmdir(stagingDirectory)
        }

        var writeHasher = SHA256()
        var bytesWritten: UInt64 = 0
        var remaining = totalBytes
        while remaining > 0 {
            let want = Int(min(UInt64(chunkBytes), remaining))
            var chunk = Data(count: want)
            var readCount = 0
            while readCount < want {
                let read = chunk.withUnsafeMutableBytes { pointer -> Int in
                    Darwin.read(srcFD,
                                pointer.baseAddress!.advanced(by: readCount),
                                want - readCount)
                }
                if read < 0 {
                    let readErrno = errno
                    if readErrno == EINTR { continue }
                    throw CaptureError.ioError(
                        "read from \(sourcePath) failed after \(bytesWritten) of "
                        + "\(totalBytes) bytes (errno \(readErrno)): "
                        + String(cString: strerror(readErrno)))
                }
                if read == 0 { break }
                readCount += read
            }
            guard readCount > 0 else { break }

            let slice = chunk.prefix(readCount)
            var written = 0
            while written < readCount {
                let wrote = slice.withUnsafeBytes { pointer -> Int in
                    Darwin.write(dstFD,
                                 pointer.baseAddress!.advanced(by: written),
                                 readCount - written)
                }
                if wrote < 0 {
                    let writeErrno = errno
                    if writeErrno == EINTR { continue }
                    throw CaptureError.ioError(
                        "write to \(destinationPath) failed after \(bytesWritten) of "
                        + "\(totalBytes) bytes (errno \(writeErrno)): "
                        + String(cString: strerror(writeErrno)))
                }
                written += wrote
            }
            writeHasher.update(data: slice)
            bytesWritten += UInt64(readCount)
            remaining -= UInt64(readCount)
        }
        guard bytesWritten == totalBytes else {
            throw CaptureError.ioError(
                "short read from \(sourcePath): read \(bytesWritten) of \(totalBytes) bytes")
        }

        // Flush, then read back through the same descriptor. Re-opening the
        // path would allow a replacement between writing and verification.
        _ = fcntl(dstFD, F_FULLFSYNC)
        if fsync(dstFD) != 0 {
            let syncErrno = errno
            throw CaptureError.ioError(
                "fsync of \(destinationPath) failed (errno \(syncErrno)): "
                + String(cString: strerror(syncErrno)))
        }
        if Darwin.lseek(dstFD, 0, SEEK_SET) != 0 {
            let seekErrno = errno
            throw CaptureError.ioError(
                "could not rewind \(destinationPath) for read-back "
                + "(errno \(seekErrno)): " + String(cString: strerror(seekErrno)))
        }

        let writeHex = writeHasher.finalize().map { String(format: "%02x", $0) }.joined()
        let readBackHex = try readBackSHA256(fileDescriptor: dstFD,
                                             path: destinationPath)
        guard readBackHex == writeHex else {
            throw CaptureError.readBackMismatch(expected: writeHex, actual: readBackHex)
        }
        // Permissions and ownership are set through the still-open
        // descriptor (CC1): no path-based chmod/chown remains for a
        // watcher to race. The helper runs as root; the backup must belong
        // to the person whose disk it is — ownership is the destination
        // directory's, best effort, never fatal.
        var parent = (destinationPath as NSString).deletingLastPathComponent
        if parent.isEmpty { parent = "." }
        var parentStat = stat()
        if stat(parent, &parentStat) == 0 {
            _ = Darwin.fchown(dstFD, parentStat.st_uid, parentStat.st_gid)
        }
        _ = Darwin.fchmod(dstFD, 0o644)

        Darwin.close(dstFD)
        dstFD = -1

        // Publication is the only operation that touches the destination.
        // rename is atomic within this volume and replaces a symlink itself
        // rather than following it to a victim; the source name lives inside
        // the private staging directory, so the verified bytes cannot be
        // swapped before they are published.
        if Darwin.rename(temporaryPath, destinationPath) != 0 {
            let renameErrno = errno
            throw CaptureError.ioError(
                "could not publish the verified image at \(destinationPath) "
                + "(errno \(renameErrno)): " + String(cString: strerror(renameErrno)))
        }
        keepFile = true
        return Result(bytes: bytesWritten,
                      sha256: writeHex,
                      destinationPath: destinationPath)
    }

    /// A private mode-0700 staging directory inside the destination's
    /// parent, named with a fresh UUID (CC1). Internal so the security
    /// tests can prove its shape without racing a live capture.
    ///
    /// In production the helper runs as root, so the directory is
    /// root-owned and mode 0700 keeps a same-user watcher of a
    /// user-writable destination directory from entering it — the staged
    /// name cannot be swapped between verification and publication.
    /// `mkdir` refuses an existing name of any kind (file, link or
    /// directory), and the mode is re-asserted with `chmod` so the umask
    /// cannot widen it. A name collision retries with a fresh UUID.
    static func makePrivateStagingDirectory(beside destinationPath: String) throws -> String {
        var parent = (destinationPath as NSString).deletingLastPathComponent
        if parent.isEmpty { parent = "." }
        for _ in 0..<8 {
            let candidate = (parent as NSString)
                .appendingPathComponent(".denpod-capture-\(UUID().uuidString)")
            if Darwin.mkdir(candidate, 0o700) == 0 {
                _ = Darwin.chmod(candidate, 0o700)
                return candidate
            }
            let candidateErrno = errno
            guard candidateErrno == EEXIST else {
                throw CaptureError.cannotOpenDestination(
                    "could not create a private staging directory beside \(destinationPath) "
                    + "(errno \(candidateErrno)): "
                    + String(cString: strerror(candidateErrno)))
            }
        }
        // Eight UUID collisions in a row is not a naming accident; refuse.
        throw CaptureError.cannotOpenDestination(
            "could not create a private staging directory beside \(destinationPath) "
            + "(errno \(EEXIST)): " + String(cString: strerror(EEXIST)))
    }

    /// One local read-back pass over the already-open image, in 256 KiB chunks.
    private static func readBackSHA256(fileDescriptor fd: Int32,
                                       path: String) throws -> String {
        var hasher = SHA256()
        var buffer = Data(count: 256 * 1024)
        let bufferCount = buffer.count
        while true {
            let read = buffer.withUnsafeMutableBytes { pointer in
                Darwin.read(fd, pointer.baseAddress!, bufferCount)
            }
            if read < 0 {
                let readErrno = errno
                if readErrno == EINTR { continue }
                throw CaptureError.ioError(
                    "read-back from \(path) failed (errno \(readErrno)): "
                    + String(cString: strerror(readErrno)))
            }
            if read == 0 { break }
            hasher.update(data: buffer.prefix(read))
        }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    }
}
