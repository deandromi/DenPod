// DenPod companion tests — §7.6, §7.7, §7.8 and §9.4 through the whole stack.
//
// Every case here goes through the app's own `CompanionStore` (or the view's
// static verification), not a re-implementation of it: the store computes the
// plan with `SyncPlanner`, runs it through `SyncQueue` and `SyncExecutor`, and
// then reads the volume again. The fixture is a real temporary directory that
// stands in for the music volume and a real temporary library, so a passing case
// is evidence about bytes on a disk and not about a mock.
//
// What each group holds the code to:
//
//   * §7.6 — everything staged is counted across the kinds, and **nothing** is
//     written to the volume until the one press.
//   * §7.7 — a rename moves rather than re-copies; a case-only rename is refused
//     by the planner (§9.4's volume folds case); a plan that does not fit is
//     refused before a file is touched; the blanket AAC switch is a planner
//     input; a twice-failed file is listed and the library still syncs; and an
//     interrupted sync resumes without repeating what finished.
//   * §7.8 — the startup check decides all three flows, plus none and a refusal,
//     from a release the suite supplies; the firmware `.part` verifier refuses
//     every shape of a bad part.

import CryptoKit
import Foundation
import XCTest
@testable import DenPodCompanion
@testable import DenPodApp

@MainActor
final class EndToEndSyncAndUpdateTests: XCTestCase {

    // XCTest runs the cases in one process, one at a time, and calls setUp and
    // tearDown on the same thread as the case. The class is main-actor for the
    // store, while XCTest's setUp hooks are not isolated, so these three are
    // declared nonisolated-unsafe: the isolation is real, just not expressible
    // through an override XCTest owns.
    nonisolated(unsafe) private var sandbox: URL!
    nonisolated(unsafe) private var deviceURL: URL!
    nonisolated(unsafe) private var libraryURL: URL!

    override func setUpWithError() throws {
        try super.setUpWithError()
        sandbox = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-e2e-\(UUID().uuidString)", isDirectory: true)
        deviceURL = sandbox.appendingPathComponent("device", isDirectory: true)
        libraryURL = sandbox.appendingPathComponent("library", isDirectory: true)
        try FileManager.default.createDirectory(at: deviceURL,
                                                withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: libraryURL,
                                                withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let sandbox { try? FileManager.default.removeItem(at: sandbox) }
        try super.tearDownWithError()
    }

    // MARK: - fixtures

    private func version(_ major: UInt16 = 0, _ minor: UInt16 = 1,
                         _ patch: UInt16 = 0) -> DenPodVersion {
        DenPodVersion(major: major, minor: minor, patch: patch)
    }

    private func device(freeBytes: UInt64 = 1_000_000_000,
                        firmware: DenPodVersion? = nil,
                        bootloader: DenPodVersion? = nil,
                        boardID: UInt32 = 1) -> ConnectedDevice {
        ConnectedDevice(id: "mock-disk",
                        name: "DenPod Classic",
                        mountURL: deviceURL,
                        bsdDisk: "disk99",
                        totalBytes: 2_000_000_000,
                        freeBytes: freeBytes,
                        version: firmware ?? version(),
                        bootloaderVersion: bootloader ?? version(),
                        boardID: boardID,
                        failureCode: nil)
    }

    private func makeStore(freeBytes: UInt64 = 1_000_000_000) -> CompanionStore {
        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor,
                                   secretStore: InMemorySecretStore())
        // No network in a unit test: the empty URL keeps checkForUpdates offline.
        store.updateFeedURL = ""
        monitor.setDevicesForTesting(connected: device(freeBytes: freeBytes),
                                     attached: nil)
        return store
    }

    @discardableResult
    private func writeLibraryFile(_ name: String, bytes: Data) throws -> URL {
        let url = libraryURL.appendingPathComponent(name)
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                withIntermediateDirectories: true)
        try bytes.write(to: url)
        return url
    }

    /// A real MP3 at a podcast rate, made by ffmpeg (the fixture encoder
    /// only — no app code encodes MP3). A fake-bytes `.mp3` cannot carry
    /// the case: staging falls back to a 44.1 kHz default rate for a file
    /// CoreAudio cannot read, and the low-rate path is the rate's doing.
    private func makeLowRateMP3(named name: String, rate: UInt32,
                                channels: Int, bitrate: String) throws -> URL
    {
        let url = libraryURL.appendingPathComponent(name)
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/bin/env")
        process.arguments = ["ffmpeg", "-hide_banner", "-loglevel", "error",
                             "-y", "-f", "lavfi",
                             "-i", "sine=frequency=440:duration=0.5:sample_rate=\(rate)",
                             "-ac", String(channels), "-c:a", "libmp3lame",
                             "-b:a", bitrate, url.path]
        try process.run()
        process.waitUntilExit()
        guard process.terminationStatus == 0 else {
            throw NSError(domain: "EndToEndSyncAndUpdateTests", code: 1,
                          userInfo: [NSLocalizedDescriptionKey:
                          "ffmpeg could not make the low-rate MP3 fixture"])
        }
        return url
    }

    /// Every regular file under `root` as `relative path → size`. The whole set is
    /// the claim, so a file the code wrote but did not name shows up too.
    private func inventory(of root: URL) throws -> [String: Int] {
        let root = root.standardizedFileURL.resolvingSymlinksInPath()
        guard let walker = FileManager.default.enumerator(
            at: root, includingPropertiesForKeys: [.isRegularFileKey, .fileSizeKey])
        else { return [:] }

        var files: [String: Int] = [:]
        for case let url as URL in walker {
            let values = try url.resourceValues(forKeys: [.isRegularFileKey, .fileSizeKey])
            guard values.isRegularFile == true else { continue }
            let relative = String(url.standardizedFileURL.path
                .dropFirst(root.path.count + 1))
            files[relative] = values.fileSize ?? 0
        }
        return files
    }

    private func audioInventory() throws -> [String: Int] {
        try inventory(of: deviceURL).filter { $0.key.hasPrefix("Music/") }
    }

    private func inode(of url: URL) throws -> UInt64? {
        let attributes = try FileManager.default.attributesOfItem(atPath: url.path)
        return (attributes[.systemFileNumber] as? NSNumber)?.uint64Value
    }

    private func modified(of url: URL) throws -> Date? {
        try url.resourceValues(forKeys: [.contentModificationDateKey])
            .contentModificationDate
    }

    // MARK: - §7.6: the count grows and nothing is written

    func testStagingEverythingCountsItAndWritesNothingUntilStartSync() async throws {
        let store = makeStore()
        await store.refreshFromDevice()

        let music = try writeLibraryFile("Song.flac", bytes: Data("music-bytes".utf8))
        let podcast = try writeLibraryFile("Episode.flac", bytes: Data("podcast-bytes".utf8))
        let book = try writeLibraryFile("Chapter.flac", bytes: Data("audiobook-bytes".utf8))

        await store.addFiles(urls: [music], kind: .music)
        await store.addFiles(urls: [podcast], kind: .podcasts)
        await store.addFiles(urls: [book], kind: .audiobooks)
        store.addPlaylist(name: "Mix", trackPaths: ["Music/Song.flac"])
        store.markSettingsChanged()

        // §7.6's one count, across the kinds, plus the settings/playlist work
        // that has no plan line of its own.
        XCTAssertEqual(store.pendingCount, 3)
        XCTAssertEqual(store.pendingBreakdown.map(\.0),
                       [.music, .podcasts, .audiobooks])
        XCTAssertEqual(store.pendingBreakdown.map(\.1), [1, 1, 1])
        XCTAssertTrue(store.settingsAndPlaylistsDirty)
        XCTAssertEqual(store.stagedTracks.map(\.path),
                       ["Music/Song.flac", "Podcasts/Episode.flac",
                        "Audiobooks/Chapter.flac"])

        // §7.6: "Nothing is written while that count grows."
        XCTAssertTrue(try inventory(of: deviceURL).isEmpty,
                      "staging must not write a byte to the device")

        await store.startSync()

        let written = try inventory(of: deviceURL)
        for path in ["Music/Song.flac", "Podcasts/Episode.flac",
                     "Audiobooks/Chapter.flac", DenPodIndexWriter.fileName] {
            XCTAssertTrue(written.keys.contains(path), path)
        }
        XCTAssertTrue(FileManager.default.fileExists(
            atPath: DeviceSettingsStore.binaryURL(for: deviceURL).path))
        XCTAssertEqual(try PlaylistDirectory.readAll(from: deviceURL).map(\.name),
                       ["Mix"])
        XCTAssertEqual(try DenPodIndexWriter.readTracks(
            at: deviceURL.appendingPathComponent(DenPodIndexWriter.fileName)).count,
                       3)
        XCTAssertFalse(store.settingsAndPlaylistsDirty)
        XCTAssertEqual(store.pendingCount, 0)
    }

    // MARK: - §7.7: a low-rate MP3 podcast converts, then never transfers again

    /// The podcast path end to end: a mono 22.05 kHz MP3 stages under
    /// `Podcasts/` as `.m4a` (converted to AAC-LC at sync, because the
    /// device cannot play the rate and afconvert cannot encode MP3),
    /// lands on the volume at that path with an AAC-LC index record
    /// (byte 6, no MP3 seek table), and a repeat sync — in this session
    /// and in a fresh one, through the persisted sync identities —
    /// transfers nothing. Before the fix this failed every sync with
    /// "afconvert cannot encode MP3" and never reached the volume.
    func testLowRateMonoMP3PodcastSyncsAsAACAndRepeatTransfersNothing() async throws {
        let store = makeStore()
        await store.refreshFromDevice()

        let episode = try makeLowRateMP3(named: "Episode.mp3", rate: 22_050,
                                         channels: 1, bitrate: "32k")
        await store.addFiles(urls: [episode], kind: .podcasts)

        XCTAssertEqual(store.stagedTracks.map(\.path),
                       ["Podcasts/Episode.m4a"])
        XCTAssertEqual(store.stagedTracks.first?.format, .mp3,
                       "the Mac source is MP3; the device file is not")
        XCTAssertEqual(store.stagedTracks.first?.sampleRate, 22_050)
        XCTAssertEqual(store.currentPlan?.items.map(\.action), [.convert])

        await store.startSync()

        XCTAssertTrue(store.lastFailures.isEmpty, "\(store.lastFailures)")
        XCTAssertEqual(store.pendingCount, 0)
        let deviceEpisode = deviceURL.appendingPathComponent("Podcasts/Episode.m4a")
        XCTAssertTrue(FileManager.default.fileExists(atPath: deviceEpisode.path))
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: deviceURL.appendingPathComponent("Podcasts/Episode.mp3").path))

        let records = try DenPodIndexWriter.readTracks(
            at: deviceURL.appendingPathComponent(DenPodIndexWriter.fileName))
        XCTAssertEqual(records.count, 1)
        XCTAssertEqual(records.first?.path, "Podcasts/Episode.m4a")
        XCTAssertEqual(records.first?.format, .aacLC)
        XCTAssertTrue(records.first?.seekAnchors?.isEmpty ?? true,
                      "an AAC record carries no MP3 seek table")

        // Repeat sync, same session: the converted file is held by its
        // source identity, so nothing is written again.
        let inodeBefore = try inode(of: deviceEpisode)
        let modifiedBefore = try modified(of: deviceEpisode)
        await store.startSync()
        XCTAssertEqual(try inode(of: deviceEpisode), inodeBefore)
        XCTAssertEqual(try modified(of: deviceEpisode), modifiedBefore)

        // Repeat sync, fresh session: the persisted identity map merges
        // before the snapshot is corrected, staging dedups against the
        // device file at `.m4a`, and the plan is already satisfied.
        let fresh = makeStore()
        await fresh.refreshFromDevice()
        await fresh.addFiles(urls: [episode], kind: .podcasts)
        XCTAssertEqual(fresh.stagedTracks.map(\.path),
                       ["Podcasts/Episode.m4a"])
        XCTAssertEqual(fresh.pendingCount, 0)
        XCTAssertEqual(try inode(of: deviceEpisode), inodeBefore)
    }

    // MARK: - §7.7: a rename is not a transfer

    func testRenamedTrackIsMovedNotRecopied() async throws {
        let store = makeStore()
        await store.refreshFromDevice()

        let first = try writeLibraryFile("Alpha.flac", bytes: Data("same-content".utf8))
        await store.addFiles(urls: [first], kind: .music)
        await store.startSync()

        let oldURL = deviceURL.appendingPathComponent("Music/Alpha.flac")
        let oldInode = try inode(of: oldURL)
        let oldModified = try modified(of: oldURL)

        // The person renames the file on the Mac. Same bytes, same content hash.
        let hash = try XCTUnwrap(store.stagedTracks.first?.contentHash)
        store.removeStagedTrack(id: hash)
        let renamed = try writeLibraryFile("Beta.flac", bytes: Data("same-content".utf8))
        await store.addFiles(urls: [renamed], kind: .music)

        XCTAssertEqual(store.currentPlan?.items.map(\.action),
                       [.rename(from: "Music/Alpha.flac")])
        XCTAssertEqual(store.pendingCount, 1)

        await store.startSync()

        XCTAssertFalse(FileManager.default.fileExists(atPath: oldURL.path))
        let newURL = deviceURL.appendingPathComponent("Music/Beta.flac")
        XCTAssertTrue(FileManager.default.fileExists(atPath: newURL.path))
        XCTAssertEqual(try inode(of: newURL), oldInode,
                       "a rename keeps the file, a re-copy would make a new one")
        XCTAssertEqual(try modified(of: newURL), oldModified,
                       "the bytes were moved, not written again")
    }

    /// §9.4: the volume is case-insensitive, so a rename that differs only in
    /// case is refused at plan time instead of becoming a failure for a track
    /// that is already correct on the device.
    func testCaseOnlyRenameIsRefusedAtPlanTime() async throws {
        let content = Data("held-content".utf8)
        let heldURL = deviceURL.appendingPathComponent("Music/Track.flac")
        try FileManager.default.createDirectory(at: heldURL.deletingLastPathComponent(),
                                                withIntermediateDirectories: true)
        try content.write(to: heldURL)

        let store = makeStore()
        await store.refreshFromDevice()

        let staged = try writeLibraryFile("track.flac", bytes: content)
        await store.addFiles(urls: [staged], kind: .music)

        XCTAssertEqual(store.currentPlan?.items, [])
        XCTAssertEqual(store.currentPlan?.refusals,
                       [.caseOnlyRename(heldPath: "Music/Track.flac",
                                        path: "Music/track.flac")])
        XCTAssertEqual(store.pendingCount, 0)

        await store.startSync()
        XCTAssertTrue(FileManager.default.fileExists(atPath: heldURL.path),
                      "the device keeps the spelling it has")
    }

    // MARK: - §7.7: the number before the transfer

    func testOverflowIsRefusedBeforeAnyFileIsTouched() async throws {
        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor,
                                   secretStore: InMemorySecretStore())
        // No network in a unit test: the empty URL keeps checkForUpdates offline.
        store.updateFeedURL = ""
        // The machine's own volume has gigabytes free; the suite describes a
        // device with 100 bytes instead.
        monitor.setSnapshotForTesting(DeviceSnapshot(entries: [], freeBytes: 100))
        monitor.setDevicesForTesting(connected: device(freeBytes: 100),
                                     attached: nil)
        await store.refreshFromDevice()

        let big = try writeLibraryFile("Big.flac",
                                       bytes: Data(repeating: 0x5A, count: 200))
        await store.addFiles(urls: [big], kind: .music)

        XCTAssertEqual(store.overflowBytes, 100)
        XCTAssertEqual(store.currentPlan?.fit, .exceeds(bytes: 100))

        await store.startSync()

        XCTAssertFalse(store.isSyncing)
        XCTAssertEqual(store.statusMessage?.contains("too much"), true,
                       "the refusal carries the number: \(store.statusMessage ?? "nil")")
        XCTAssertTrue(try inventory(of: deviceURL).isEmpty,
                      "a plan that does not fit writes nothing")

        // With room, the same staged file goes across.
        monitor.setSnapshotForTesting(nil)
        await store.refreshFromDevice()
        await store.startSync()
        XCTAssertTrue(FileManager.default.fileExists(
            atPath: deviceURL.appendingPathComponent("Music/Big.flac").path))
    }

    // MARK: - §7.7: the blanket AAC 320 switch

    func testBlanketAAC320TurnsPlayableTracksIntoConversions() async throws {
        let store = makeStore()
        await store.refreshFromDevice()

        // Distinct stems: under the blanket switch every destination is
        // `.m4a`, so three files sharing one stem would collide on a
        // single `.m4a` path and all but the first would be refused by
        // name (covered in PlannerTests).
        let flac = try writeLibraryFile("FlacSong.flac", bytes: Data("flac-bytes".utf8))
        let mp3 = try writeLibraryFile("Mp3Song.mp3", bytes: Data("mp3-bytes".utf8))
        let wma = try writeLibraryFile("WmaSong.wma", bytes: Data("wma-bytes".utf8))
        await store.addFiles(urls: [flac, mp3, wma], kind: .music)

        XCTAssertEqual(store.currentPlan?.items.map(\.action),
                       [.copy, .copy, .convert])

        // The switch is a planner input: toggling it recomputes the plan, and
        // every playable file becomes a blanket-AAC conversion — named on
        // the line, so the transcoder's target is AAC-LC 320 whatever the
        // source was. The WMA, already a plain conversion, stays `.convert`.
        store.convertAllToAAC320 = true
        XCTAssertEqual(store.currentPlan?.items.map(\.action),
                       [.convertToAAC320, .convertToAAC320, .convert])
        XCTAssertTrue(store.currentPlan?.items.allSatisfy {
            ($0.path as NSString).pathExtension == "m4a"
        } ?? false, "every blanket destination is an .m4a")
        XCTAssertEqual(store.pendingCount, 3)

        store.convertAllToAAC320 = false
        XCTAssertEqual(store.currentPlan?.items.map(\.action),
                       [.copy, .copy, .convert])
    }

    // MARK: - §7.7: patience

    func testAFailedFileIsRetriedOnceAndTheRestStillTransfers() async throws {
        let store = makeStore()
        await store.refreshFromDevice()

        let good = try writeLibraryFile("Good.flac", bytes: Data("good".utf8))
        let broken = try writeLibraryFile("Broken.flac", bytes: Data("broken".utf8))
        await store.addFiles(urls: [broken, good], kind: .music)

        // It disappears between staging and the sync: both attempts fail.
        try FileManager.default.removeItem(at: broken)

        await store.startSync()

        XCTAssertEqual(store.lastFailures.count, 1)
        XCTAssertEqual(store.lastFailures.first?.attempts, 2,
                       "one retry, and the second failure is final")
        XCTAssertEqual(store.lastFailures.first?.item.path, "Music/Broken.flac")

        XCTAssertTrue(FileManager.default.fileExists(
            atPath: deviceURL.appendingPathComponent("Music/Good.flac").path))
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: deviceURL.appendingPathComponent("Music/Broken.flac").path))
        XCTAssertTrue(FileManager.default.fileExists(
            atPath: deviceURL.appendingPathComponent(DenPodIndexWriter.fileName).path),
            "the sync finishes and writes its index anyway")
        XCTAssertEqual(try DenPodIndexWriter.readTracks(
            at: deviceURL.appendingPathComponent(DenPodIndexWriter.fileName))
            .map(\.path), ["Music/Good.flac"])
        XCTAssertEqual(store.statusMessage?.contains("1 file could not be transferred"),
                       true)
    }

    // MARK: - §7.7: interruption resumes

    func testInterruptedSyncResumesWithoutRepeatingFinishedFiles() async throws {
        let store = makeStore()
        await store.refreshFromDevice()

        var urls: [URL] = []
        for index in 0..<24 {
            let bytes = Data(repeating: UInt8(index &+ 1), count: 1024 * 1024)
            urls.append(try writeLibraryFile("Track\(index).flac", bytes: bytes))
        }
        await store.addFiles(urls: urls, kind: .music)
        XCTAssertEqual(store.pendingCount, 24)

        let sync = Task { @MainActor in await store.startSync() }

        // Wait for the first file to land, then pull the cable.
        var copied = 0
        for _ in 0..<4000 {
            copied = try audioInventory().count
            if copied > 0 { break }
            try await Task.sleep(nanoseconds: 2_000_000)
        }
        XCTAssertGreaterThan(copied, 0, "the sync must have started")
        store.monitor.setDevicesForTesting(connected: nil, attached: nil)
        await sync.value

        XCTAssertFalse(store.isSyncing)
        XCTAssertTrue(store.interruptedResumeAvailable,
                      "an interrupted sync offers to continue")

        let afterPull = try audioInventory()
        XCTAssertLessThan(afterPull.count, 24,
                          "the cable came out before the library finished")
        let survivorPath = try XCTUnwrap(afterPull.keys.sorted().first)
        let survivor = deviceURL.appendingPathComponent(survivorPath)
        let survivorModified = try modified(of: survivor)

        // Plug it back in.
        store.monitor.setDevicesForTesting(connected: device(), attached: nil)
        await store.refreshFromDevice()
        XCTAssertEqual(store.pendingCount, 24 - afterPull.count)

        await store.resumeInterruptedSync()

        XCTAssertEqual(try audioInventory().count, 24)
        XCTAssertTrue(store.lastFailures.isEmpty)
        let indexURL = deviceURL.appendingPathComponent(DenPodIndexWriter.fileName)
        XCTAssertTrue(FileManager.default.fileExists(atPath: indexURL.path))
        XCTAssertEqual(try DenPodIndexWriter.readTracks(at: indexURL).count, 24,
                       "the resumed sync leaves one complete index")
        XCTAssertEqual(try modified(of: survivor), survivorModified,
                       "a finished file is not transferred again")
    }

    // MARK: - §7.8: the three flows, decided end to end

    private func decision(deviceFirmware: DenPodVersion,
                          deviceBootloader: DenPodVersion,
                          releaseBootloader: DenPodVersion,
                          releaseFirmware: DenPodVersion,
                          deviceBoard: UInt32 = 6,
                          releaseBoard: UInt32 = 6)
        async -> (decision: UpdateDecision?, message: String?)
    {
        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor,
                                   secretStore: InMemorySecretStore())
        // No network in a unit test: the release below is the only source.
        store.updateFeedURL = ""
        let release = UpdateManifest.localDevelopment(
            boardID: releaseBoard,
            bootloaderVersion: releaseBootloader,
            firmwareVersion: releaseFirmware,
            firmwareSHA256: ContentHash(String(repeating: "ab", count: 32))!,
            firmwareLength: 1024)
        store.releaseManifestProvider = { release }
        monitor.setDevicesForTesting(
            connected: device(firmware: deviceFirmware,
                              bootloader: deviceBootloader,
                              boardID: deviceBoard),
            attached: nil)
        await store.checkForUpdates()
        return (store.availableUpdate, store.statusMessage)
    }

    func testFirmwareOnlyFlow() async {
        let result = await decision(deviceFirmware: version(1, 0, 0),
                                    deviceBootloader: version(1, 0, 0),
                                    releaseBootloader: version(1, 0, 0),
                                    releaseFirmware: version(2, 0, 0))
        XCTAssertEqual(result.decision,
                       .firmwareOnly(UpdateOrder(steps: [.installFirmware, .restart],
                                                 conditions: [])))
        XCTAssertEqual(result.message, "Firmware 2.0.0 is available.")
    }

    func testBootloaderOnlyFlowCarriesThePreviousFirmwareCondition() async {
        let previous = version(1, 4, 0)
        let result = await decision(deviceFirmware: previous,
                                    deviceBootloader: version(1, 0, 0),
                                    releaseBootloader: version(2, 0, 0),
                                    releaseFirmware: previous)
        XCTAssertEqual(result.decision,
                       .bootloaderOnly(UpdateOrder(
                           steps: [.dfuBootloader],
                           conditions: [.bootloaderAcceptsPreviousFirmware(
                               bootloader: version(2, 0, 0),
                               previousFirmware: previous)])))
    }

    func testJointFlowFlashesThenInstallsThenRestarts() async {
        let previous = version(1, 4, 0)
        let result = await decision(deviceFirmware: previous,
                                    deviceBootloader: version(1, 0, 0),
                                    releaseBootloader: version(2, 0, 0),
                                    releaseFirmware: version(2, 0, 0))
        XCTAssertEqual(result.decision,
                       .both(UpdateOrder(
                           steps: [.dfuBootloader, .installFirmware, .restart],
                           conditions: [.bootloaderAcceptsPreviousFirmware(
                               bootloader: version(2, 0, 0),
                               previousFirmware: previous)])))
    }

    func testUpToDateDeviceGetsNoFlow() async {
        let result = await decision(deviceFirmware: version(2, 0, 0),
                                    deviceBootloader: version(2, 0, 0),
                                    releaseBootloader: version(2, 0, 0),
                                    releaseFirmware: version(2, 0, 0))
        XCTAssertNil(result.decision)
        XCTAssertEqual(result.message, "The DenPod is up to date.")
    }

    func testANewerDeviceIsNeverTalkedDownToTheFeed() async {
        let result = await decision(deviceFirmware: version(3, 0, 0),
                                    deviceBootloader: version(3, 0, 0),
                                    releaseBootloader: version(2, 0, 0),
                                    releaseFirmware: version(2, 0, 0))
        XCTAssertNil(result.decision, "an older release is not an update")
        XCTAssertEqual(result.message, "The DenPod is up to date.")
    }

    func testAReleaseForAnotherBoardIsRefused() async {
        let result = await decision(deviceFirmware: version(1, 0, 0),
                                    deviceBootloader: version(1, 0, 0),
                                    releaseBootloader: version(2, 0, 0),
                                    releaseFirmware: version(2, 0, 0),
                                    deviceBoard: 7,
                                    releaseBoard: 6)
        XCTAssertEqual(result.decision,
                       .refused(.wrongBoard(manifest: 6, device: 7)))
    }

    /// Wave 2A: a fresh mounted volume reports board 0 ("unknown", no
    /// device.json yet) and must evaluate against the manifest's board —
    /// never a fabricated `.refused(.wrongBoard)`.
    func testMountedBoardZeroDeviceEvaluatesAgainstManifestBoard() async {
        let result = await decision(deviceFirmware: version(1, 0, 0),
                                    deviceBootloader: version(1, 0, 0),
                                    releaseBootloader: version(1, 0, 0),
                                    releaseFirmware: version(2, 0, 0),
                                    deviceBoard: 0,
                                    releaseBoard: 6)
        XCTAssertEqual(result.decision,
                       .firmwareOnly(UpdateOrder(steps: [.installFirmware, .restart],
                                                 conditions: [])))
        XCTAssertEqual(result.message, "Firmware 2.0.0 is available.")
    }

    /// Wave 2A: a DFU device (no volume, no board) gets no decision at
    /// all — and specifically not `.refused(.wrongBoard)` with a
    /// fabricated board 0. The DFU card flashes from the manifest alone.
    func testDFUDeviceWithNoVolumeGetsNoWrongBoardRefusal() async {
        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor,
                                   secretStore: InMemorySecretStore())
        store.updateFeedURL = ""
        let release = UpdateManifest.localDevelopment(
            boardID: 6,
            bootloaderVersion: version(1, 0, 0),
            firmwareVersion: version(2, 0, 0),
            firmwareSHA256: ContentHash(String(repeating: "ab", count: 32))!,
            firmwareLength: 1024)
        store.releaseManifestProvider = { release }
        monitor.setDevicesForTesting(
            connected: nil,
            attached: AttachedDevice(
                name: "Apple Mobile Device (DFU Mode)",
                vendorID: 0x05AC, productID: 0x1227,
                bsdDisks: [], isMounted: false, isDFU: true))

        await store.checkForUpdates()

        XCTAssertNil(store.availableUpdate)
        if case let .refused(refusal)? = store.availableUpdate {
            XCTFail("DFU must not emit .refused(.wrongBoard): \(refusal)")
        }
        XCTAssertEqual(store.activeManifest, release)
        XCTAssertTrue(store.statusMessage?.contains("DFU") ?? false,
                      "status: \(store.statusMessage ?? "nil")")
    }

    // MARK: - §7.8: the firmware .part, checked before a sector is written

    private func part(record: BootManifestRecord,
                      payload: [UInt8],
                      totalSize: Int? = nil) -> Data {
        var data = Data(repeating: 0, count: 256 * BootManifestRecord.sectorBytes)
        data.replaceSubrange(0..<8, with: Array("DENPBOOT".utf8))
        data.replaceSubrange(BootManifestRecord.sectorBytes
                             ..< 2 * BootManifestRecord.sectorBytes,
                             with: record.encoded())
        data.append(contentsOf: payload)
        let remainder = payload.count % BootManifestRecord.sectorBytes
        if remainder != 0 {
            data.append(contentsOf: [UInt8](repeating: 0,
                                           count: BootManifestRecord.sectorBytes - remainder))
        }
        if let totalSize { return data.prefix(totalSize) }
        return data
    }

    private func firmwareFixture(
        recordBoard: UInt32 = 6,
        recordSlot: BootSlot = .zero
    ) -> (payload: [UInt8], hash: ContentHash, record: BootManifestRecord,
          manifest: UpdateManifest, signature: Ed25519Signature)
    {
        let payload: [UInt8] = (0..<704).map { UInt8($0 & 0xFF) }
        let digest = SHA256.hash(data: Data(payload))
            .map { String(format: "%02x", $0) }.joined()
        let hash = ContentHash(digest)!
        let signature = Ed25519Signature((0..<64).map { UInt8($0 &+ 1) })!

        let record = BootManifestRecord(slot: recordSlot,
                                        boardID: recordBoard,
                                        loadAddress: 0x0800_0000,
                                        imageLength: UInt32(payload.count),
                                        imageSector: 0x4100,
                                        keyID: 0x64B1,
                                        imageSHA256: hash,
                                        signature: signature)
        let manifest = UpdateManifest(
            boardID: 6,
            bootloader: UpdateManifest.BootloaderRelease(
                version: version(0, 1, 0),
                imageLength: 1024,
                appleChecksum: 1,
                imageSHA256: hash),
            firmware: UpdateManifest.FirmwareRelease(
                version: version(0, 1, 1),
                slot: .zero,
                loadAddress: 0x0800_0000,
                imageLength: UInt32(payload.count),
                keyID: 0x64B1,
                imageSHA256: hash,
                signature: signature))
        return (payload, hash, record, manifest, signature)
    }

    private func verify(_ data: Data,
                        against manifest: UpdateManifest) throws -> String? {
        let url = sandbox.appendingPathComponent("image-\(UUID().uuidString).part")
        try data.write(to: url)
        defer { try? FileManager.default.removeItem(at: url) }
        return UpdatesAndRepairView.verifyFirmwarePart(at: url, against: manifest)
    }

    func testVerifyFirmwarePartAcceptsAValidPart() throws {
        let fixture = firmwareFixture()
        XCTAssertNil(try verify(part(record: fixture.record, payload: fixture.payload),
                                against: fixture.manifest))
    }

    func testVerifyFirmwarePartRefusesAWrongMagic() throws {
        let fixture = firmwareFixture()
        var data = part(record: fixture.record, payload: fixture.payload)
        // Sector 1 is the boot manifest record; break its magic.
        data[BootManifestRecord.sectorBytes] = 0x00
        XCTAssertNotNil(try verify(data, against: fixture.manifest))
    }

    func testVerifyFirmwarePartRefusesAWrongBoard() throws {
        let fixture = firmwareFixture(recordBoard: 7)
        let refusal = try verify(part(record: fixture.record, payload: fixture.payload),
                                 against: fixture.manifest)
        let message = try XCTUnwrap(refusal)
        XCTAssertTrue(message.contains("board"), message)
    }

    func testVerifyFirmwarePartRefusesAWrongSlot() throws {
        let fixture = firmwareFixture(recordSlot: .one)
        let refusal = try verify(part(record: fixture.record, payload: fixture.payload),
                                 against: fixture.manifest)
        XCTAssertNotNil(refusal)
    }

    func testVerifyFirmwarePartRefusesATamperedPayloadByte() throws {
        let fixture = firmwareFixture()
        var data = part(record: fixture.record, payload: fixture.payload)
        let payloadOffset = 256 * BootManifestRecord.sectorBytes
        data[payloadOffset + 3] ^= 0xFF
        XCTAssertNotNil(try verify(data, against: fixture.manifest))
    }

    func testVerifyFirmwarePartRefusesAWrongPayloadLength() throws {
        let fixture = firmwareFixture()
        let wrongLength = UpdateManifest(
            boardID: fixture.manifest.boardID,
            bootloader: fixture.manifest.bootloader,
            firmware: UpdateManifest.FirmwareRelease(
                version: fixture.manifest.firmware.version,
                slot: .zero,
                loadAddress: fixture.manifest.firmware.loadAddress,
                imageLength: fixture.manifest.firmware.imageLength + 16,
                keyID: fixture.manifest.firmware.keyID,
                imageSHA256: fixture.manifest.firmware.imageSHA256,
                signature: fixture.signature))
        XCTAssertNotNil(try verify(part(record: fixture.record, payload: fixture.payload),
                                   against: wrongLength))
    }

    func testVerifyFirmwarePartRefusesATruncatedRecord() throws {
        let fixture = firmwareFixture()
        // A file that does not even hold the 512-byte record at sector 1.
        let data = part(record: fixture.record, payload: fixture.payload,
                        totalSize: 700)
        let refusal = try verify(data, against: fixture.manifest)
        let message = try XCTUnwrap(refusal)
        XCTAssertTrue(message.contains("too short"), message)
    }

    func testVerifyFirmwarePartRefusesATruncatedPayload() throws {
        let fixture = firmwareFixture()
        let cut = 256 * BootManifestRecord.sectorBytes + fixture.payload.count / 2
        let data = part(record: fixture.record, payload: fixture.payload,
                        totalSize: cut)
        let refusal = try verify(data, against: fixture.manifest)
        let message = try XCTUnwrap(refusal)
        XCTAssertTrue(message.contains("truncated"), message)
    }

    // MARK: - §7.8: the other two image shapes the verifier accepts

    func testVerifyFirmwarePartAcceptsAPartitionOriginPart() throws {
        let fixture = firmwareFixture()
        // The partition-origin image: the record area sits at sector
        // 0x4000 and the MBR prefix before it is skipped, never read as a
        // manifest.
        var data = Data(repeating: 0, count: 0x4000 * BootManifestRecord.sectorBytes)
        data.append(part(record: fixture.record, payload: fixture.payload))
        XCTAssertNil(try verify(data, against: fixture.manifest))
    }

    private func denpodPackage(fixture: (payload: [UInt8], hash: ContentHash,
                                         record: BootManifestRecord,
                                         manifest: UpdateManifest,
                                         signature: Ed25519Signature)) -> Data {
        var header = [UInt8](repeating: 0, count: 512)
        RecordBytes.put(magic: "DENPUPD1", into: &header, at: 0)
        RecordBytes.put(UInt16(1), into: &header, at: 8)
        RecordBytes.put(UInt32(6), into: &header, at: 12)
        RecordBytes.put(UInt32(0x0800_0000), into: &header, at: 16)
        RecordBytes.put(UInt32(fixture.payload.count), into: &header, at: 20)
        RecordBytes.put(UInt16(0x64B1), into: &header, at: 24)
        header.replaceSubrange(28..<60, with: Array(hex: fixture.hash.hex))
        let crc = RecordCRC32C.checksumWithFieldZeroed(header, fieldAt: 508)
        RecordBytes.put(crc, into: &header, at: 508)
        let slot1 = BootManifestRecord(
            slot: .one, boardID: 6, loadAddress: 0x0800_0000,
            imageLength: UInt32(fixture.payload.count), imageSector: 0x8100,
            keyID: 0x64B1, imageSHA256: fixture.hash, signature: fixture.signature)
        var data = Data(header)
        data.append(contentsOf: fixture.record.encoded())
        data.append(contentsOf: slot1.encoded())
        data.append(contentsOf: fixture.payload)
        return data
    }

    func testVerifyFirmwarePartAcceptsADenpodPackage() throws {
        let fixture = firmwareFixture()
        XCTAssertNil(try verify(denpodPackage(fixture: fixture),
                                against: fixture.manifest))
    }

    func testVerifyFirmwarePartRefusesATamperedDenpodPackage() throws {
        let fixture = firmwareFixture()
        var data = denpodPackage(fixture: fixture)
        data[data.count - 1] ^= 0xFF
        XCTAssertNotNil(try verify(data, against: fixture.manifest))
    }
}
