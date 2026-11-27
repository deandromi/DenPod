// DenPod companion — the download step's verification, as data.
//
// §7.8's flows all end in a byte-for-byte install: the bootloader is flashed over
// DFU and the firmware is written into a boot slot, and §10.3 step 5 makes the
// device verify SHA-256 over the image before it jumps. The companion's job is the
// same check *before* the bytes are handed to a flash: a download that does not
// hash to the manifest's digest is refused by name, never passed along and left
// for the device to discover.
//
// Two rules:
//
//  1. **The expected hash comes from the manifest, not from the caller.** The
//     verification is a method on `UpdateManifest` and takes only which image it
//     is, so the two numbers cannot disagree about what was expected.
//  2. **A mismatch is a refusal, not a false return.** `UpdateDownload.refused`
//     carries both digests (or both lengths), because "the download is corrupt"
//     and "the download is a different release" are different sentences and a
//     caller that only sees `false` will write the wrong one.
//
// The hash is the existing streaming `ContentHash.of(fileAt:)` — the one definition
// of a file's content in the companion — so a 200 MB firmware image costs a 64 KiB
// buffer rather than a second copy of itself. This file takes a local file; the
// fetch that produced it belongs to the app shell (§3.10's update check), and no
// network call is part of this module or its suite.

import Foundation

/// The result of checking one downloaded image against the release.
public enum UpdateDownload: Equatable, Sendable {
    /// The bytes are the release's: this is the digest that was measured, and it
    /// is the manifest's expected one.
    case verified(ContentHash)

    case refused(UpdateDownloadRefusal)
}

/// Why a downloaded image is not the one the release describes.
public enum UpdateDownloadRefusal: Equatable, Sendable {
    /// The file is not the length the manifest names. Checked first because a
    /// truncated download is a cheaper sentence than a digest mismatch, and
    /// because `imageLength` is the field §10.3 step 4 checks against its slot.
    case length(role: UpdateImageRole, expected: UInt32, actual: UInt64)

    /// The bytes hash to something other than the manifest's SHA-256 — a tampered
    /// file, a mixed-up release, or a download that did not finish but happens to
    /// be the right length.
    case digest(role: UpdateImageRole, expected: ContentHash, actual: ContentHash)
}

extension UpdateManifest {
    /// Check a downloaded image against this release.
    ///
    /// Throws only when the file cannot be read at all (missing, permissions, an
    /// I/O error); that is a failure to perform the check, not a verdict about the
    /// bytes, and the app reports it separately. Every content verdict is a named
    /// `UpdateDownload` value.
    public func checkDownload(at file: URL,
                              for role: UpdateImageRole) throws -> UpdateDownload {
        let expectedLength = imageLength(for: role)
        let attributes = try FileManager.default.attributesOfItem(atPath: file.path)
        guard let size = (attributes[.size] as? NSNumber)?.uint64Value else {
            throw UpdateDownloadError(path: file.path)
        }
        guard size == UInt64(expectedLength) else {
            return .refused(.length(role: role, expected: expectedLength, actual: size))
        }

        let actualHash = try ContentHash.of(fileAt: file)
        let expectedHash = imageSHA256(for: role)
        guard actualHash == expectedHash else {
            return .refused(.digest(role: role, expected: expectedHash, actual: actualHash))
        }
        return .verified(actualHash)
    }
}

/// A file whose size the filesystem would not report. Not a verdict on the image:
/// the caller has no number to compare, so the check cannot be said to have run.
private struct UpdateDownloadError: LocalizedError {
    let path: String

    var errorDescription: String? {
        "the size of \(path) could not be read"
    }
}
