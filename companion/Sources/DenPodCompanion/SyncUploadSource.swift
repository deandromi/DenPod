// DenPod companion — the seam a plan line asks for its upload bytes.
//
// `SyncPlanner` names content by hash and a device path; the app and the
// transcoder supply the file per line through `SyncUploadSource`. Copies come
// from the app's own map (`PreparedUploads`) and rewrites from the producer,
// composed by action in `ComposedUploads` so one side never answers for the
// other's line.

import Foundation

/// The bytes one plan item should upload, and the hash they must have.
public struct SyncUpload: Equatable, Sendable {
    /// The file to read on the Mac.
    public let file: URL

    /// The SHA-256 the written file must have. For a `.copy` this is the item's
    /// own `sourceHash`, because a copy does not change the bytes. For a
    /// reduction or a conversion it is the hash of the file the transcoder
    /// produced, which the plan cannot carry: `PlanItem.bytes` is nil for those
    /// for the same reason (§7.7 — no one has measured the output yet).
    public let hash: ContentHash

    public init(file: URL, hash: ContentHash) {
        self.file = file
        self.hash = hash
    }
}

/// What a source answers for one line of the plan.
///
/// Three answers and not an optional, because two of them are different facts:
/// `absent` means no such file exists yet (the app has not located the copy, or
/// the line is not this source's work), while `refused` means the bytes were
/// attempted and could not be made, with the engine's own sentence. §7.7's failure
/// list shows the second; collapsing it into nil is how the reason used to be lost.
public enum SyncPreparation: Equatable, Sendable {
    /// The file to write for this line. For a `.copy` it is the app's own file;
    /// for a `.reduce` or `.convert` it is the producer's artefact, with the hash
    /// the written bytes must have.
    case prepared(SyncUpload)

    /// This source has nothing for this line. Nothing was attempted.
    case absent

    /// This line could not become a file, and `reason` is the sentence that says
    /// why. The executor reports it as `.notPrepared(reason:)`; the report is the
    /// single failure list.
    case refused(String)
}

/// What the app must answer for every transferring item.
///
/// The plan names content by hash and a device path; it cannot name a file on the
/// Mac, because §7.3's one library is the Mac's own layout and the device path is
/// placed. So the app supplies the answer per line, and this protocol is the seam.
///
/// It is keyed by the line and not by the content hash. Two lines can name the
/// same bytes — two paths for one song, or a `.copy` beside a `.convert` — and a
/// hash-keyed answer lets one line's file (or one line's failure) silently speak
/// for the other. A line's owner is decided by its action, in `ComposedUploads`.
public protocol SyncUploadSource: Sendable {
    /// The file to write for this line, or why there is none.
    func preparation(for item: PlanItem) -> SyncPreparation
}

/// The app's own files, keyed by the content a copy line names.
///
/// A `.copy` line is one file of known content, so a content-keyed map is enough
/// for that side. It does not decide by action: a caller that hands it a rewriting
/// line is asking the wrong source, and `ComposedUploads` is what keeps the two
/// sides from speaking for each other.
public struct PreparedUploads: SyncUploadSource, Sendable {
    private let bySource: [ContentHash: SyncUpload]

    public init(_ uploads: [ContentHash: SyncUpload]) {
        self.bySource = uploads
    }

    public func preparation(for item: PlanItem) -> SyncPreparation {
        guard let upload = bySource[item.sourceHash] else { return .absent }
        return .prepared(upload)
    }
}

/// The app's two sources, composed by line: copies from the app, rewrites from the
/// producer.
///
/// The action decides which side is asked, and only that side is asked. A `.copy`
/// is the app's file; a `.reduce` or `.convert` is the producer's artefact. Asking
/// both and letting one win is the silent tie-break this type replaces: one content
/// hash can appear on both sides, and neither may answer for the other's line.
public struct ComposedUploads: SyncUploadSource, Sendable {
    private let copies: any SyncUploadSource
    private let rewrites: any SyncUploadSource

    public init(copies: any SyncUploadSource,
                rewrites: any SyncUploadSource) {
        self.copies = copies
        self.rewrites = rewrites
    }

    public func preparation(for item: PlanItem) -> SyncPreparation {
        switch item.action {
        case .copy:
            return copies.preparation(for: item)
        case .reduce, .convert, .convertToAAC320:
            return rewrites.preparation(for: item)
        case .rename, .remove:
            // Nothing is written for these lines, so no source is asked.
            return .absent
        }
    }
}
