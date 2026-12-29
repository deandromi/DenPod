// DenPod companion tests — Watch Folder / New Music Inbox engine (§7.4).
//
// Covers the config store round-trip and fail-closed behaviour, the diff
// scanner (added / modified / removed / ignored / symlink escape), the
// automatic debounced watcher, and the manual-mode guarantee that no watcher
// callback fires without an explicit opt-in.

import XCTest
@testable import DenPodCompanion

final class LibraryWatchFolderTests: XCTestCase {

    // MARK: - helpers

    private func temporaryDirectory(_ label: String) throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodWatchFolder-\(label)-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir,
                                                withIntermediateDirectories: true)
        return dir
    }

    private func writeFakeAudio(_ url: URL, size: Int = 64) throws {
        try FileManager.default.createDirectory(
            at: url.deletingLastPathComponent(),
            withIntermediateDirectories: true)
        let bytes = Data(repeating: 0xAB, count: size)
        try bytes.write(to: url)
    }

    // MARK: - config store

    func testConfigStoreRoundTripDefaultManual() throws {
        let base = try temporaryDirectory("config-default")
        defer { try? FileManager.default.removeItem(at: base) }
        let store = WatchFolderConfigStore(baseURL: base)

        // No file yet: load returns nil.
        XCTAssertNil(try store.load())

        // Save a default-mode config and read it back.
        let config = WatchFolderConfig(folderPath: "/Music/Inbox")
        XCTAssertEqual(config.mode, .manual)
        XCTAssertTrue(config.autoAnalyzeSonicDNA)
        XCTAssertNil(config.lastScanDate)
        try store.save(config)

        let loaded = try store.load()
        XCTAssertEqual(loaded, config)
        XCTAssertEqual(loaded?.mode, .manual)
    }

    func testConfigStoreSwitchToAutomatic() throws {
        let base = try temporaryDirectory("config-auto")
        defer { try? FileManager.default.removeItem(at: base) }
        let store = WatchFolderConfigStore(baseURL: base)

        var config = WatchFolderConfig(folderPath: "/Music/Inbox")
        try store.save(config)

        config.mode = .automatic
        config.lastScanDate = Date(timeIntervalSince1970: 1_760_000_000)
        try store.save(config)

        let loaded = try store.load()
        XCTAssertEqual(loaded?.mode, .automatic)
        XCTAssertEqual(loaded?.lastScanDate,
                       Date(timeIntervalSince1970: 1_760_000_000))
    }

    func testConfigStoreFailClosedOnCorruptJSON() throws {
        let base = try temporaryDirectory("config-corrupt")
        defer { try? FileManager.default.removeItem(at: base) }
        let store = WatchFolderConfigStore(baseURL: base)

        // Write garbage into config.json.
        try FileManager.default.createDirectory(at: base,
                                                withIntermediateDirectories: true)
        let corrupt = Data("{ not valid json !!!".utf8)
        try corrupt.write(to: store.configFileURL)

        // load() throws instead of reading as absent.
        XCTAssertThrowsError(try store.load()) { error in
            guard case WatchFolderConfigStoreError.corruptFile = error else {
                return XCTFail("expected corruptFile, got \(error)")
            }
        }

        // save() refuses to overwrite the corrupt file.
        XCTAssertThrowsError(try store.save(
            WatchFolderConfig(folderPath: "/Music"))) { error in
            guard case WatchFolderConfigStoreError.corruptFile = error else {
                return XCTFail("expected corruptFile, got \(error)")
            }
        }

        // The corrupt bytes are still there — nothing was overwritten.
        let after = try Data(contentsOf: store.configFileURL)
        XCTAssertEqual(after, corrupt)
    }

    func testConfigStoreZeroByteFileIsCorrupt() throws {
        let base = try temporaryDirectory("config-zero")
        defer { try? FileManager.default.removeItem(at: base) }
        let store = WatchFolderConfigStore(baseURL: base)

        try FileManager.default.createDirectory(at: base,
                                                withIntermediateDirectories: true)
        try Data().write(to: store.configFileURL)

        XCTAssertThrowsError(try store.load()) { error in
            guard case WatchFolderConfigStoreError.corruptFile = error else {
                return XCTFail("expected corruptFile, got \(error)")
            }
        }
    }

    func testWatchFolderModeDisplayNames() {
        XCTAssertEqual(WatchFolderMode.manual.displayName, "Manual scan only")
        XCTAssertEqual(WatchFolderMode.automatic.displayName, "Watch automatically")
        XCTAssertEqual(WatchFolderMode.allCases.count, 2)
    }

    // MARK: - snapshot store

    func testSnapshotStoreRoundTrip() throws {
        let base = try temporaryDirectory("snapshot")
        defer { try? FileManager.default.removeItem(at: base) }
        let store = WatchFolderSnapshotStore(baseURL: base)

        XCTAssertNil(try store.load())

        let snapshot = WatchFolderSnapshot(
            folderPath: "/Music/Inbox",
            fingerprints: [
                WatchedFileFingerprint(relativePath: "AlbumA/track1.flac",
                                       fileSize: 1000, modificationEpochMs: 1000),
                WatchedFileFingerprint(relativePath: "AlbumB/track2.wav",
                                       fileSize: 2000, modificationEpochMs: 2000),
            ],
            capturedAt: Date(timeIntervalSince1970: 1_760_000_000)
        )
        try store.save(snapshot)

        let loaded = try store.load()
        XCTAssertEqual(loaded, snapshot)
        XCTAssertEqual(loaded?.fingerprints.count, 2)
    }

    // MARK: - scanner: first scan

    func testScannerFirstScanReportsEverythingAdded() throws {
        let root = try temporaryDirectory("scan-first")
        defer { try? FileManager.default.removeItem(at: root) }

        try writeFakeAudio(root.appendingPathComponent("AlbumA/track1.flac"))
        try writeFakeAudio(root.appendingPathComponent("AlbumA/track2.mp3"))
        try writeFakeAudio(root.appendingPathComponent("track3.wav"))

        let scanner = WatchFolderScanner(rootURL: root)
        let outcome = try scanner.scan(previousSnapshot: nil)

        XCTAssertEqual(outcome.diff.added.count, 3)
        XCTAssertTrue(outcome.diff.modified.isEmpty)
        XCTAssertTrue(outcome.diff.removedRelativePaths.isEmpty)
        XCTAssertEqual(outcome.diff.scannedCount, 3)
        XCTAssertTrue(outcome.diff.hasChanges)
        XCTAssertEqual(outcome.snapshot.fingerprints.count, 3)

        // Fingerprints are sorted by relativePath for determinism.
        let paths = outcome.snapshot.fingerprints.map { $0.relativePath }
        XCTAssertEqual(paths, paths.sorted())
    }

    func testScannerIgnoresNonAudioAndHiddenFiles() throws {
        let root = try temporaryDirectory("scan-ignore")
        defer { try? FileManager.default.removeItem(at: root) }

        try writeFakeAudio(root.appendingPathComponent("song.flac"))
        try writeFakeAudio(root.appendingPathComponent("notes.txt"))
        try writeFakeAudio(root.appendingPathComponent("cover.jpg"))
        try writeFakeAudio(root.appendingPathComponent(".hidden.flac"))
        try writeFakeAudio(root.appendingPathComponent(".DS_Store"))
        try FileManager.default.createDirectory(
            at: root.appendingPathComponent(".hiddenDir"),
            withIntermediateDirectories: true)
        try writeFakeAudio(root.appendingPathComponent(".hiddenDir/inside.flac"))

        let scanner = WatchFolderScanner(rootURL: root)
        let outcome = try scanner.scan(previousSnapshot: nil)

        XCTAssertEqual(outcome.diff.added.count, 1)
        XCTAssertEqual(outcome.diff.added.first?.lastPathComponent, "song.flac")
        XCTAssertEqual(outcome.diff.scannedCount, 1)
        // notes.txt, cover.jpg, .hidden.flac, .DS_Store, .hiddenDir all ignored.
        XCTAssertGreaterThanOrEqual(outcome.diff.ignoredCount, 4)
    }

    func testScannerSupportsAllDenPodAudioExtensions() throws {
        let root = try temporaryDirectory("scan-exts")
        defer { try? FileManager.default.removeItem(at: root) }

        for ext in ["flac", "m4a", "mp3", "wav", "aif", "aiff", "aac", "alac", "caf"] {
            try writeFakeAudio(root.appendingPathComponent("track.\(ext)"))
        }

        let scanner = WatchFolderScanner(rootURL: root)
        let outcome = try scanner.scan(previousSnapshot: nil)

        XCTAssertEqual(outcome.diff.added.count, 9)
        XCTAssertEqual(outcome.diff.scannedCount, 9)
    }

    // MARK: - scanner: diff against previous snapshot

    func testScannerDetectsNewlyAddedAlbum() throws {
        let root = try temporaryDirectory("scan-added")
        defer { try? FileManager.default.removeItem(at: root) }

        try writeFakeAudio(root.appendingPathComponent("AlbumA/track1.flac"))

        let scanner = WatchFolderScanner(rootURL: root)
        let first = try scanner.scan(previousSnapshot: nil)
        XCTAssertEqual(first.diff.added.count, 1)

        // Drop a new album into the folder.
        try writeFakeAudio(root.appendingPathComponent("AlbumB/track1.flac"))
        try writeFakeAudio(root.appendingPathComponent("AlbumB/track2.flac"))

        let second = try scanner.scan(previousSnapshot: first.snapshot)
        XCTAssertEqual(second.diff.added.count, 2)
        XCTAssertTrue(second.diff.modified.isEmpty)
        XCTAssertTrue(second.diff.removedRelativePaths.isEmpty)
        XCTAssertTrue(second.diff.hasChanges)
        XCTAssertEqual(second.diff.scannedCount, 3)

        let addedNames = second.diff.added.map { $0.lastPathComponent }.sorted()
        XCTAssertEqual(addedNames, ["track1.flac", "track2.flac"])
    }

    func testScannerDetectsModifiedFile() throws {
        let root = try temporaryDirectory("scan-modified")
        defer { try? FileManager.default.removeItem(at: root) }

        let trackURL = root.appendingPathComponent("AlbumA/track1.flac")
        try writeFakeAudio(trackURL, size: 64)

        let scanner = WatchFolderScanner(rootURL: root)
        let first = try scanner.scan(previousSnapshot: nil)
        XCTAssertEqual(first.diff.added.count, 1)

        // Modify the file: change its size.
        try writeFakeAudio(trackURL, size: 128)

        let second = try scanner.scan(previousSnapshot: first.snapshot)
        XCTAssertTrue(second.diff.added.isEmpty)
        XCTAssertEqual(second.diff.modified.count, 1)
        XCTAssertEqual(second.diff.modified.first?.lastPathComponent, "track1.flac")
        XCTAssertTrue(second.diff.removedRelativePaths.isEmpty)
        XCTAssertTrue(second.diff.hasChanges)
    }

    func testScannerDetectsRemovedFile() throws {
        let root = try temporaryDirectory("scan-removed")
        defer { try? FileManager.default.removeItem(at: root) }

        let trackURL = root.appendingPathComponent("AlbumA/track1.flac")
        try writeFakeAudio(trackURL)
        try writeFakeAudio(root.appendingPathComponent("AlbumA/track2.flac"))

        let scanner = WatchFolderScanner(rootURL: root)
        let first = try scanner.scan(previousSnapshot: nil)
        XCTAssertEqual(first.diff.added.count, 2)

        // Remove one file.
        try FileManager.default.removeItem(at: trackURL)

        let second = try scanner.scan(previousSnapshot: first.snapshot)
        XCTAssertTrue(second.diff.added.isEmpty)
        XCTAssertTrue(second.diff.modified.isEmpty)
        XCTAssertEqual(second.diff.removedRelativePaths.count, 1)
        XCTAssertEqual(second.diff.removedRelativePaths.first,
                       "AlbumA/track1.flac")
        XCTAssertTrue(second.diff.hasChanges)
        XCTAssertEqual(second.diff.scannedCount, 1)
    }

    func testScannerNoChangesBetweenIdenticalScans() throws {
        let root = try temporaryDirectory("scan-nochange")
        defer { try? FileManager.default.removeItem(at: root) }

        try writeFakeAudio(root.appendingPathComponent("AlbumA/track1.flac"))

        let scanner = WatchFolderScanner(rootURL: root)
        let first = try scanner.scan(previousSnapshot: nil)
        let second = try scanner.scan(previousSnapshot: first.snapshot)

        XCTAssertFalse(second.diff.hasChanges)
        XCTAssertTrue(second.diff.added.isEmpty)
        XCTAssertTrue(second.diff.modified.isEmpty)
        XCTAssertTrue(second.diff.removedRelativePaths.isEmpty)
        XCTAssertEqual(second.diff.scannedCount, 1)
    }

    // MARK: - scanner: symlink escape refusal

    func testScannerRefusesSymlinkEscapingWatchedRoot() throws {
        let root = try temporaryDirectory("scan-symlink-root")
        let outside = try temporaryDirectory("scan-symlink-outside")
        defer {
            try? FileManager.default.removeItem(at: root)
            try? FileManager.default.removeItem(at: outside)
        }

        // A legitimate file inside the root.
        try writeFakeAudio(root.appendingPathComponent("inside.flac"))

        // A file outside the root.
        let outsideFile = outside.appendingPathComponent("secret.flac")
        try writeFakeAudio(outsideFile)

        // A symlink inside the root pointing outside.
        let escapeLink = root.appendingPathComponent("escape.flac")
        try FileManager.default.createSymbolicLink(
            at: escapeLink,
            withDestinationURL: outsideFile)

        // A symlink inside the root pointing inside (should be followed).
        let insideTarget = root.appendingPathComponent("inside.flac")
        let insideLink = root.appendingPathComponent("alias.flac")
        try FileManager.default.createSymbolicLink(
            at: insideLink,
            withDestinationURL: insideTarget)

        let scanner = WatchFolderScanner(rootURL: root)
        let outcome = try scanner.scan(previousSnapshot: nil)

        let addedPaths = outcome.diff.added.map { $0.lastPathComponent }.sorted()
        // inside.flac and alias.flac (resolves inside) are found;
        // escape.flac (resolves outside) is refused.
        XCTAssertTrue(addedPaths.contains("inside.flac"))
        XCTAssertTrue(addedPaths.contains("alias.flac"))
        XCTAssertFalse(addedPaths.contains("escape.flac"))
        XCTAssertFalse(addedPaths.contains("secret.flac"))
    }

    func testScannerRefusesSymlinkedDirectoryEscapingRoot() throws {
        let root = try temporaryDirectory("scan-symlinkdir-root")
        let outside = try temporaryDirectory("scan-symlinkdir-outside")
        defer {
            try? FileManager.default.removeItem(at: root)
            try? FileManager.default.removeItem(at: outside)
        }

        // A directory outside the root with audio in it.
        try writeFakeAudio(outside.appendingPathComponent("hidden/track.flac"))

        // A symlink inside the root pointing to that outside directory.
        let link = root.appendingPathComponent("linkedDir")
        try FileManager.default.createSymbolicLink(
            at: link,
            withDestinationURL: outside.appendingPathComponent("hidden"))

        let scanner = WatchFolderScanner(rootURL: root)
        let outcome = try scanner.scan(previousSnapshot: nil)

        // Nothing from outside the root should appear.
        XCTAssertTrue(outcome.diff.added.isEmpty)
        XCTAssertEqual(outcome.diff.scannedCount, 0)
    }

    // MARK: - monitor: manual mode

    func testManualModeDoesNotAutoFireWatcher() throws {
        let root = try temporaryDirectory("monitor-manual")
        let configBase = try temporaryDirectory("monitor-manual-config")
        defer {
            try? FileManager.default.removeItem(at: root)
            try? FileManager.default.removeItem(at: configBase)
        }

        // Config is in .manual mode (the default).
        let configStore = WatchFolderConfigStore(baseURL: configBase)
        try configStore.save(WatchFolderConfig(
            folderPath: root.path, mode: .manual))
        let snapshotStore = WatchFolderSnapshotStore(baseURL: configBase)

        let monitor = LibraryWatchFolderMonitor(
            rootURL: root,
            configStore: configStore,
            snapshotStore: snapshotStore)

        // startWatching must refuse: manual mode is not automatic.
        XCTAssertThrowsError(try monitor.startWatching(debounceMs: 50, onChange: { _ in })) {
            error in
            guard case WatchFolderMonitorError.notInAutomaticMode = error else {
                return XCTFail("expected notInAutomaticMode, got \(error)")
            }
        }
        XCTAssertFalse(monitor.isWatching)

        // scanNow() still works in manual mode.
        try writeFakeAudio(root.appendingPathComponent("track.flac"))
        let diff = try monitor.scanNow()
        XCTAssertEqual(diff.added.count, 1)
        XCTAssertNotNil(monitor.latestSnapshot)
    }

    func testScanNowWorksInBothModes() throws {
        let root = try temporaryDirectory("monitor-both")
        let configBase = try temporaryDirectory("monitor-both-config")
        defer {
            try? FileManager.default.removeItem(at: root)
            try? FileManager.default.removeItem(at: configBase)
        }

        try writeFakeAudio(root.appendingPathComponent("track.flac"))

        let configStore = WatchFolderConfigStore(baseURL: configBase)
        let snapshotStore = WatchFolderSnapshotStore(baseURL: configBase)
        let monitor = LibraryWatchFolderMonitor(
            rootURL: root,
            configStore: configStore,
            snapshotStore: snapshotStore)

        // Manual mode: scanNow works.
        try configStore.save(WatchFolderConfig(
            folderPath: root.path, mode: .manual))
        let diffManual = try monitor.scanNow()
        XCTAssertEqual(diffManual.added.count, 1)

        // Commit, then switch to automatic: scanNow still works.
        try monitor.commitSnapshot(monitor.latestSnapshot!)
        try configStore.save(WatchFolderConfig(
            folderPath: root.path, mode: .automatic))

        try writeFakeAudio(root.appendingPathComponent("track2.wav"))
        let diffAuto = try monitor.scanNow()
        XCTAssertEqual(diffAuto.added.count, 1)
        XCTAssertEqual(diffAuto.added.first?.lastPathComponent, "track2.wav")
    }

    func testCommitSnapshotPersistAndDiffsSurviveRestart() throws {
        let root = try temporaryDirectory("monitor-commit")
        let configBase = try temporaryDirectory("monitor-commit-config")
        defer {
            try? FileManager.default.removeItem(at: root)
            try? FileManager.default.removeItem(at: configBase)
        }

        try writeFakeAudio(root.appendingPathComponent("track.flac"))

        let configStore = WatchFolderConfigStore(baseURL: configBase)
        let snapshotStore = WatchFolderSnapshotStore(baseURL: configBase)

        // First monitor: scan and commit.
        do {
            let monitor = LibraryWatchFolderMonitor(
                rootURL: root,
                configStore: configStore,
                snapshotStore: snapshotStore)
            let diff = try monitor.scanNow()
            XCTAssertEqual(diff.added.count, 1)
            try monitor.commitSnapshot(monitor.latestSnapshot!)
        }

        // Second monitor (simulating an app restart): the committed snapshot
        // is loaded, so an unchanged folder produces no diff.
        do {
            let monitor = LibraryWatchFolderMonitor(
                rootURL: root,
                configStore: configStore,
                snapshotStore: snapshotStore)
            let diff = try monitor.scanNow()
            XCTAssertFalse(diff.hasChanges)
            XCTAssertEqual(diff.scannedCount, 1)
        }
    }

    // MARK: - monitor: automatic watching

    func testAutomaticWatcherDetectsNewFileAfterDebounce() throws {
        let root = try temporaryDirectory("monitor-auto")
        let configBase = try temporaryDirectory("monitor-auto-config")
        defer {
            try? FileManager.default.removeItem(at: root)
            try? FileManager.default.removeItem(at: configBase)
        }

        let configStore = WatchFolderConfigStore(baseURL: configBase)
        try configStore.save(WatchFolderConfig(
            folderPath: root.path, mode: .automatic))
        let snapshotStore = WatchFolderSnapshotStore(baseURL: configBase)

        // Commit an initial empty snapshot so the first real file is "added".
        do {
            let monitor = LibraryWatchFolderMonitor(
                rootURL: root,
                configStore: configStore,
                snapshotStore: snapshotStore)
            _ = try monitor.scanNow()
            try monitor.commitSnapshot(monitor.latestSnapshot!)
        }

        let monitor = LibraryWatchFolderMonitor(
            rootURL: root,
            configStore: configStore,
            snapshotStore: snapshotStore)
        defer { monitor.stopWatching() }

        let exp = expectation(description: "watcher fires for new file")
        let receivedDiff = LockedBox<WatchFolderScanDiff?>(nil)

        try monitor.startWatching(debounceMs: 100, onChange: { diff in
            receivedDiff.set(diff)
            exp.fulfill()
        })
        XCTAssertTrue(monitor.isWatching)

        // Drop a new .flac into the watched folder.
        try writeFakeAudio(root.appendingPathComponent("new-album/track1.flac"))

        wait(for: [exp], timeout: 5.0)

        let diff = receivedDiff.get()
        XCTAssertNotNil(diff)
        XCTAssertTrue(diff?.added.contains {
            $0.lastPathComponent == "track1.flac"
        } ?? false)

        monitor.stopWatching()
        XCTAssertFalse(monitor.isWatching)
    }

    func testAutomaticWatcherDetectsFileInNewSubfolder() throws {
        let root = try temporaryDirectory("monitor-subfolder")
        let configBase = try temporaryDirectory("monitor-subfolder-config")
        defer {
            try? FileManager.default.removeItem(at: root)
            try? FileManager.default.removeItem(at: configBase)
        }

        let configStore = WatchFolderConfigStore(baseURL: configBase)
        try configStore.save(WatchFolderConfig(
            folderPath: root.path, mode: .automatic))
        let snapshotStore = WatchFolderSnapshotStore(baseURL: configBase)

        // Commit an initial empty snapshot.
        do {
            let monitor = LibraryWatchFolderMonitor(
                rootURL: root,
                configStore: configStore,
                snapshotStore: snapshotStore)
            _ = try monitor.scanNow()
            try monitor.commitSnapshot(monitor.latestSnapshot!)
        }

        let monitor = LibraryWatchFolderMonitor(
            rootURL: root,
            configStore: configStore,
            snapshotStore: snapshotStore)
        defer { monitor.stopWatching() }

        let exp = expectation(description: "watcher fires for subfolder file")
        let receivedDiff = LockedBox<WatchFolderScanDiff?>(nil)

        try monitor.startWatching(debounceMs: 100, onChange: { diff in
            receivedDiff.set(diff)
            exp.fulfill()
        })

        // Create a brand-new album subfolder and drop a .wav into it.
        // The watcher must refresh its watched set and still detect the file.
        let albumDir = root.appendingPathComponent("BrandNewAlbum",
                                                   isDirectory: true)
        try FileManager.default.createDirectory(at: albumDir,
                                                withIntermediateDirectories: true)
        // Give the watcher a moment to observe the directory creation, then
        // add the file. The debounce should coalesce both events.
        try writeFakeAudio(albumDir.appendingPathComponent("track1.wav"))

        wait(for: [exp], timeout: 5.0)

        let diff = receivedDiff.get()
        XCTAssertNotNil(diff)
        XCTAssertTrue(diff?.added.contains {
            $0.lastPathComponent == "track1.wav"
        } ?? false)

        monitor.stopWatching()
        XCTAssertFalse(monitor.isWatching)
    }

    func testAutomaticWatcherDebouncesRapidCopies() throws {
        let root = try temporaryDirectory("monitor-debounce")
        let configBase = try temporaryDirectory("monitor-debounce-config")
        defer {
            try? FileManager.default.removeItem(at: root)
            try? FileManager.default.removeItem(at: configBase)
        }

        let configStore = WatchFolderConfigStore(baseURL: configBase)
        try configStore.save(WatchFolderConfig(
            folderPath: root.path, mode: .automatic))
        let snapshotStore = WatchFolderSnapshotStore(baseURL: configBase)

        do {
            let monitor = LibraryWatchFolderMonitor(
                rootURL: root,
                configStore: configStore,
                snapshotStore: snapshotStore)
            _ = try monitor.scanNow()
            try monitor.commitSnapshot(monitor.latestSnapshot!)
        }

        let monitor = LibraryWatchFolderMonitor(
            rootURL: root,
            configStore: configStore,
            snapshotStore: snapshotStore)
        defer { monitor.stopWatching() }

        let exp = expectation(description: "debounced callback fires once")
        exp.expectedFulfillmentCount = 1
        exp.assertForOverFulfill = true
        let callbackCount = LockedBox(0)
        let receivedDiff = LockedBox<WatchFolderScanDiff?>(nil)

        // Long debounce: rapid copies within the window produce one callback.
        try monitor.startWatching(debounceMs: 300, onChange: { diff in
            callbackCount.set(callbackCount.get() + 1)
            receivedDiff.set(diff)
            exp.fulfill()
        })

        // Simulate a rapid album copy: several files in quick succession.
        let albumDir = root.appendingPathComponent("RapidAlbum", isDirectory: true)
        try FileManager.default.createDirectory(at: albumDir,
                                                withIntermediateDirectories: true)
        for i in 1...5 {
            try writeFakeAudio(albumDir.appendingPathComponent("track\(i).flac"))
            usleep(20_000) // 20 ms between files — well within the debounce window.
        }

        wait(for: [exp], timeout: 5.0)

        // Wait a bit past the debounce window to confirm no second callback.
        let inverted = expectation(description: "no second callback")
        inverted.isInverted = true
        wait(for: [inverted], timeout: 0.6)

        XCTAssertEqual(callbackCount.get(), 1)
        let diff = receivedDiff.get()
        XCTAssertEqual(diff?.added.count, 5)

        monitor.stopWatching()
    }

    func testStopWatchingIsIdempotent() throws {
        let root = try temporaryDirectory("monitor-stop")
        let configBase = try temporaryDirectory("monitor-stop-config")
        defer {
            try? FileManager.default.removeItem(at: root)
            try? FileManager.default.removeItem(at: configBase)
        }

        let configStore = WatchFolderConfigStore(baseURL: configBase)
        try configStore.save(WatchFolderConfig(
            folderPath: root.path, mode: .automatic))
        let snapshotStore = WatchFolderSnapshotStore(baseURL: configBase)

        let monitor = LibraryWatchFolderMonitor(
            rootURL: root,
            configStore: configStore,
            snapshotStore: snapshotStore)

        try monitor.startWatching(debounceMs: 50, onChange: { _ in })
        XCTAssertTrue(monitor.isWatching)

        monitor.stopWatching()
        XCTAssertFalse(monitor.isWatching)

        // Second call is a no-op, not a crash.
        monitor.stopWatching()
        XCTAssertFalse(monitor.isWatching)

        // Starting again after stopping works.
        try monitor.startWatching(debounceMs: 50, onChange: { _ in })
        XCTAssertTrue(monitor.isWatching)
        monitor.stopWatching()
    }

    func testStartWatchingTwiceThrows() throws {
        let root = try temporaryDirectory("monitor-twice")
        let configBase = try temporaryDirectory("monitor-twice-config")
        defer {
            try? FileManager.default.removeItem(at: root)
            try? FileManager.default.removeItem(at: configBase)
        }

        let configStore = WatchFolderConfigStore(baseURL: configBase)
        try configStore.save(WatchFolderConfig(
            folderPath: root.path, mode: .automatic))
        let snapshotStore = WatchFolderSnapshotStore(baseURL: configBase)

        let monitor = LibraryWatchFolderMonitor(
            rootURL: root,
            configStore: configStore,
            snapshotStore: snapshotStore)
        defer { monitor.stopWatching() }

        try monitor.startWatching(debounceMs: 50, onChange: { _ in })
        XCTAssertThrowsError(try monitor.startWatching(debounceMs: 50, onChange: { _ in })) {
            error in
            guard case WatchFolderMonitorError.alreadyWatching = error else {
                return XCTFail("expected alreadyWatching, got \(error)")
            }
        }
    }

    // MARK: - fingerprint and diff model

    func testWatchedFileFingerprintCodableRoundTrip() throws {
        let fp = WatchedFileFingerprint(relativePath: "A/b.flac",
                                        fileSize: 12345,
                                        modificationEpochMs: 1_760_000_000_000)
        let data = try JSONEncoder().encode(fp)
        let decoded = try JSONDecoder().decode(WatchedFileFingerprint.self, from: data)
        XCTAssertEqual(decoded, fp)
    }

    func testScanDiffHasChanges() {
        let noChanges = WatchFolderScanDiff(added: [], modified: [],
                                            removedRelativePaths: [],
                                            ignoredCount: 0, scannedCount: 5)
        XCTAssertFalse(noChanges.hasChanges)

        let withAdded = WatchFolderScanDiff(
            added: [URL(fileURLWithPath: "/tmp/a.flac")], modified: [],
            removedRelativePaths: [], ignoredCount: 0, scannedCount: 6)
        XCTAssertTrue(withAdded.hasChanges)

        let withModified = WatchFolderScanDiff(
            added: [], modified: [URL(fileURLWithPath: "/tmp/a.flac")],
            removedRelativePaths: [], ignoredCount: 0, scannedCount: 5)
        XCTAssertTrue(withModified.hasChanges)

        let withRemoved = WatchFolderScanDiff(
            added: [], modified: [], removedRelativePaths: ["a.flac"],
            ignoredCount: 0, scannedCount: 4)
        XCTAssertTrue(withRemoved.hasChanges)
    }
}

// MARK: - test helper: lock-protected box for cross-thread test state

/// A minimal lock-protected box so `@Sendable` watcher callbacks can record
/// what they received without tripping Swift 6 concurrency checks in tests.
private final class LockedBox<Value>: @unchecked Sendable {
    private let lock = NSLock()
    private var value: Value

    init(_ value: Value) {
        self.value = value
    }

    func set(_ newValue: Value) {
        lock.lock()
        value = newValue
        lock.unlock()
    }

    func get() -> Value {
        lock.lock()
        defer { lock.unlock() }
        return value
    }
}
