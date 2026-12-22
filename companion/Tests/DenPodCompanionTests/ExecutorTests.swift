// DenPod companion — the executor, against the sentences in §7.7 and §9.4.
//
// Every case below is one claim about the disk, and the fixture is a real one: a
// fake library in a temporary directory, a temporary "music volume" that starts
// empty, and the existing planner producing the plans. Nothing is mocked, so a
// passing case is evidence that the bytes on the volume are the bytes the plan
// named — which is what §14.5's "tested" means here.
//
// Five kinds of case:
//
//   * a plan is written with its bytes and its hashes, and the volume afterwards
//     holds exactly the paths the plan named — no more, which is how "never
//     writes anything unnamed" is shown rather than asserted in a comment;
//   * a second, changed plan changes only the lines that changed, with the report
//     of the first run used as the device snapshot (§7.7's incremental sync);
//   * a failure is reported with both hashes and leaves nothing behind that the
//     report does not mention, including the corruption case and the removals
//     that refuse to delete somebody else's music;
//   * a refusal the planner already made arrives in the report beside the failures
//     and never among them: nothing was attempted, and the device holds the
//     content under the spelling it has;
//   * paths are refusals, not traversals: `..`, absolute paths and symlinks out
//     of the volume are refused, and §7.5's doubled slash is folded rather than
//     treated as an escape.

import XCTest
@testable import DenPodCompanion

final class ExecutorTests: XCTestCase {

    private var sandbox: URL!
    private var volume: URL!
    private var library: URL!

    override func setUpWithError() throws {
        try super.setUpWithError()
        sandbox = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-executor-\(UUID().uuidString)",
                                    isDirectory: true)
        volume = sandbox.appendingPathComponent("music", isDirectory: true)
        library = sandbox.appendingPathComponent("library", isDirectory: true)
        try FileManager.default.createDirectory(at: volume,
                                                withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: library,
                                                withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let sandbox { try? FileManager.default.removeItem(at: sandbox) }
        try super.tearDownWithError()
    }

    // MARK: - fixtures

    /// Write bytes into the fake library and describe them as a track.
    private func addTrack(_ name: String, bytes: Data, devicePath: String,
                          format: AudioFormat = .flac, rate: UInt32 = 44_100,
                          depth: UInt16 = 16, kind: LibraryKind = .music)
        throws -> (track: Track, upload: SyncUpload)
    {
        let file = library.appendingPathComponent(name)
        try FileManager.default.createDirectory(at: file.deletingLastPathComponent(),
                                                withIntermediateDirectories: true)
        try bytes.write(to: file)
        let hash = try ContentHash.of(fileAt: file)
        let track = Track(contentHash: hash, path: devicePath,
                          bytes: UInt64(bytes.count), format: format,
                          sampleRate: rate, bitDepth: depth, kind: kind)
        return (track, SyncUpload(file: file, hash: hash))
    }

    private func emptyDevice(free: UInt64 = 1_000_000) -> DeviceSnapshot {
        DeviceSnapshot(entries: [], freeBytes: free)
    }

    /// The device as the previous run left it — the report is the record, so the
    /// second plan is computed from what the executor measured, not from a guess.
    ///
    /// Valid only because the run this is called on left the volume empty before
    /// it: `placed` is what one run wrote, not the whole device. A reader starting
    /// from an occupied volume merges what the report measured with what the device
    /// kept — `SyncReport.deviceSnapshot(keeping:freeBytes:)`.
    private func snapshot(of report: SyncReport, free: UInt64 = 1_000_000)
        -> DeviceSnapshot
    {
        DeviceSnapshot(entries: report.placed, freeBytes: free)
    }

    /// A plan built by hand, for the lines a planner does not produce yet (a
    /// cover, a path a hostile plan might name). `requiredBytes` is 0 on purpose:
    /// the fit is not what these cases are about, and the free space is generous.
    private func manualPlan(_ items: [PlanItem], free: UInt64 = 1_000_000)
        -> SyncPlan
    {
        SyncPlan(items: items, requiredBytes: 0, freedBytes: 0, unknownSizes: 0,
                 freeBytes: free)
    }

    private func write(_ bytes: Data, to path: String) throws -> URL {
        let url = volume.appendingPathComponent(path)
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                withIntermediateDirectories: true)
        try bytes.write(to: url)
        return url
    }

    /// The same content under a spelling that differs only in case — what the
    /// library asks for when a file was renamed inside Finder's default mode, and
    /// the one rename §9.4's volume cannot make.
    private func recased(_ track: Track, to path: String) -> Track {
        Track(contentHash: track.contentHash, path: path, bytes: track.bytes,
              format: track.format, sampleRate: track.sampleRate,
              bitDepth: track.bitDepth, kind: track.kind)
    }

    private func bytes(at path: String) throws -> Data {
        try Data(contentsOf: volume.appendingPathComponent(path))
    }

    private func exists(_ url: URL) -> Bool {
        FileManager.default.fileExists(atPath: url.path)
    }

    /// Every file on the volume as `relative path → content hash`. A file the plan
    /// did not name shows up here, which is the point: the set is asserted, not
    /// just its members.
    private func inventory() throws -> [String: ContentHash] {
        let root = volume.standardizedFileURL.resolvingSymlinksInPath()
        guard let walker = FileManager.default.enumerator(
            at: root, includingPropertiesForKeys: [.isRegularFileKey])
        else { return [:] }

        var files: [String: ContentHash] = [:]
        for case let url as URL in walker {
            let values = try url.resourceValues(forKeys: [.isRegularFileKey])
            guard values.isRegularFile == true else { continue }
            let relative = String(url.standardizedFileURL.path
                .dropFirst(root.path.count + 1))
            files[relative] = try ContentHash.of(fileAt: url)
        }
        return files
    }

    // MARK: - a plan is written as it is written

    func testAPlanIsWrittenWithTheBytesAndTheHashesItNames() throws {
        let first = try addTrack("a.flac", bytes: Data("alpha".utf8),
                                 devicePath: "Music/Album/01 alpha.flac")
        let second = try addTrack("b.flac", bytes: Data("bravo, longer".utf8),
                                  devicePath: "Music/Album/02 bravo.flac")

        let plan = SyncPlanner.plan(library: [first.track, second.track],
                                    device: emptyDevice())
        XCTAssertEqual(plan.items.count, 2)

        let executor = SyncExecutor(volume: volume, uploads: PreparedUploads([
            first.track.contentHash: first.upload,
            second.track.contentHash: second.upload,
        ]))
        let report = executor.execute(plan)

        XCTAssertTrue(report.ran)
        XCTAssertTrue(report.isComplete)
        XCTAssertEqual(report.entries.map(\.result),
                       [.copied(bytes: 5), .copied(bytes: 13)])
        XCTAssertEqual(try bytes(at: "Music/Album/01 alpha.flac"),
                       Data("alpha".utf8))
        XCTAssertEqual(try inventory(), [
            "Music/Album/01 alpha.flac": first.track.contentHash,
            "Music/Album/02 bravo.flac": second.track.contentHash,
        ])
        // The report is the device's record, measured from the disk.
        XCTAssertEqual(report.placed.map(\.path),
                       ["Music/Album/01 alpha.flac", "Music/Album/02 bravo.flac"])
        XCTAssertEqual(report.placed.map(\.bytes), [5, 13])
    }

    /// §9.10: "Covers are files beside the music." A cover is therefore a plan
    /// line like any other; nothing in the executor reads an extension.
    func testACoverIsAFileLikeAnyOther() throws {
        let file = library.appendingPathComponent("cover.jpg")
        let art = Data([0xFF, 0xD8, 0xFF, 0xE0])
        try art.write(to: file)
        let hash = try ContentHash.of(fileAt: file)

        let plan = manualPlan([
            PlanItem(action: .copy, sourceHash: hash,
                     path: "Artwork/Album/cover.jpg", bytes: UInt64(art.count)),
        ])
        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            hash: SyncUpload(file: file, hash: hash),
        ])).execute(plan)

        XCTAssertEqual(report.entries.map(\.result),
                       [.copied(bytes: UInt64(art.count))])
        XCTAssertEqual(try bytes(at: "Artwork/Album/cover.jpg"), art)
        XCTAssertEqual(try inventory(), ["Artwork/Album/cover.jpg": hash])
    }

    // MARK: - the second plan

    /// §7.7: incremental is the default, and a rename is not a transfer. The
    /// second plan is computed from the first run's report, so what changed is
    /// exactly what the person changed.
    func testASecondChangedPlanChangesOnlyWhatItNames() throws {
        let keep = try addTrack("keep.flac", bytes: Data("keep me".utf8),
                                devicePath: "Music/keep.flac")
        let move = try addTrack("move.flac", bytes: Data("move me".utf8),
                                devicePath: "Music/old name.flac")
        let drop = try addTrack("drop.flac", bytes: Data("drop me".utf8),
                                devicePath: "Music/drop.flac")

        let firstPlan = SyncPlanner.plan(
            library: [keep.track, move.track, drop.track], device: emptyDevice())
        let firstReport = SyncExecutor(volume: volume, uploads: PreparedUploads([
            keep.track.contentHash: keep.upload,
            move.track.contentHash: move.upload,
            drop.track.contentHash: drop.upload,
        ])).execute(firstPlan)
        XCTAssertTrue(firstReport.isComplete)
        XCTAssertEqual(try inventory().count, 3)

        // The person removes one track, renames another, and a third arrives.
        let added = try addTrack("added.flac", bytes: Data("added later".utf8),
                                 devicePath: "Music/added.flac")
        let renamed = Track(contentHash: move.track.contentHash,
                            path: "Music/new name.flac",
                            bytes: move.track.bytes, format: move.track.format,
                            sampleRate: move.track.sampleRate,
                            bitDepth: move.track.bitDepth)

        let secondPlan = SyncPlanner.plan(library: [keep.track, renamed, added.track],
                                          device: snapshot(of: firstReport))
        // Removals first, then the transfers, then the rename: the order is what
        // makes the plan's fit arithmetic true (§7.7), so this assertion now pins
        // that order as well as the actions.
        XCTAssertEqual(secondPlan.items.map(\.action),
                       [.remove, .copy, .rename(from: "Music/old name.flac")])

        let secondReport = SyncExecutor(volume: volume, uploads: PreparedUploads([
            added.track.contentHash: added.upload,
        ])).execute(secondPlan)

        XCTAssertTrue(secondReport.isComplete)
        XCTAssertEqual(secondReport.entries.map(\.result), [
            .removed(bytes: 7),
            .copied(bytes: 11),
            .renamed(from: "Music/old name.flac", bytes: 7),
        ])
        XCTAssertEqual(try inventory(), [
            "Music/keep.flac": keep.track.contentHash,
            "Music/new name.flac": move.track.contentHash,
            "Music/added.flac": added.track.contentHash,
        ])
        XCTAssertEqual(try bytes(at: "Music/new name.flac"),
                       Data("move me".utf8))
    }

    /// §7.7: "Interruption resumes." A partial file from a pulled cable is not in
    /// the index, so the next plan names the same path again — and the executor
    /// writes over it rather than after it.
    func testACopyCompletesAnInterruptedOneAtTheSamePath() throws {
        let track = try addTrack("a.flac", bytes: Data("the whole file".utf8),
                                 devicePath: "Music/a.flac")
        _ = try write(Data("the who".utf8), to: "Music/a.flac")

        let plan = SyncPlanner.plan(library: [track.track], device: emptyDevice())
        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            track.track.contentHash: track.upload,
        ])).execute(plan)

        XCTAssertEqual(report.entries.map(\.result), [.copied(bytes: 14)])
        XCTAssertEqual(try bytes(at: "Music/a.flac"), Data("the whole file".utf8))
        XCTAssertEqual(try inventory(), ["Music/a.flac": track.track.contentHash])
    }

    // MARK: - refusals the planner made

    /// The refusal exists in `SyncPlan`, and until it reached the report only
    /// whoever read the plan could see it. Now the app can render it: the plan
    /// keeps the refused line out, everything else runs, and the report names the
    /// line and its reason.
    ///
    /// Which list it lands in is the claim. It is `planRefusals` and not
    /// `failures`: nothing was attempted, so nothing failed, and §7.7's failure
    /// list would be reporting a track that is already on the device.
    func testAPlanWithARefusedLineRunsTheRestAndReportsTheRefusal() throws {
        let held = try addTrack("held.flac", bytes: Data("already there".utf8),
                                devicePath: "Music/Held.flac")
        _ = try write(Data("already there".utf8), to: "Music/Held.flac")
        let fresh = try addTrack("fresh.flac", bytes: Data("new content".utf8),
                                 devicePath: "Music/fresh.flac")

        let plan = SyncPlanner.plan(library: [recased(held.track,
                                                      to: "Music/held.flac"),
                                              fresh.track],
                                    device: DeviceSnapshot(entries: [
                                        DeviceEntry(sourceHash: held.track.contentHash,
                                                    path: "Music/Held.flac",
                                                    bytes: held.track.bytes),
                                    ], freeBytes: 1_000_000))
        XCTAssertEqual(plan.items.map(\.action), [.copy])
        let refusal = PlanRefusal.caseOnlyRename(heldPath: "Music/Held.flac",
                                                 path: "Music/held.flac")
        XCTAssertEqual(plan.refusals, [refusal])

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            fresh.track.contentHash: fresh.upload,
        ])).execute(plan)

        XCTAssertTrue(report.ran)
        XCTAssertEqual(report.planRefusals, [refusal])
        XCTAssertEqual(report.entries.map(\.result), [.copied(bytes: 11)])
        XCTAssertTrue(report.failures.isEmpty,
                      "a refusal the planner made is not a failure the executor had")
        XCTAssertEqual(report.failedItems, [])
        XCTAssertTrue(report.isComplete,
                      "the plan's own lines all happened; the refusal was never one")
        // The device keeps the spelling it has, and the copy the person asked for
        // arrived beside it.
        XCTAssertEqual(try inventory(), [
            "Music/Held.flac": held.track.contentHash,
            "Music/fresh.flac": fresh.track.contentHash,
        ])
    }

    /// The reported corner, on a real volume: the plan runs copies before renames
    /// and §9.4's volume folds case, so a copy to a case-variant of the rename's
    /// source would truncate the file before the rename moved it. The planner
    /// refuses that line; the rename still runs, the held bytes survive intact at
    /// the new name, and the refusal arrives in the report beside the failures
    /// rather than among them. Without the refusal this is the silent-loss case:
    /// the copy writes over the held file, the rename then fails its hash check,
    /// and the original bytes are gone.
    func testACopyOntoARenameHeldPathIsRefusedAndTheRenameStillRuns() throws {
        let heldBytes = Data("held content".utf8)
        let held = try addTrack("held.flac", bytes: heldBytes,
                                devicePath: "Music/A.flac")
        _ = try write(heldBytes, to: "Music/A.flac")
        let fresh = try addTrack("fresh.flac", bytes: Data("fresh content".utf8),
                                 devicePath: "Music/a.flac")
        let moved = Track(contentHash: held.track.contentHash,
                          path: "Music/moved.flac", bytes: held.track.bytes,
                          format: held.track.format,
                          sampleRate: held.track.sampleRate,
                          bitDepth: held.track.bitDepth)
        let device = DeviceSnapshot(entries: [
            DeviceEntry(sourceHash: held.track.contentHash, path: "Music/A.flac",
                        bytes: held.track.bytes),
        ], freeBytes: 1_000_000)

        let plan = SyncPlanner.plan(library: [moved, fresh.track], device: device)
        let refusal = PlanRefusal.transferOntoHeldPath(heldPath: "Music/A.flac",
                                                       path: "Music/a.flac")
        XCTAssertEqual(plan.refusals, [refusal])
        XCTAssertEqual(plan.items.map(\.action), [.rename(from: "Music/A.flac")])

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            fresh.track.contentHash: fresh.upload,
        ])).execute(plan)

        XCTAssertTrue(report.ran)
        XCTAssertEqual(report.planRefusals, [refusal])
        XCTAssertEqual(report.entries.map(\.result), [
            .renamed(from: "Music/A.flac", bytes: UInt64(heldBytes.count)),
        ])
        XCTAssertTrue(report.failures.isEmpty)
        XCTAssertTrue(report.isComplete)
        // The file the rename moved is the file that was there, byte for byte,
        // and the refused copy wrote nothing anywhere.
        XCTAssertEqual(try bytes(at: "Music/moved.flac"), heldBytes)
        XCTAssertEqual(try inventory(), [
            "Music/moved.flac": held.track.contentHash,
        ])
    }

    /// A plan that refused nothing reports nothing, as an empty list and not a nil
    /// that could also mean "not carried". The second case pins where the list
    /// comes from: a plan the executor refuses outright still carries the lines the
    /// planner declined, because they are facts about the plan and not about the
    /// run.
    func testAPlanWithNoRefusalReportsNone() throws {
        let track = try addTrack("a.flac", bytes: Data("alpha".utf8),
                                 devicePath: "Music/a.flac")
        let plan = SyncPlanner.plan(library: [track.track], device: emptyDevice())
        XCTAssertTrue(plan.refusals.isEmpty)

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            track.track.contentHash: track.upload,
        ])).execute(plan)

        XCTAssertTrue(report.planRefusals.isEmpty)
        XCTAssertTrue(report.failures.isEmpty)
        XCTAssertTrue(report.isComplete)

        let refusal = PlanRefusal.caseOnlyRename(heldPath: "Music/A.flac",
                                                 path: "Music/a.flac")
        let tooLarge = SyncPlan(items: [], requiredBytes: 200, freedBytes: 0,
                                unknownSizes: 0, freeBytes: 0,
                                refusals: [refusal])
        let refused = SyncExecutor(volume: volume, uploads: PreparedUploads([:]))
            .execute(tooLarge)

        XCTAssertEqual(refused.refusal, .doesNotFit(bytes: 200))
        XCTAssertTrue(refused.entries.isEmpty)
        XCTAssertEqual(refused.planRefusals, [refusal])
        XCTAssertTrue(refused.failures.isEmpty)
    }

    /// The refusals belong to the plan, so a second, changed plan reports its own.
    /// The device kept the case it had, so the same line is refused again while the
    /// track the person added runs beside it — and the first report still says what
    /// the first plan refused. No state on the executor, nothing carried over and
    /// nothing lost.
    func testTheRefusalsAreTheSecondPlansAndNotCarriedOver() throws {
        let held = try addTrack("held.flac", bytes: Data("already there".utf8),
                                devicePath: "Music/Held.flac")
        _ = try write(Data("already there".utf8), to: "Music/Held.flac")
        let first = try addTrack("first.flac", bytes: Data("first".utf8),
                                 devicePath: "Music/first.flac")
        let reCased = recased(held.track, to: "Music/held.flac")
        let heldEntry = DeviceEntry(sourceHash: held.track.contentHash,
                                    path: "Music/Held.flac",
                                    bytes: held.track.bytes)

        let firstPlan = SyncPlanner.plan(library: [reCased, first.track],
                                         device: DeviceSnapshot(entries: [heldEntry],
                                                                freeBytes: 1_000_000))
        let firstReport = SyncExecutor(volume: volume, uploads: PreparedUploads([
            first.track.contentHash: first.upload,
        ])).execute(firstPlan)

        XCTAssertEqual(firstPlan.items.map(\.action), [.copy])
        XCTAssertEqual(firstPlan.refusals.count, 1)
        XCTAssertEqual(firstReport.planRefusals, firstPlan.refusals)
        XCTAssertTrue(firstReport.failures.isEmpty)

        // The person adds a track. The device is the first report's record plus the
        // file the run did not touch — the refused line was never an entry.
        let added = try addTrack("added.flac", bytes: Data("added later".utf8),
                                 devicePath: "Music/added.flac")
        let secondPlan = SyncPlanner.plan(
            library: [reCased, first.track, added.track],
            device: DeviceSnapshot(entries: [heldEntry] + firstReport.placed,
                                   freeBytes: 1_000_000))
        XCTAssertEqual(secondPlan.items.map(\.action), [.copy])
        XCTAssertEqual(secondPlan.refusals, firstPlan.refusals)

        let secondReport = SyncExecutor(volume: volume, uploads: PreparedUploads([
            added.track.contentHash: added.upload,
        ])).execute(secondPlan)

        XCTAssertEqual(secondReport.planRefusals, firstReport.planRefusals)
        XCTAssertEqual(secondReport.entries.map(\.result), [.copied(bytes: 11)])
        XCTAssertTrue(secondReport.failures.isEmpty)
        // The earlier report is a value, not a view onto the latest run.
        XCTAssertEqual(firstReport.planRefusals, firstPlan.refusals)
        XCTAssertEqual(try inventory(), [
            "Music/Held.flac": held.track.contentHash,
            "Music/first.flac": first.track.contentHash,
            "Music/added.flac": added.track.contentHash,
        ])
    }

    // MARK: - the failure path

    func testAFileThatDoesNotMatchItsHashIsNotLeftOnTheVolume() throws {
        let track = try addTrack("corrupt.flac",
                                 bytes: Data("what the plan expects".utf8),
                                 devicePath: "Music/corrupt.flac")
        let plan = SyncPlanner.plan(library: [track.track], device: emptyDevice())

        // The file changes between being hashed and being copied. The plan is now
        // a lie, and the executor's job is to notice rather than to write it.
        try Data("something else entirely".utf8).write(to: track.upload.file)
        let actual = try ContentHash.of(fileAt: track.upload.file)

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            track.track.contentHash: track.upload,
        ])).execute(plan)

        XCTAssertEqual(report.entries.map(\.result), [
            .failed(.hashMismatch(expected: track.track.contentHash, actual: actual)),
        ])
        XCTAssertFalse(report.isComplete)
        XCTAssertEqual(report.failedItems, plan.items)
        XCTAssertTrue(report.placed.isEmpty)
        XCTAssertTrue(try inventory().isEmpty,
                      "a file that fails verification must not be left behind")
    }

    /// A copy may not be written from a file claiming another hash: the plan names
    /// content, and `sourceHash` is the name. The check is against the plan's hash,
    /// not against whatever the upload says about itself.
    func testACopyIsHeldToTheHashThePlanNames() throws {
        let track = try addTrack("a.flac", bytes: Data("alpha".utf8),
                                 devicePath: "Music/a.flac")
        let other = library.appendingPathComponent("other.flac")
        try Data("other".utf8).write(to: other)
        let otherHash = try ContentHash.of(fileAt: other)
        let plan = SyncPlanner.plan(library: [track.track], device: emptyDevice())

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            track.track.contentHash: SyncUpload(file: other, hash: otherHash),
        ])).execute(plan)

        XCTAssertEqual(report.entries.map(\.result), [
            .failed(.hashMismatch(expected: track.track.contentHash,
                                  actual: otherHash)),
        ])
        XCTAssertTrue(try inventory().isEmpty)
    }

    // MARK: - atomic publish and the same-file guard

    /// A write lands in a hidden temporary sibling and replaces the
    /// destination only after verification: a copy whose bytes do not
    /// match the plan's hash leaves the file already at the destination
    /// untouched, and no temporary behind in the destination folder.
    func testAtomicPublishPreservesExistingDestinationOnHashMismatch() throws {
        let kept = try write(Data("previous contents".utf8),
                             to: "Music/Song.flac")
        let track = try addTrack("new.flac", bytes: Data("plan contents".utf8),
                                 devicePath: "Music/Song.flac")
        // The upload is a different file than the one the plan named.
        let other = library.appendingPathComponent("other.flac")
        try Data("other contents".utf8).write(to: other)
        let otherHash = try ContentHash.of(fileAt: other)
        let plan = SyncPlanner.plan(library: [track.track], device: emptyDevice())

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            track.track.contentHash: SyncUpload(file: other, hash: otherHash),
        ])).execute(plan)

        XCTAssertEqual(report.entries.map(\.result), [
            .failed(.hashMismatch(expected: track.track.contentHash,
                                  actual: otherHash)),
        ])
        XCTAssertEqual(try Data(contentsOf: kept), Data("previous contents".utf8),
                       "the destination keeps what it held")
        let musicDir = volume.appendingPathComponent("Music")
        let leftovers = try FileManager.default.contentsOfDirectory(atPath: musicDir.path)
            .filter { $0.hasPrefix(".denpod-tmp-") }
        XCTAssertTrue(leftovers.isEmpty,
                      "no temporary publish file is left behind: \(leftovers)")
        XCTAssertEqual(try inventory().keys.sorted(), ["Music/Song.flac"])
    }

    /// A staged file that already lives at its destination — on the volume
    /// itself, or reached through a symlink — is verified and reported as
    /// the no-op copy, never truncated by copying it onto itself.
    func testSourceEqualToDestinationIsVerifiedNoOpCopy() throws {
        let content = Data("already on the volume".utf8)
        let onVolume = try write(content, to: "Music/Song.flac")
        let hash = try ContentHash.of(fileAt: onVolume)
        let track = Track(contentHash: hash, path: "Music/Song.flac",
                          bytes: UInt64(content.count), format: .flac,
                          sampleRate: 44_100, bitDepth: 16)
        let plan = SyncPlanner.plan(library: [track], device: emptyDevice())
        let attributesBefore = try FileManager.default.attributesOfItem(atPath: onVolume.path)
        let modifiedBefore = try onVolume.resourceValues(
            forKeys: [.contentModificationDateKey]).contentModificationDate

        // Directly: the upload is the destination file itself.
        let direct = SyncExecutor(volume: volume, uploads: PreparedUploads([
            hash: SyncUpload(file: onVolume, hash: hash),
        ])).execute(plan)
        XCTAssertEqual(direct.entries.map(\.result),
                       [.copied(bytes: UInt64(content.count))])
        XCTAssertEqual(try Data(contentsOf: onVolume), content)

        // Through a symlink in the library pointing at the destination.
        let link = library.appendingPathComponent("linked.flac")
        try FileManager.default.createSymbolicLink(at: link, withDestinationURL: onVolume)
        let linked = SyncExecutor(volume: volume, uploads: PreparedUploads([
            hash: SyncUpload(file: link, hash: hash),
        ])).execute(plan)
        XCTAssertEqual(linked.entries.map(\.result),
                       [.copied(bytes: UInt64(content.count))])
        XCTAssertEqual(try Data(contentsOf: onVolume), content)

        let attributesAfter = try FileManager.default.attributesOfItem(atPath: onVolume.path)
        XCTAssertEqual(
            (attributesAfter[.systemFileNumber] as? NSNumber)?.uint64Value,
            (attributesBefore[.systemFileNumber] as? NSNumber)?.uint64Value,
            "the file was not replaced")
        XCTAssertEqual(
            try onVolume.resourceValues(forKeys: [.contentModificationDateKey])
                .contentModificationDate,
            modifiedBefore, "the file was not rewritten")
        let musicDir = volume.appendingPathComponent("Music")
        let leftovers = try FileManager.default.contentsOfDirectory(atPath: musicDir.path)
            .filter { $0.hasPrefix(".denpod-tmp-") }
        XCTAssertTrue(leftovers.isEmpty, "no temporary file is left behind")
    }

    /// §7.7: "One broken file never holds the library hostage." The queue retries
    /// and the plan finishes; the executor's part is that later lines still run.
    func testABrokenFileDoesNotStopTheRestOfThePlan() throws {
        let broken = try addTrack("broken.flac", bytes: Data("expected".utf8),
                                  devicePath: "Music/broken.flac")
        let good = try addTrack("good.flac", bytes: Data("fine".utf8),
                                devicePath: "Music/good.flac")
        let plan = SyncPlanner.plan(library: [broken.track, good.track],
                                    device: emptyDevice())

        try Data("not what was hashed".utf8).write(to: broken.upload.file)
        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            broken.track.contentHash: broken.upload,
            good.track.contentHash: good.upload,
        ])).execute(plan)

        XCTAssertEqual(report.entries.count, 2)
        XCTAssertFalse(report.entries[0].succeeded)
        XCTAssertEqual(report.entries[1].result, .copied(bytes: 4))
        XCTAssertEqual(try inventory(), ["Music/good.flac": good.track.contentHash])
    }

    /// §7.7: "If it does not fit, the app says so before the transfer with a
    /// number — and never discovers it halfway through."
    func testAPlanThatDoesNotFitWritesNothing() throws {
        let a = try addTrack("a.flac", bytes: Data(repeating: 0, count: 200),
                             devicePath: "Music/a.flac")
        let b = try addTrack("b.flac", bytes: Data(repeating: 1, count: 200),
                             devicePath: "Music/b.flac")
        let plan = SyncPlanner.plan(library: [a.track, b.track],
                                    device: emptyDevice(free: 350))
        XCTAssertEqual(plan.fit, .exceeds(bytes: 50))

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            a.track.contentHash: a.upload,
            b.track.contentHash: b.upload,
        ])).execute(plan)

        XCTAssertEqual(report.refusal, .doesNotFit(bytes: 50))
        XCTAssertFalse(report.ran)
        XCTAssertFalse(report.isComplete)
        XCTAssertTrue(report.entries.isEmpty)
        XCTAssertTrue(try inventory().isEmpty)
    }

    /// §7.7's number is due even when another line's size is unknown: the known
    /// transfers already exceed the volume, so the executor must refuse before it
    /// writes. Answering `.unknown` would let it start and discover the shortfall
    /// halfway through — the one thing §7.7 says a sync never does.
    func testAPlanWithAKnownExcessAndAnUnknownSizeWritesNothing() throws {
        let a = try addTrack("a.flac", bytes: Data(repeating: 0, count: 200),
                             devicePath: "Music/a.flac")
        let b = try addTrack("b.flac", bytes: Data(repeating: 1, count: 200),
                             devicePath: "Music/b.flac",
                             rate: 192_000, depth: 24)
        let plan = SyncPlanner.plan(library: [a.track, b.track],
                                    device: emptyDevice(free: 100))
        XCTAssertEqual(plan.unknownSizes, 1)
        XCTAssertEqual(plan.fit, .exceeds(bytes: 100))

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            a.track.contentHash: a.upload,
            b.track.contentHash: b.upload,
        ])).execute(plan)

        XCTAssertEqual(report.refusal, .doesNotFit(bytes: 100))
        XCTAssertTrue(report.entries.isEmpty)
        XCTAssertTrue(try inventory().isEmpty)
    }

    func testUnknownConversionSizeRefusesTheWholePlanBeforeAnyRemoval() throws {
        let item = PlanItem(action: .convert,
                            sourceHash: ContentHash(String(repeating: "a", count: 64))!,
                            path: "Music/unknown.m4a", bytes: nil)
        let plan = SyncPlan(items: [item], requiredBytes: 0, freedBytes: 0,
                            unknownSizes: 1, freeBytes: 1_000_000)
        let report = SyncExecutor(volume: volume,
                                  uploads: PreparedUploads([:])).execute(plan)
        XCTAssertEqual(report.refusal, .unknownSizes(1))
        XCTAssertTrue(report.entries.isEmpty)
        XCTAssertTrue(try inventory().isEmpty)
    }

    func testFailedRemovalCannotBeFollowedByAnOverwriteOfTheSamePath() throws {
        let oldBytes = Data("old bytes must survive".utf8)
        let destination = try write(oldBytes, to: "Music/shared.flac")
        let oldHash = try ContentHash.of(fileAt: destination)
        let wrongHash = ContentHash(String(repeating: "f", count: 64))!
        XCTAssertNotEqual(oldHash, wrongHash)
        let new = try addTrack("new.flac", bytes: Data("new bytes".utf8),
                               devicePath: "Music/shared.flac")
        let plan = manualPlan([
            PlanItem(action: .remove, sourceHash: wrongHash,
                     path: "Music/shared.flac", bytes: 0),
            PlanItem(action: .copy, sourceHash: new.track.contentHash,
                     path: "Music/shared.flac", bytes: new.track.bytes),
        ])

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            new.track.contentHash: new.upload,
        ])).execute(plan)

        XCTAssertEqual(report.entries.count, 2)
        XCTAssertFalse(report.entries[0].succeeded)
        XCTAssertEqual(report.entries[1].result,
                       .failed(.destinationOccupied(path: "Music/shared.flac")))
        XCTAssertEqual(try bytes(at: "Music/shared.flac"), oldBytes)
    }

    // MARK: - removals

    func testARemovalDoesNotDeleteAFileThatIsNotTheNamedContent() throws {
        let file = try write(Data("somebody else's music".utf8),
                             to: "Music/other.flac")
        let actual = try ContentHash.of(fileAt: file)
        let named = ContentHash(String(repeating: "a", count: 64))!

        let plan = manualPlan([
            PlanItem(action: .remove, sourceHash: named,
                     path: "Music/other.flac", bytes: 0),
        ])
        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([:]))
            .execute(plan)

        XCTAssertEqual(report.entries.map(\.result),
                       [.failed(.hashMismatch(expected: named, actual: actual))])
        XCTAssertEqual(try inventory(), ["Music/other.flac": actual])
    }

    /// Re-running an interrupted plan must not report a failure for a removal it
    /// already finished: a removal is defined by the end state.
    func testARemovalOfSomethingAlreadyGoneIsDone() throws {
        let named = ContentHash(String(repeating: "b", count: 64))!
        let plan = manualPlan([
            PlanItem(action: .remove, sourceHash: named,
                     path: "Music/gone.flac", bytes: 0),
        ])

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([:]))
            .execute(plan)

        XCTAssertEqual(report.entries.map(\.result), [.removed(bytes: 0)])
        XCTAssertTrue(report.isComplete)
    }

    // MARK: - renames

    func testARenameRefusesAnOccupiedDestination() throws {
        let old = try write(Data("the content".utf8), to: "Music/old.flac")
        let hash = try ContentHash.of(fileAt: old)
        _ = try write(Data("already here".utf8), to: "Music/new.flac")
        let occupied = try ContentHash.of(fileAt: volume
            .appendingPathComponent("Music/new.flac"))

        let plan = manualPlan([
            PlanItem(action: .rename(from: "Music/old.flac"), sourceHash: hash,
                     path: "Music/new.flac", bytes: nil),
        ])
        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([:]))
            .execute(plan)

        XCTAssertEqual(report.entries.map(\.result), [
            .failed(.destinationOccupied(path: "Music/new.flac")),
        ])
        XCTAssertEqual(try inventory(), [
            "Music/old.flac": hash,
            "Music/new.flac": occupied,
        ])
    }

    func testARenameDoesNotMoveAFileThatIsNotTheNamedContent() throws {
        let old = try write(Data("not the content".utf8), to: "Music/old.flac")
        let actual = try ContentHash.of(fileAt: old)
        let named = ContentHash(String(repeating: "c", count: 64))!

        let plan = manualPlan([
            PlanItem(action: .rename(from: "Music/old.flac"), sourceHash: named,
                     path: "Music/new.flac", bytes: nil),
        ])
        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([:]))
            .execute(plan)

        XCTAssertEqual(report.entries.map(\.result),
                       [.failed(.hashMismatch(expected: named, actual: actual))])
        XCTAssertEqual(try inventory(), ["Music/old.flac": actual])
    }

    func testARenameOfAMissingSourceIsReported() throws {
        let named = ContentHash(String(repeating: "d", count: 64))!
        let plan = manualPlan([
            PlanItem(action: .rename(from: "Music/missing.flac"), sourceHash: named,
                     path: "Music/new.flac", bytes: nil),
        ])

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([:]))
            .execute(plan)

        XCTAssertEqual(report.entries.map(\.result),
                       [.failed(.notOnVolume(path: "Music/missing.flac"))])
        XCTAssertTrue(try inventory().isEmpty)
    }

    // MARK: - paths are refusals, not traversals

    func testAPathOutsideTheVolumeIsRefused() throws {
        let outside = sandbox.appendingPathComponent("outside", isDirectory: true)
        try FileManager.default.createDirectory(at: outside,
                                                withIntermediateDirectories: true)
        let executor = SyncExecutor(volume: volume, uploads: PreparedUploads([:]))
        let named = ContentHash(String(repeating: "e", count: 64))!

        let refused = ["../outside/escape.flac", "/tmp/escape.flac",
                       "Music/../../escape.flac", "", "Music/./escape.flac"]
        for path in refused {
            let report = executor.execute(manualPlan([
                PlanItem(action: .copy, sourceHash: named, path: path, bytes: 1),
            ]))
            XCTAssertEqual(report.entries.map(\.result),
                           [.failed(.planRefused(path: path))], path)
        }

        // A rename's source is a path too, and it is refused the same way.
        let movement = executor.execute(manualPlan([
            PlanItem(action: .rename(from: "../outside/escape.flac"),
                     sourceHash: named, path: "Music/new.flac", bytes: nil),
        ]))
        XCTAssertEqual(movement.entries.map(\.result),
                       [.failed(.planRefused(path: "../outside/escape.flac"))])
        XCTAssertFalse(exists(outside.appendingPathComponent("escape.flac")))
    }

    func testASymlinkCannotCarryAPlanOutsideTheVolume() throws {
        let outside = sandbox.appendingPathComponent("outside", isDirectory: true)
        try FileManager.default.createDirectory(at: outside,
                                                withIntermediateDirectories: true)
        let music = volume.appendingPathComponent("Music", isDirectory: true)
        try FileManager.default.createDirectory(at: music,
                                                withIntermediateDirectories: true)
        try FileManager.default.createSymbolicLink(
            at: music.appendingPathComponent("link"), withDestinationURL: outside)

        let file = library.appendingPathComponent("a.flac")
        try Data("alpha".utf8).write(to: file)
        let hash = try ContentHash.of(fileAt: file)
        let path = "Music/link/escape.flac"

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            hash: SyncUpload(file: file, hash: hash),
        ])).execute(manualPlan([
            PlanItem(action: .copy, sourceHash: hash, path: path, bytes: 5),
        ]))

        XCTAssertEqual(report.entries.map(\.result), [.failed(.planRefused(path: path))])
        XCTAssertFalse(exists(outside.appendingPathComponent("escape.flac")))
        XCTAssertTrue(try inventory().isEmpty)
    }

    /// §7.5 spells the folder `Unknown//Unsorted` with the doubled slash. HFS+
    /// holds one directory for it, so the executor folds the empty component —
    /// and keeps the plan's spelling in the report, which is what the index says.
    func testTheUnsortedFolderIsOneFolderEvenWithItsDoubledSlash() throws {
        let file = library.appendingPathComponent("untagged.bin")
        let untagged = Data("no tags at all".utf8)
        try untagged.write(to: file)
        let hash = try ContentHash.of(fileAt: file)
        let path = unsortedFolder + "/untagged.flac"
        XCTAssertTrue(path.contains("//"))

        let plan = manualPlan([
            PlanItem(action: .copy, sourceHash: hash, path: path,
                     bytes: UInt64(untagged.count)),
        ])
        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            hash: SyncUpload(file: file, hash: hash),
        ])).execute(plan)

        XCTAssertEqual(report.entries.first?.item.path, path)
        XCTAssertEqual(report.entries.map(\.result),
                       [.copied(bytes: UInt64(untagged.count))])
        XCTAssertEqual(try inventory(), ["Unknown/Unsorted/untagged.flac": hash])
    }

    // MARK: - the transformation seam

    func testAConversionWithNoArtefactIsReportedNotCopied() throws {
        let track = try addTrack("odd.opus", bytes: Data(repeating: 7, count: 30),
                                 devicePath: "Music/odd.flac", format: .opus)
        let plan = SyncPlanner.plan(library: [track.track], device: emptyDevice())
        XCTAssertEqual(plan.items.map(\.action), [.convert])

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([:]))
            .execute(manualPlan(plan.items))

        XCTAssertEqual(report.entries.map(\.result), [.failed(.notPrepared(reason: nil))])
        XCTAssertTrue(try inventory().isEmpty)
    }

    func testAConvertedFileIsVerifiedAgainstTheArtefactsHash() throws {
        let source = try addTrack("odd.opus", bytes: Data(repeating: 7, count: 30),
                                  devicePath: "Music/odd.flac", format: .opus)
        let plan = SyncPlanner.plan(library: [source.track], device: emptyDevice())
        XCTAssertNil(plan.items.first?.bytes)

        let artefact = library.appendingPathComponent("converted/alac.bin")
        try FileManager.default.createDirectory(
            at: artefact.deletingLastPathComponent(),
            withIntermediateDirectories: true)
        let alac = Data(repeating: 9, count: 64)
        try alac.write(to: artefact)
        let alacHash = try ContentHash.of(fileAt: artefact)
        let measuredPlan = SyncPlanner.plan(
            library: [source.track], device: emptyDevice(),
            transformedBytes: [source.track.contentHash: UInt64(alac.count)])

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            source.track.contentHash: SyncUpload(file: artefact, hash: alacHash),
        ])).execute(measuredPlan)

        XCTAssertEqual(report.entries.map(\.result), [.copied(bytes: 64)])
        XCTAssertEqual(try bytes(at: "Music/odd.flac"), alac)
        XCTAssertEqual(try inventory(), ["Music/odd.flac": alacHash])
        // §7.7's identity is the source, and the size is the artefact's, measured.
        XCTAssertEqual(report.placed.first?.sourceHash, source.track.contentHash)
        XCTAssertEqual(report.placed.first?.bytes, 64)
    }

    // MARK: - the hash the suite is built on

    func testTheFileHashIsSha256OfTheBytes() throws {
        let file = library.appendingPathComponent("abc.bin")
        try Data("abc".utf8).write(to: file)
        XCTAssertEqual(try ContentHash.of(fileAt: file).hex,
                       "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")

        try Data().write(to: file)
        XCTAssertEqual(try ContentHash.of(fileAt: file).hex,
                       "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")
    }

    // MARK: - stale temporaries (COMP-04)

    /// The sweep removes exactly the hidden temporaries the companion's
    /// writers can orphan — executor copies, index, settings/identity
    /// atomic writes, covers — recursively, and nothing else: real music,
    /// a merely-hidden file, a directory with a temporary's name, and a
    /// symlink with a temporary's name all survive.
    func testSweepStaleTemporariesRemovesOnlyOrphanedTemporaries() throws {
        func plant(_ relative: String) throws -> URL {
            let url = volume.appendingPathComponent(relative)
            try FileManager.default.createDirectory(
                at: url.deletingLastPathComponent(),
                withIntermediateDirectories: true)
            try Data("stale".utf8).write(to: url)
            return url
        }

        let id = UUID().uuidString
        let stale = [
            try plant(".denpod-tmp-\(id)"),
            try plant("Music/.denpod-tmp-\(id)"),
            try plant(".denpod-index-\(id).tmp"),
            try plant(".denpod/.settings.bin-tmp-\(id)"),
            try plant(".denpod/.sync-identities.json-tmp-\(id)"),
            try plant("Covers/.abcd1234abcd1234.rgb68.\(id).tmp"),
        ]
        let kept = [
            try plant("Music/Song.flac"),
            try plant(".hidden-notes"),
            try plant("Music/.normal-hidden"),
            try plant("Covers/abcd1234.rgb68"),
            try plant(".notes-tmp-\(id)"),
            try plant(".denpod-tmp-not-a-uuid"),
            try plant("Covers/.not-a-cover.\(id).tmp"),
        ]
        let tempDir = volume.appendingPathComponent(".denpod-tmp-dir")
        try FileManager.default.createDirectory(at: tempDir,
                                                withIntermediateDirectories: true)
        let link = volume.appendingPathComponent(".denpod-tmp-link")
        try FileManager.default.createSymbolicLink(
            at: link, withDestinationURL: kept[0])

        let removed = SyncExecutor.sweepStaleTemporaries(at: volume)

        XCTAssertEqual(removed, stale.count)
        for url in stale {
            XCTAssertFalse(FileManager.default.fileExists(atPath: url.path),
                           url.lastPathComponent)
        }
        for url in kept {
            XCTAssertTrue(FileManager.default.fileExists(atPath: url.path),
                          url.lastPathComponent)
        }
        XCTAssertTrue(FileManager.default.fileExists(atPath: tempDir.path))
        XCTAssertTrue(FileManager.default.fileExists(atPath: link.path))

        XCTAssertTrue(SyncExecutor.isStaleTemporaryName(".denpod-tmp-\(id)"))
        XCTAssertTrue(SyncExecutor.isStaleTemporaryName(".denpod-index-\(id).tmp"))
        XCTAssertTrue(SyncExecutor.isStaleTemporaryName(".settings.json-tmp-\(id)"))
        XCTAssertTrue(SyncExecutor.isStaleTemporaryName(
            ".abcd1234abcd1234.rgb112.\(id).tmp"))
        XCTAssertFalse(SyncExecutor.isStaleTemporaryName(".notes-tmp-\(id)"))
        XCTAssertFalse(SyncExecutor.isStaleTemporaryName(".denpod-tmp-x"))
        XCTAssertFalse(SyncExecutor.isStaleTemporaryName("Song.flac"))
        XCTAssertFalse(SyncExecutor.isStaleTemporaryName(".denpod"))
        XCTAssertFalse(SyncExecutor.isStaleTemporaryName("denpod-index"))
        XCTAssertEqual(SyncExecutor.sweepStaleTemporaries(
            at: volume.appendingPathComponent("missing")), 0)
    }

    /// The executor hashes in 64 KiB chunks; a file that crosses three chunk
    /// boundaries must hash as if it had been read in one go.
    func testTheFileHashStreamsAcrossChunkBoundaries() throws {
        let file = library.appendingPathComponent("large.bin")
        try Data(repeating: 0x41, count: 200_000).write(to: file)
        XCTAssertEqual(try ContentHash.of(fileAt: file).hex,
                       "05ece9bde690bf39239aca4213a06d0a5ddb2eb6ec9ce0c2a5593bb1832f5b2a")
    }
}
