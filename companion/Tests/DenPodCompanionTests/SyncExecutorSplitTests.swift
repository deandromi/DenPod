// DenPod companion tests — the split-out sync value, report and sweep files
// remain reachable under their original public names.

import XCTest
@testable import DenPodCompanion

final class SyncExecutorSplitTests: XCTestCase {

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    func testComposedUploadsRoutesCopiesAndRewritesByAction() {
        let copyHash = hash(1)
        let rewriteHash = hash(2)
        let copyURL = URL(fileURLWithPath: "/tmp/copy.flac")
        let copyItem = PlanItem(action: .copy, sourceHash: copyHash,
                                path: "Music/a.flac", bytes: 10)
        let convertItem = PlanItem(action: .convert, sourceHash: rewriteHash,
                                   path: "Music/b.m4a", bytes: nil)
        let renameItem = PlanItem(action: .rename(from: "Music/old.flac"),
                                  sourceHash: hash(3), path: "Music/new.flac",
                                  bytes: nil)

        let copies = PreparedUploads([
            copyHash: SyncUpload(file: copyURL, hash: copyHash)
        ])
        struct Rewrites: SyncUploadSource {
            let answer: SyncPreparation
            func preparation(for item: PlanItem) -> SyncPreparation { answer }
        }
        let rewrites = Rewrites(answer: .refused("not ready"))
        let composed = ComposedUploads(copies: copies, rewrites: rewrites)

        XCTAssertEqual(composed.preparation(for: copyItem),
                       .prepared(SyncUpload(file: copyURL, hash: copyHash)))
        XCTAssertEqual(composed.preparation(for: convertItem),
                       .refused("not ready"))
        XCTAssertEqual(composed.preparation(for: renameItem), .absent)
        XCTAssertEqual(copies.preparation(for: PlanItem(
            action: .copy, sourceHash: hash(9), path: "Music/missing.flac",
            bytes: 1)), .absent)
    }

    func testTemporaryMatcherAndSweepRoundTrip() throws {
        let fm = FileManager.default
        let dir = fm.temporaryDirectory
            .appendingPathComponent("DenPodSweepSplit-\(UUID().uuidString)",
                                    isDirectory: true)
        try fm.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: dir) }

        let id = UUID().uuidString
        let staleNames = [".denpod-tmp-\(id)",
                          ".denpod-index-\(id).tmp",
                          ".settings.json-tmp-\(id)"]
        for name in staleNames {
            try Data([1]).write(to: dir.appendingPathComponent(name))
        }
        let kept = "Song.flac"
        try Data([2]).write(to: dir.appendingPathComponent(kept))

        for name in staleNames {
            XCTAssertTrue(SyncExecutor.isStaleTemporaryName(name), name)
        }
        XCTAssertFalse(SyncExecutor.isStaleTemporaryName(kept))
        XCTAssertEqual(SyncExecutor.sweepStaleTemporaries(at: dir),
                       staleNames.count)
        XCTAssertTrue(fm.fileExists(atPath: dir.appendingPathComponent(kept).path))
        for name in staleNames {
            XCTAssertFalse(fm.fileExists(
                atPath: dir.appendingPathComponent(name).path), name)
        }
    }

    func testReportTypesMeasureFailuresPlacedAndSnapshot() {
        let placedItem = PlanItem(action: .copy, sourceHash: hash(4),
                                  path: "Music/ok.flac", bytes: 123)
        let failedItem = PlanItem(action: .remove, sourceHash: hash(5),
                                  path: "Music/gone.flac", bytes: nil)
        let report = SyncReport(refusal: nil, entries: [
            SyncReport.Entry(item: placedItem, result: .copied(bytes: 123)),
            SyncReport.Entry(item: failedItem,
                             result: .failed(.notOnVolume(path: "Music/gone.flac"))),
        ])

        XCTAssertTrue(report.ran)
        XCTAssertFalse(report.isComplete)
        XCTAssertEqual(report.failures.map(\.item), [failedItem])
        XCTAssertEqual(report.failedItems, [failedItem])
        XCTAssertEqual(report.placed.map(\.path), ["Music/ok.flac"])
        XCTAssertEqual(report.placed.map(\.bytes), [123])

        let snapshot = report.deviceSnapshot(keeping: [], freeBytes: 42)
        XCTAssertEqual(snapshot.entries.map(\.path), ["Music/ok.flac"])
        XCTAssertEqual(snapshot.freeBytes, 42)

        XCTAssertEqual(SyncRefusal.doesNotFit(bytes: 12),
                       .doesNotFit(bytes: 12))
        XCTAssertEqual(SyncFailure.cancelled, .cancelled)
    }
}
