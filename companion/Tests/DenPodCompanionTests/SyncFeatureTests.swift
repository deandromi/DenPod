// DenPod companion — selective device removal, cancellation, and bounded
// concurrent preparation.
//
// These cases pin the feature seams added without changing §7.7's arithmetic:
//   * selective removal deletes only the chosen device entries (and their
//     matching `.lrc` sidecars), folding paths the way §9.4's volume does;
//   * the queue and executor stop cleanly on cancellation, leaving no partial or
//     temporary file and never turning a cancelled line into a file failure;
//   * the transcoder prepares distinct lines concurrently and terminates a
//     running engine and cleans its temporary directory when cancelled.

import XCTest
@testable import DenPodCompanion

final class SyncFeatureTests: XCTestCase {

    private var sandbox: URL!
    private var volume: URL!
    private var library: URL!

    override func setUpWithError() throws {
        try super.setUpWithError()
        sandbox = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-sync-feature-\(UUID().uuidString)",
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

    // MARK: - helpers

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func track(_ value: Int, path: String, bytes: UInt64 = 1_000,
                       format: AudioFormat = .flac, rate: UInt32 = 44_100,
                       depth: UInt16 = 16) -> Track
    {
        Track(contentHash: hash(value), path: path, bytes: bytes, format: format,
              sampleRate: rate, bitDepth: depth)
    }

    private func entry(_ value: Int, path: String, bytes: UInt64 = 1_000)
        -> DeviceEntry
    {
        DeviceEntry(sourceHash: hash(value), path: path, bytes: bytes)
    }

    private func emptyDevice(free: UInt64 = 1_000_000_000) -> DeviceSnapshot {
        DeviceSnapshot(entries: [], freeBytes: free)
    }

    private func addTrack(_ name: String, bytes: Data, devicePath: String,
                          format: AudioFormat = .flac, rate: UInt32 = 44_100,
                          depth: UInt16 = 16)
        throws -> (track: Track, upload: SyncUpload)
    {
        let file = library.appendingPathComponent(name)
        try FileManager.default.createDirectory(
            at: file.deletingLastPathComponent(),
            withIntermediateDirectories: true)
        try bytes.write(to: file)
        let contentHash = try ContentHash.of(fileAt: file)
        let track = Track(contentHash: contentHash, path: devicePath,
                          bytes: UInt64(bytes.count), format: format,
                          sampleRate: rate, bitDepth: depth)
        return (track, SyncUpload(file: file, hash: contentHash))
    }

    private func write(_ bytes: Data, to path: String) throws -> URL {
        let url = volume.appendingPathComponent(path)
        try FileManager.default.createDirectory(
            at: url.deletingLastPathComponent(),
            withIntermediateDirectories: true)
        try bytes.write(to: url)
        return url
    }

    private func bytes(at path: String) throws -> Data {
        try Data(contentsOf: volume.appendingPathComponent(path))
    }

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

    private func temporaryFiles() -> [String] {
        let root = volume.standardizedFileURL.resolvingSymlinksInPath()
        guard let walker = FileManager.default.enumerator(
            at: root, includingPropertiesForKeys: [.isRegularFileKey])
        else { return [] }
        var matches: [String] = []
        for case let url as URL in walker {
            if url.lastPathComponent.hasPrefix(".denpod-tmp-") {
                matches.append(url.path)
            }
        }
        return matches
    }

    private func plan(_ values: [Int]) -> SyncPlan {
        SyncPlan(items: values.map {
            PlanItem(action: .copy, sourceHash: hash($0),
                     path: "Music/\($0).flac", bytes: 100)
        }, requiredBytes: 0, freedBytes: 0, unknownSizes: 0, freeBytes: 0)
    }

    // MARK: - selective device removal

    func testSelectiveRemovalInAdditiveModeRemovesOnlyChosenDeviceTrack() {
        let library = [track(9, path: "Music/new.flac", bytes: 400)]
        let device = DeviceSnapshot(
            entries: [
                entry(1, path: "Music/A.flac", bytes: 1_000),
                entry(2, path: "Music/B.flac", bytes: 2_000),
                entry(3, path: "Music/C.flac", bytes: 3_000),
            ],
            freeBytes: 500)

        let plan = SyncPlanner.plan(
            library: library, device: device,
            removeUnlistedDeviceEntries: false,
            removeDevicePaths: ["Music/B.flac"])

        XCTAssertEqual(plan.items.map(\.action), [.remove, .copy])
        XCTAssertEqual(plan.items.map(\.path),
                       ["Music/B.flac", "Music/new.flac"])
        XCTAssertEqual(plan.items[0].sourceHash, hash(2))
        XCTAssertEqual(plan.freedBytes, 2_000)
        XCTAssertEqual(plan.requiredBytes, 400)
        XCTAssertEqual(plan.fit, .fits(spareBytes: 2_100))
        XCTAssertTrue(plan.refusals.isEmpty)

        // Default behaviour is unchanged: additive mode without a selection
        // removes nothing, and mirror mode still removes everything unlisted.
        let additive = SyncPlanner.plan(
            library: library, device: device,
            removeUnlistedDeviceEntries: false)
        XCTAssertEqual(additive.items.map(\.path), ["Music/new.flac"])
        XCTAssertEqual(additive.freedBytes, 0)

        let mirror = SyncPlanner.plan(library: library, device: device)
        XCTAssertEqual(Set(mirror.items.map(\.path)),
                       ["Music/A.flac", "Music/B.flac", "Music/C.flac",
                        "Music/new.flac"])
    }

    func testSelectiveRemovalMatchesCaseAndNFDPaths() {
        let device = DeviceSnapshot(
            entries: [
                entry(1, path: "Music/Café.flac"),
                entry(2, path: "Music/Éclair.flac"),
                entry(3, path: "Music/Other.flac"),
            ],
            freeBytes: 0)

        XCTAssertEqual(
            SyncPlanner.foldedDevicePath("Music/Café.flac"),
            SyncPlanner.foldedDevicePath("music/Cafe\u{301}.FLAC"))
        XCTAssertEqual(
            SyncPlanner.foldedDevicePath("Music/Éclair.flac"),
            SyncPlanner.foldedDevicePath("MUSIC/e\u{301}clair.flac"))

        let plan = SyncPlanner.plan(
            library: [], device: device,
            removeUnlistedDeviceEntries: false,
            removeDevicePaths: [
                "music/Cafe\u{301}.FLAC",
                "MUSIC/e\u{301}clair.flac",
            ])

        XCTAssertEqual(Set(plan.items.map(\.path)),
                       ["Music/Café.flac", "Music/Éclair.flac"])
        XCTAssertTrue(plan.items.allSatisfy { $0.action == .remove })
        XCTAssertEqual(plan.freedBytes, 2_000)
        XCTAssertFalse(plan.items.contains { $0.path == "Music/Other.flac" })
    }

    func testSelectiveRemovalIncludesMatchingLyricsSidecarAndOnlyThatOne() {
        let lyricsA = LyricsDeviceEntry(sourceHash: hash(10),
                                        path: "Music/A.lrc", bytes: 100)
        let lyricsB = LyricsDeviceEntry(sourceHash: hash(11),
                                        path: "Music/b.LRC", bytes: 50)
        let device = DeviceSnapshot(
            entries: [
                entry(1, path: "Music/A.flac", bytes: 1_000),
                entry(2, path: "Music/B.flac", bytes: 2_000),
            ],
            freeBytes: 0,
            lyricsEntries: [lyricsA, lyricsB])

        let byPath = SyncPlanner.plan(
            library: [], device: device,
            removeUnlistedDeviceEntries: false,
            removeDevicePaths: ["music/b.FLAC"])
        XCTAssertEqual(byPath.items.map(\.path),
                       ["Music/B.flac", "Music/b.LRC"])
        XCTAssertEqual(byPath.items.map(\.action), [.remove, .remove])
        XCTAssertEqual(byPath.items.map(\.sourceHash), [hash(2), hash(11)])
        XCTAssertEqual(byPath.freedBytes, 2_050)

        let byHash = SyncPlanner.plan(
            library: [], device: device,
            removeUnlistedDeviceEntries: false,
            removeDeviceHashes: [hash(1)])
        XCTAssertEqual(byHash.items.map(\.path),
                       ["Music/A.flac", "Music/A.lrc"])
        XCTAssertEqual(byHash.items.map(\.action), [.remove, .remove])
        XCTAssertEqual(byHash.freedBytes, 1_100)
    }

    func testSelectiveRemovalDoesNotDuplicateSidecarRemovalInMirrorMode() {
        let device = DeviceSnapshot(
            entries: [entry(2, path: "Music/B.flac", bytes: 2_000)],
            freeBytes: 0,
            lyricsEntries: [
                LyricsDeviceEntry(sourceHash: hash(11),
                                  path: "Music/B.lrc", bytes: 50),
            ])

        let plan = SyncPlanner.plan(
            library: [], device: device,
            removeDevicePaths: ["Music/B.flac"])

        XCTAssertEqual(plan.items.map(\.path),
                       ["Music/B.flac", "Music/B.lrc"])
        XCTAssertEqual(plan.items.map(\.action), [.remove, .remove])
        XCTAssertEqual(plan.freedBytes, 2_050,
                       "overlapping mirror and selective removal counts bytes once")
    }

    func testSelectiveHashRemovalRemovesDuplicateEntriesOnce() {
        let device = DeviceSnapshot(
            entries: [
                entry(1, path: "Music/A1.flac", bytes: 1_000),
                entry(1, path: "Music/A2.flac", bytes: 1_200),
                entry(2, path: "Music/B.flac", bytes: 700),
            ],
            freeBytes: 0)

        let selected = SyncPlanner.plan(
            library: [], device: device,
            removeUnlistedDeviceEntries: false,
            removeDeviceHashes: [hash(1)])
        XCTAssertEqual(selected.items.map(\.path),
                       ["Music/A1.flac", "Music/A2.flac"])
        XCTAssertEqual(selected.items.map(\.action), [.remove, .remove])
        XCTAssertEqual(selected.freedBytes, 2_200)
        XCTAssertEqual(selected.items.filter { $0.path == "Music/A1.flac" }.count, 1)
        XCTAssertEqual(selected.items.filter { $0.path == "Music/A2.flac" }.count, 1)
        XCTAssertFalse(selected.items.contains { $0.path == "Music/B.flac" })

        // Additive mode's existing duplicate rule is unchanged: the second
        // entry claiming one source is still removed as an interrupted-sync
        // leftover, while the first stays.
        let additiveDefault = SyncPlanner.plan(
            library: [], device: device,
            removeUnlistedDeviceEntries: false)
        XCTAssertEqual(additiveDefault.items.map(\.path), ["Music/A2.flac"])
        XCTAssertEqual(additiveDefault.freedBytes, 1_200)
    }

    func testSelectiveRemovalDoesNotRewriteSameLibraryTrackButReplacesDifferentContent() {
        let same = track(1, path: "Music/Same.flac", bytes: 500)
        let deviceSame = DeviceSnapshot(
            entries: [entry(1, path: "Music/Same.flac", bytes: 500)],
            freeBytes: 10)

        let skip = SyncPlanner.plan(
            library: [same], device: deviceSame,
            removeUnlistedDeviceEntries: false,
            removeDevicePaths: ["Music/Same.flac"])
        XCTAssertEqual(skip.items.map(\.action), [.remove])
        XCTAssertEqual(skip.items.map(\.path), ["Music/Same.flac"])
        XCTAssertEqual(skip.requiredBytes, 0)
        XCTAssertEqual(skip.freedBytes, 500)
        XCTAssertEqual(skip.fit, .fits(spareBytes: 510))

        let replacement = track(2, path: "Music/Same.flac", bytes: 600)
        let replace = SyncPlanner.plan(
            library: [replacement], device: deviceSame,
            removeUnlistedDeviceEntries: false,
            removeDevicePaths: ["music/same.FLAC"])
        XCTAssertEqual(replace.items.map(\.action), [.remove, .copy])
        XCTAssertEqual(replace.items.map(\.path),
                       ["Music/Same.flac", "Music/Same.flac"])
        XCTAssertEqual(replace.freedBytes, 500)
        XCTAssertEqual(replace.requiredBytes, 600)

        let moved = track(1, path: "Music/NewName.flac", bytes: 500)
        let hashSkip = SyncPlanner.plan(
            library: [moved], device: deviceSame,
            removeUnlistedDeviceEntries: false,
            removeDeviceHashes: [hash(1)])
        XCTAssertEqual(hashSkip.items.map(\.action), [.remove])
        XCTAssertEqual(hashSkip.items.map(\.path), ["Music/Same.flac"])

        // A hash that is not actually on the device cannot suppress a library
        // copy: selection targets existing device tracks only.
        let absent = SyncPlanner.plan(
            library: [same], device: emptyDevice(),
            removeUnlistedDeviceEntries: false,
            removeDeviceHashes: [hash(1)])
        XCTAssertEqual(absent.items.map(\.action), [.copy])
        XCTAssertEqual(absent.items.map(\.path), ["Music/Same.flac"])
    }

    // MARK: - queue cancellation

    func testQueueCancelBeforeStartStopsCleanly() {
        var queue = SyncQueue(plan: plan([1, 2, 3]))
        queue.cancel()

        XCTAssertTrue(queue.wasCancelled)
        XCTAssertTrue(queue.isCancelled)
        XCTAssertTrue(queue.isFinished)
        XCTAssertEqual(queue.outstanding, 0)
        XCTAssertNil(queue.next())
        queue.complete(.failed)
        queue.complete(.succeeded)
        XCTAssertTrue(queue.failures.isEmpty)
        XCTAssertEqual(queue.completed, 0)
        XCTAssertEqual(queue.attempted, 0)
    }

    func testQueueCancelMidFlightIgnoresLateCompletionAndKeepsReport() {
        var queue = SyncQueue(plan: plan([1, 2, 3]))

        XCTAssertEqual(queue.next()?.path, "Music/1.flac")
        queue.complete(.succeeded)
        XCTAssertEqual(queue.next()?.path, "Music/2.flac")
        queue.cancel()
        XCTAssertTrue(queue.wasCancelled)
        XCTAssertTrue(queue.isFinished)
        XCTAssertEqual(queue.outstanding, 0)
        XCTAssertNil(queue.next())

        // Late callbacks from the abandoned transfer neither complete nor fail
        // it nor schedule its retry.
        queue.complete(.failed)
        queue.complete(.succeeded)
        XCTAssertEqual(queue.completed, 1)
        XCTAssertEqual(queue.attempted, 2)
        XCTAssertTrue(queue.failures.isEmpty)

        queue.cancel()
        XCTAssertTrue(queue.isFinished)
    }

    // MARK: - executor cancellation and hash verification

    private struct RefusingUploads: SyncUploadSource {
        let reason: String

        func preparation(for item: PlanItem) -> SyncPreparation {
            .refused(reason)
        }
    }

    func testExecutorCancelledBeforeStartWritesNothing() throws {
        let a = try addTrack("a.flac", bytes: Data("alpha".utf8),
                             devicePath: "Music/a.flac")
        let b = try addTrack("b.flac", bytes: Data("bravo".utf8),
                             devicePath: "Music/b.flac")
        let refusal = PlanRefusal.caseOnlyRename(heldPath: "Music/A.flac",
                                                 path: "Music/a.flac")
        let plannerPlan = SyncPlanner.plan(library: [a.track],
                                           device: emptyDevice())
        let planWithRefusal = SyncPlan(
            items: plannerPlan.items + [
                PlanItem(action: .copy, sourceHash: b.track.contentHash,
                         path: "Music/b.flac", bytes: b.track.bytes),
            ],
            requiredBytes: plannerPlan.requiredBytes + b.track.bytes,
            freedBytes: 0, unknownSizes: 0, freeBytes: 1_000_000,
            refusals: [refusal])
        let executor = SyncExecutor(
            volume: volume,
            uploads: PreparedUploads([
                a.track.contentHash: a.upload,
                b.track.contentHash: b.upload,
            ]),
            isCancelled: { true })

        let report = executor.execute(planWithRefusal)

        XCTAssertTrue(report.cancelled)
        XCTAssertTrue(report.wasCancelled)
        XCTAssertFalse(report.isComplete)
        XCTAssertNil(report.refusal)
        XCTAssertTrue(report.entries.isEmpty)
        XCTAssertTrue(report.failures.isEmpty)
        XCTAssertEqual(report.planRefusals, [refusal])
        XCTAssertTrue(try inventory().isEmpty)

        XCTAssertEqual(executor.execute(planWithRefusal.items[0]),
                       .failed(.cancelled))
        XCTAssertTrue(try inventory().isEmpty)
    }

    func testExecutorCancelledDuringCopyRemovesPartialTemporaryAndKeepsOldDestination() throws {
        let old = Data("previous contents".utf8)
        _ = try write(old, to: "Music/Song.flac")
        let newBytes = Data(repeating: 0x5A, count: 600_000)
        let staged = try addTrack("song.flac", bytes: newBytes,
                                  devicePath: "Music/Song.flac")
        let plan = SyncPlanner.plan(library: [staged.track],
                                    device: emptyDevice())

        // Flip cancellation as soon as the hidden temporary has bytes in it,
        // so the stop lands in the middle of the copy, not before it starts.
        let musicPath = volume.appendingPathComponent("Music").path
        let predicate: @Sendable () -> Bool = {
            let fm = FileManager.default
            guard let names = try? fm.contentsOfDirectory(atPath: musicPath)
            else { return false }
            for name in names where name.hasPrefix(".denpod-tmp-") {
                let path = musicPath + "/" + name
                if let attributes = try? fm.attributesOfItem(atPath: path),
                   let size = (attributes[.size] as? NSNumber)?.intValue,
                   size > 0 {
                    return true
                }
            }
            return false
        }
        let executor = SyncExecutor(
            volume: volume,
            uploads: PreparedUploads([staged.track.contentHash: staged.upload]),
            isCancelled: predicate)

        let report = executor.execute(plan)

        XCTAssertTrue(report.cancelled)
        XCTAssertFalse(report.isComplete)
        XCTAssertTrue(report.entries.isEmpty,
                      "a cancelled line is not a completed or failed entry")
        XCTAssertTrue(report.failures.isEmpty)
        XCTAssertEqual(try bytes(at: "Music/Song.flac"), old,
                       "the old destination survives a cancelled replace")
        XCTAssertTrue(temporaryFiles().isEmpty,
                      "no temporary is left behind: \(temporaryFiles())")
        XCTAssertEqual(try inventory(),
                       ["Music/Song.flac": ContentHash.of(data: old)])

        XCTAssertEqual(executor.execute(plan.items[0]), .failed(.cancelled))
        XCTAssertEqual(try bytes(at: "Music/Song.flac"), old)
        XCTAssertTrue(temporaryFiles().isEmpty)
    }

    func testExecutorStillVerifiesHashesAndKeepsExistingDestination() throws {
        let old = Data("kept old".utf8)
        _ = try write(old, to: "Music/Song.flac")
        let staged = try addTrack("song.flac", bytes: Data("new expected".utf8),
                                  devicePath: "Music/Song.flac")
        let plan = SyncPlanner.plan(library: [staged.track],
                                    device: emptyDevice())
        try Data("tampered upload".utf8).write(to: staged.upload.file)
        let actual = try ContentHash.of(fileAt: staged.upload.file)

        let report = SyncExecutor(
            volume: volume,
            uploads: PreparedUploads([
                staged.track.contentHash: staged.upload,
            ])).execute(plan)

        XCTAssertFalse(report.cancelled)
        XCTAssertEqual(report.entries.map(\.result), [
            .failed(.hashMismatch(expected: staged.track.contentHash,
                                  actual: actual)),
        ])
        XCTAssertEqual(report.failures.count, 1)
        XCTAssertFalse(report.isComplete)
        XCTAssertEqual(try bytes(at: "Music/Song.flac"), old)
        XCTAssertTrue(temporaryFiles().isEmpty)
        XCTAssertEqual(try inventory(),
                       ["Music/Song.flac": ContentHash.of(data: old)])
    }

    func testExecutorTreatsTranscoderCancellationAsCancelledNotFailure() throws {
        let opus = Track(contentHash: hash(1), path: "Music/tone.m4a",
                         bytes: 10, format: .opus, sampleRate: 48_000,
                         bitDepth: 16)
        let plan = SyncPlanner.plan(
            library: [opus], device: emptyDevice(),
            transformedBytes: [opus.contentHash: 10])
        XCTAssertEqual(plan.items.map(\.action), [.convert])

        let report = SyncExecutor(
            volume: volume,
            uploads: RefusingUploads(reason: TranscodeError.cancelledReason))
            .execute(plan)

        XCTAssertTrue(report.cancelled)
        XCTAssertTrue(report.entries.isEmpty)
        XCTAssertTrue(report.failures.isEmpty)
        XCTAssertTrue(try inventory().isEmpty)
    }

    // MARK: - transcoder: concurrent preparation and cancellation

    @discardableResult
    private func runTool(_ tool: String, _ arguments: [String]) throws -> String {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: tool)
        process.arguments = arguments
        let output = Pipe()
        let errors = Pipe()
        process.standardOutput = output
        process.standardError = errors
        try process.run()
        let outputData = output.fileHandleForReading.readDataToEndOfFile()
        let errorData = errors.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        guard process.terminationStatus == 0 else {
            throw NSError(
                domain: "SyncFeatureTests", code: Int(process.terminationStatus),
                userInfo: [NSLocalizedDescriptionKey:
                            String(decoding: errorData, as: UTF8.self)])
        }
        return String(decoding: outputData, as: UTF8.self)
    }

    private func makeOpus(named name: String, frequency: Int) throws -> URL {
        let url = library.appendingPathComponent(name)
        try runTool("/usr/bin/env", [
            "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
            "-f", "lavfi",
            "-i", "sine=frequency=\(frequency):duration=0.25:sample_rate=48000",
            "-ac", "2", "-c:a", "libopus", "-b:a", "64k", url.path,
        ])
        return url
    }

    private func trackFor(file: URL, devicePath: String, format: AudioFormat,
                          rate: UInt32, depth: UInt16) throws -> Track
    {
        let attributes = try FileManager.default.attributesOfItem(
            atPath: file.path)
        let bytes = (attributes[.size] as? NSNumber)?.uint64Value ?? 0
        return Track(contentHash: try ContentHash.of(fileAt: file),
                     path: devicePath, bytes: bytes, format: format,
                     sampleRate: rate, bitDepth: depth)
    }

    private func writeSlowScript(marker: URL) throws -> URL {
        let script = sandbox.appendingPathComponent(
            "slow-afconvert-\(UUID().uuidString).sh")
        let body = """
        #!/bin/sh
        last=""
        for arg in "$@"; do last="$arg"; done
        printf 'started' > '\(marker.path)'
        printf 'partial' > "$last"
        exec /bin/sleep 30
        """
        try Data(body.utf8).write(to: script)
        try FileManager.default.setAttributes(
            [.posixPermissions: 0o755], ofItemAtPath: script.path)
        return script
    }

    func testConcurrentPrepareProducesDistinctVerifiedOutputs() async throws {
        let opusA = try makeOpus(named: "a.opus", frequency: 440)
        let opusB = try makeOpus(named: "b.opus", frequency: 880)
        let trackA = try trackFor(file: opusA, devicePath: "Music/a.m4a",
                                  format: .opus, rate: 48_000, depth: 16)
        let trackB = try trackFor(file: opusB, devicePath: "Music/b.m4a",
                                  format: .opus, rate: 48_000, depth: 16)
        let trackACopy = Track(contentHash: trackA.contentHash,
                               path: "Music/a-copy.m4a", bytes: trackA.bytes,
                               format: trackA.format,
                               sampleRate: trackA.sampleRate,
                               bitDepth: trackA.bitDepth)
        let plan = SyncPlanner.plan(
            library: [trackA, trackB, trackACopy],
            device: emptyDevice())
        XCTAssertEqual(plan.items.map(\.action), [.convert, .convert, .convert])

        let workspace = sandbox.appendingPathComponent("concurrent-artefacts",
                                                       isDirectory: true)
        let producer = SyncTranscoder(
            workspace: workspace,
            library: [
                trackA.contentHash: TranscodeSource(
                    file: opusA, format: .opus, sampleRate: 48_000,
                    bitDepth: 16),
                trackB.contentHash: TranscodeSource(
                    file: opusB, format: .opus, sampleRate: 48_000,
                    bitDepth: 16),
            ])

        let prepared = await withTaskGroup(
            of: (Int, SyncPreparation).self,
            returning: [(Int, SyncPreparation)].self)
        { group in
            for (index, item) in plan.items.enumerated() {
                group.addTask { (index, await producer.prepare(item)) }
            }
            var results: [(Int, SyncPreparation)] = []
            for await result in group { results.append(result) }
            return results
        }.sorted { $0.0 < $1.0 }

        XCTAssertEqual(prepared.count, 3)
        var files: [URL] = []
        for (index, preparation) in prepared {
            guard case let .prepared(upload) = preparation else {
                XCTFail("line \(index) was not prepared: \(preparation)")
                continue
            }
            XCTAssertTrue(FileManager.default.fileExists(atPath: upload.file.path),
                          "line \(index) artefact exists")
            XCTAssertEqual(upload.hash, try ContentHash.of(fileAt: upload.file),
                           "line \(index) hash matches its bytes")
            files.append(upload.file)
        }
        XCTAssertEqual(files.count, 3)
        XCTAssertEqual(Set(files).count, 3,
                       "each line has its own artefact URL")
        XCTAssertEqual(Set(files.map { $0.deletingLastPathComponent().path })
                           .count, 3,
                       "each concurrent line has its own temporary directory")
        XCTAssertEqual(
            try FileManager.default.contentsOfDirectory(atPath: workspace.path)
                .count, 3)

        producer.discard()
        XCTAssertTrue(
            try FileManager.default.contentsOfDirectory(atPath: workspace.path)
                .isEmpty)
    }

    func testPrepareCancelledBeforeOrAtStartReturnsCancellationWithoutArtefacts() async throws {
        let source = try makeOpus(named: "cancel.opus", frequency: 440)
        let sourceTrack = try trackFor(file: source,
                                       devicePath: "Music/cancel.m4a",
                                       format: .opus, rate: 48_000, depth: 16)
        let plan = SyncPlanner.plan(library: [sourceTrack],
                                    device: emptyDevice())
        let workspace = sandbox.appendingPathComponent("cancel-artefacts",
                                                       isDirectory: true)
        let marker = sandbox.appendingPathComponent("cancel-started")
        let script = try writeSlowScript(marker: marker)
        let producer = SyncTranscoder(
            workspace: workspace,
            library: [
                sourceTrack.contentHash: TranscodeSource(
                    file: source, format: .opus, sampleRate: 48_000,
                    bitDepth: 16),
            ],
            afconvert: script.path)

        let item = plan.items[0]
        let task = Task { await producer.prepare(item) }
        task.cancel()
        let preparation = await task.value

        XCTAssertEqual(preparation,
                       .refused(TranscodeError.cancelledReason))
        let contents = (try? FileManager.default.contentsOfDirectory(
            atPath: workspace.path)) ?? []
        XCTAssertTrue(contents.isEmpty,
                      "cancelled preparation left \(contents)")

        let alwaysCancelled = SyncTranscoder(
            workspace: workspace,
            library: [
                sourceTrack.contentHash: TranscodeSource(
                    file: source, format: .opus, sampleRate: 48_000,
                    bitDepth: 16),
            ],
            afconvert: script.path,
            isCancelled: { true })
        XCTAssertEqual(alwaysCancelled.preparation(for: item),
                       .refused(TranscodeError.cancelledReason))
        XCTAssertEqual((try? FileManager.default.contentsOfDirectory(
            atPath: workspace.path)) ?? [], [])
    }

    func testTranscodeCancellationTerminatesProcessAndCleansTemporaryDirectory() async throws {
        let sourceBytes = Data("opaque source bytes".utf8)
        let source = library.appendingPathComponent("slow.opus")
        try sourceBytes.write(to: source)
        let sourceHash = try ContentHash.of(fileAt: source)
        let transcodeSource = TranscodeSource(
            file: source, format: .opus, sampleRate: 48_000, bitDepth: 16)
        let item = PlanItem(action: .convert, sourceHash: sourceHash,
                            path: "Music/slow.m4a", bytes: nil)
        let workspace = sandbox.appendingPathComponent("slow-artefacts",
                                                       isDirectory: true)
        let marker = sandbox.appendingPathComponent("slow-started")
        let script = try writeSlowScript(marker: marker)
        let producer = SyncTranscoder(
            workspace: workspace,
            library: [sourceHash: transcodeSource],
            afconvert: script.path)

        let task = Task {
            try await producer.transcodeAsync(item, from: transcodeSource)
        }
        let deadline = Date().addingTimeInterval(5)
        while !FileManager.default.fileExists(atPath: marker.path)
                && Date() < deadline {
            try await Task.sleep(for: .milliseconds(10))
        }
        XCTAssertTrue(FileManager.default.fileExists(atPath: marker.path),
                      "fake afconvert did not start")
        task.cancel()
        do {
            _ = try await task.value
            XCTFail("cancelled transcode must not return an upload")
        } catch let error as TranscodeError {
            XCTAssertTrue(error.isCancellation,
                          "expected cancellation, got \(error.reason)")
        } catch {
            XCTFail("expected TranscodeError.cancelled, got \(error)")
        }

        let contents = (try? FileManager.default.contentsOfDirectory(
            atPath: workspace.path)) ?? []
        XCTAssertTrue(contents.isEmpty,
                      "cancelled transcode left temporary files: \(contents)")

        // Synchronous predicate cancellation is clean too, and a pre-cancelled
        // transcode never spawns the engine.
        let alwaysCancelled = SyncTranscoder(
            workspace: workspace, library: [sourceHash: transcodeSource],
            afconvert: script.path, isCancelled: { true })
        XCTAssertEqual(alwaysCancelled.preparation(for: item),
                       .refused(TranscodeError.cancelledReason))
        do {
            _ = try alwaysCancelled.transcode(item, from: transcodeSource)
            XCTFail("cancelled transcode must throw")
        } catch let error as TranscodeError {
            XCTAssertTrue(error.isCancellation)
        } catch {
            XCTFail("expected TranscodeError.cancelled, got \(error)")
        }
        XCTAssertEqual((try? FileManager.default.contentsOfDirectory(
            atPath: workspace.path)) ?? [], [])
    }
}
