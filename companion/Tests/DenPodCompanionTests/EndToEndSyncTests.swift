// DenPod companion tests — §7.7's plan and disk, end to end.
//
// The planner's arithmetic and the executor's writes are tested separately
// elsewhere; these cases are the seam between them, where the one sentence that
// binds both is decided:
//
//   "The plan runs its removals before the transfers, so the space the
//    arithmetic counts is free on the disk when a transfer spends it."
//
// A real temporary volume and a real temporary library are used, so the second
// half of that sentence is measured (the copy succeeded with the space the
// removal gave back) and not assumed.

import XCTest
@testable import DenPodCompanion

final class EndToEndSyncTests: XCTestCase {

    private var sandbox: URL!
    private var volume: URL!
    private var library: URL!

    override func setUpWithError() throws {
        try super.setUpWithError()
        sandbox = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-sync-e2e-\(UUID().uuidString)",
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

    @discardableResult
    private func write(_ bytes: Data, to path: String) throws -> URL {
        let url = volume.appendingPathComponent(path)
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                withIntermediateDirectories: true)
        try bytes.write(to: url)
        return url
    }

    private func stage(_ bytes: Data, named name: String) throws -> (Track, SyncUpload) {
        let file = library.appendingPathComponent(name)
        try bytes.write(to: file)
        let hash = try ContentHash.of(fileAt: file)
        let track = Track(contentHash: hash, path: "Music/\(name)", bytes: UInt64(bytes.count),
                          format: .flac, sampleRate: 44_100, bitDepth: 16)
        return (track, SyncUpload(file: file, hash: hash))
    }

    private func inventory() throws -> [String: ContentHash] {
        let root = volume.standardizedFileURL.resolvingSymlinksInPath()
        guard let walker = FileManager.default.enumerator(
            at: root, includingPropertiesForKeys: [.isRegularFileKey]) else { return [:] }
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

    // MARK: - removals first

    func testRemovalsRunBeforeTransfersSoThePlanFits() throws {
        // The device holds 400 old bytes and has 100 free.
        let oldURL = try write(Data(repeating: 0x11, count: 400),
                               to: "Music/Old.flac")
        let oldHash = try ContentHash.of(fileAt: oldURL)

        // The library no longer has the old track and adds a new 400-byte one.
        let (track, upload) = try stage(Data(repeating: 0x22, count: 400),
                                       named: "New.flac")

        let device = DeviceSnapshot(
            entries: [DeviceEntry(sourceHash: oldHash, path: "Music/Old.flac",
                                  bytes: 400)],
            freeBytes: 100)
        let plan = SyncPlanner.plan(library: [track], device: device)

        XCTAssertEqual(plan.items.map(\.action), [.remove, .copy])
        XCTAssertEqual(plan.freedBytes, 400)
        XCTAssertEqual(plan.fit, .fits(spareBytes: 100),
                       "the plan fits only because the removal is counted")

        // The same transfer without the removal's bytes does not fit: the
        // arithmetic is not generous, it is the removal that makes it true.
        let withoutRemoval = SyncPlan(items: plan.items.filter(\.transfers),
                                      requiredBytes: plan.requiredBytes,
                                      freedBytes: 0,
                                      unknownSizes: 0,
                                      freeBytes: 100)
        XCTAssertEqual(withoutRemoval.fit, .exceeds(bytes: 300))

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            track.contentHash: upload,
        ])).execute(plan)

        XCTAssertTrue(report.isComplete)
        XCTAssertEqual(report.entries.map(\.result),
                       [.removed(bytes: 400), .copied(bytes: 400)])
        XCTAssertEqual(try inventory(), ["Music/New.flac": track.contentHash])
    }

    /// A replacement at one path is only possible in this order: the removal
    /// vacates the name the copy then writes. Reversed, the copy would be
    /// truncated by the removal's own verification.
    func testARemovalVacatesThePathATransferNeeds() throws {
        let oldURL = try write(Data("old".utf8), to: "Music/Song.flac")
        let oldHash = try ContentHash.of(fileAt: oldURL)

        let (track, upload) = try stage(Data("newer".utf8), named: "Song.flac")
        let device = DeviceSnapshot(
            entries: [DeviceEntry(sourceHash: oldHash, path: "Music/Song.flac",
                                  bytes: 3)],
            freeBytes: 100)
        let plan = SyncPlanner.plan(library: [track], device: device)
        XCTAssertEqual(plan.items.map(\.action), [.remove, .copy])
        XCTAssertEqual(plan.items.map(\.path), ["Music/Song.flac", "Music/Song.flac"])

        let report = SyncExecutor(volume: volume, uploads: PreparedUploads([
            track.contentHash: upload,
        ])).execute(plan)

        XCTAssertTrue(report.isComplete)
        XCTAssertEqual(report.entries.map(\.result),
                       [.removed(bytes: 3), .copied(bytes: 5)])
        XCTAssertEqual(try inventory(), ["Music/Song.flac": track.contentHash])
    }

    // MARK: - 32 kHz is native, not transcoded

    /// §11.5: 32 kHz plays natively, so a 32 kHz file is planned as `.copy`
    /// and written byte for byte from the Mac's file. The producer answers
    /// `.absent` for the copy line, and the composed seam never asks it for a
    /// transcode.
    func testThirtyTwoKilolhertzTrackCopiesWithoutTranscoding() throws {
        let bytes = Data(repeating: 0x32, count: 320)
        let source = library.appendingPathComponent("ThirtyTwo.flac")
        try bytes.write(to: source)
        let hash = try ContentHash.of(fileAt: source)
        let track = Track(contentHash: hash, path: "Music/ThirtyTwo.flac",
                          bytes: UInt64(bytes.count), format: .flac,
                          sampleRate: 32_000, bitDepth: 16)
        let plan = SyncPlanner.plan(
            library: [track],
            device: DeviceSnapshot(entries: [], freeBytes: 1_000))

        XCTAssertEqual(plan.items.map(\.action), [.copy])
        XCTAssertEqual(plan.items.map(\.path), ["Music/ThirtyTwo.flac"])

        let workspace = sandbox.appendingPathComponent("transcode-workspace",
                                                       isDirectory: true)
        let transcoder = SyncTranscoder(
            workspace: workspace,
            library: [track.contentHash: TranscodeSource(file: source,
                                                         track: track)])
        let copyItem = plan.items[0]
        XCTAssertEqual(transcoder.preparation(for: copyItem), .absent,
                       "a 32 kHz copy is the app's file, not a transcode line")

        let uploads = ComposedUploads(
            copies: PreparedUploads([
                track.contentHash: SyncUpload(file: source, hash: hash),
            ]),
            rewrites: transcoder)
        let report = SyncExecutor(volume: volume, uploads: uploads).execute(plan)

        XCTAssertTrue(report.isComplete)
        XCTAssertEqual(report.entries.map(\.result),
                       [.copied(bytes: UInt64(bytes.count))])
        XCTAssertEqual(try inventory(), ["Music/ThirtyTwo.flac": track.contentHash])
    }
}
