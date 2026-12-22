// DenPod companion app tests — the claims the app makes before a device exists.
//
// Four areas, and each one is a document value rather than a preference:
//
//   * §5.6's five accents, in the document's order and with its exact values.
//   * §5.3's room states: one value per state, and progress is part of the value.
//   * §7.9's allowlist: a bare BSD identifier and nothing else; no shell
//     metacharacters, no `/dev/` path, no traversal, no URL.
//   * §7.6 and §7.7's store: nothing pending, nothing syncing, and the documented
//     defaults before a person changes one.
//
// The app and the helper are executable targets; SwiftPM lets a test target
// import them, which is why the allowlist can be tested without copying it into
// the library or shipping a second implementation (§3.1.2).

import CryptoKit
import XCTest
@testable import DenPodCompanion
@testable import DenPodApp
import DenPodHelper

@MainActor
final class CompanionAppTests: XCTestCase {

    // MARK: - §5.6: the accent is a set of five

    func testAccentsAreTheFiveDocumentValuesInOrder() {
        XCTAssertEqual(DenPodAccent.allCases,
                       [.terracotta, .blue, .green, .red, .indigo])
        XCTAssertEqual(DenPodAccent.allCases.map(\.hex),
                       ["#B4552A", "#2E6FC6", "#3E8E4E", "#C63A2E", "#4A41FF"])
    }

    func testEachAccentCarriesItsOwnNameAndIdentifier() {
        XCTAssertEqual(DenPodAccent.allCases.map(\.displayName),
                       ["Terracotta", "Blue", "Green", "Red", "Indigo"])
        XCTAssertEqual(DenPodAccent.allCases.map(\.id),
                       ["terracotta", "blue", "green", "red", "indigo"])
    }

    func testTerracottaIsTheDefaultAccent() {
        XCTAssertEqual(CompanionStore().accent, .terracotta)
    }

    // MARK: - §5.3: the room has one value per state

    func testRoomStatesCompareByCaseAndProgress() {
        XCTAssertEqual(VinylRoomState.idle, .idle)
        XCTAssertEqual(VinylRoomState.connected, .connected)
        XCTAssertEqual(VinylRoomState.empty, .empty)
        XCTAssertEqual(VinylRoomState.error, .error)
        XCTAssertEqual(VinylRoomState.syncing(progress: 0.25),
                       .syncing(progress: 0.25))
        XCTAssertNotEqual(VinylRoomState.syncing(progress: 0.25),
                          .syncing(progress: 0.5))
        XCTAssertEqual(VinylRoomState.charging(progress: 1),
                       .charging(progress: 1))
        XCTAssertNotEqual(VinylRoomState.charging(progress: 0.5),
                          .syncing(progress: 0.5))
    }

    func testEveryRoomStateIsDistinct() {
        let states: [VinylRoomState] = [
            .idle, .connected, .empty, .error,
            .syncing(progress: 0.5), .charging(progress: 0.5)
        ]
        for first in states.indices {
            for second in states.indices where first != second {
                XCTAssertNotEqual(states[first], states[second])
            }
        }
    }

    func testRoomStateCarriesTheProgressItWasGiven() {
        guard case .syncing(let progress) = VinylRoomState.syncing(progress: 0.5) else {
            XCTFail("syncing must carry its progress")
            return
        }
        XCTAssertEqual(progress, 0.5)

        guard case .charging(let charge) = VinylRoomState.charging(progress: 0.75) else {
            XCTFail("charging must carry its progress")
            return
        }
        XCTAssertEqual(charge, 0.75)
    }

    func testRoomStartsIdleAndStaysIdleWithoutADevice() {
        let store = CompanionStore()
        XCTAssertNil(store.monitor.connectedDevice)
        XCTAssertEqual(store.roomState, .idle)

        // §5.6's accent is a setting, not a device fact: changing it cannot move
        // the room, because no device is connected.
        store.accent = .indigo
        XCTAssertEqual(store.roomState, .idle)
    }

    // MARK: - §7.9: the allowlist

    func testBSDDiskIdentifiersAreBareAndNumeric() {
        XCTAssertTrue(PrivilegedCommand.validateBSDDisk("disk7"))
        XCTAssertTrue(PrivilegedCommand.validateBSDDisk("disk0"))
        XCTAssertTrue(PrivilegedCommand.validateBSDDisk("disk123456"))

        XCTAssertFalse(PrivilegedCommand.validateBSDDisk("disk7s1"),
                       "a slice is not a whole disk")
        XCTAssertFalse(PrivilegedCommand.validateBSDDisk("/dev/disk0"),
                       "the caller supplies the identifier, not the path")
        XCTAssertFalse(PrivilegedCommand.validateBSDDisk("disk"))
        XCTAssertFalse(PrivilegedCommand.validateBSDDisk("disk-1"))
        XCTAssertFalse(PrivilegedCommand.validateBSDDisk("disk 7"))
        XCTAssertFalse(PrivilegedCommand.validateBSDDisk("disk7 "))
        XCTAssertFalse(PrivilegedCommand.validateBSDDisk("disk٧"),
                       "non-ASCII digits are not a second spelling of disk7")
    }

    func testBSDSliceIdentifiersRequireTheSliceSuffix() {
        XCTAssertTrue(PrivilegedCommand.validateBSDSlice("disk7s1"))
        XCTAssertTrue(PrivilegedCommand.validateBSDSlice("disk0s2"))

        XCTAssertFalse(PrivilegedCommand.validateBSDSlice("disk7"))
        XCTAssertFalse(PrivilegedCommand.validateBSDSlice("/dev/disk7s1"))
        XCTAssertFalse(PrivilegedCommand.validateBSDSlice("disk7s"))
        XCTAssertFalse(PrivilegedCommand.validateBSDSlice("disks1"))
        XCTAssertFalse(PrivilegedCommand.validateBSDSlice("disk7s1s2"))
    }

    func testShellMetacharactersAreNeverDiskIdentifiers() {
        let hostile = [
            "disk7; reboot",
            "disk7 && reboot",
            "disk7 | cat /etc/passwd",
            "disk7$(id)",
            "disk7`id`",
            "disk7\nreboot",
            "disk7\t",
            "disk7'",
            "disk7\"",
            "disk7/../disk0",
            "../disk7",
            "/dev/disk7",
            ""
        ]
        for value in hostile {
            XCTAssertFalse(PrivilegedCommand.validateBSDDisk(value), value)
            XCTAssertFalse(PrivilegedCommand.validateBSDSlice(value), value)
        }
    }

    func testDiskCommandsProduceTheFixedArgumentVector() throws {
        XCTAssertEqual(try PrivilegedCommand.unmountDisk(bsdDisk: "disk7").arguments(),
                       ["/usr/sbin/diskutil", "unmountDisk", "/dev/disk7"])
        XCTAssertEqual(try PrivilegedCommand.verifyVolume(bsdSlice: "disk7s1").arguments(),
                       ["/usr/sbin/diskutil", "verifyVolume", "/dev/disk7s1"])
        XCTAssertEqual(try PrivilegedCommand.repairVolume(bsdSlice: "disk7s1").arguments(),
                       ["/usr/sbin/diskutil", "repairVolume", "/dev/disk7s1"])
    }

    func testInvalidDiskOrSliceThrowsBeforeAnArgumentVectorExists() {
        XCTAssertThrowsError(try PrivilegedCommand.unmountDisk(bsdDisk: "/dev/disk7").arguments()) { error in
            XCTAssertEqual(error as? PrivilegedCommandError, .invalidBSDDisk("/dev/disk7"))
        }
        // A whole-disk superfloppy volume is a valid verify/repair target;
        // the system disk by that spelling is refused by name.
        XCTAssertNoThrow(try PrivilegedCommand.repairVolume(bsdSlice: "disk7").arguments())
        XCTAssertThrowsError(try PrivilegedCommand.repairVolume(bsdSlice: "disk0").arguments()) { error in
            XCTAssertEqual(error as? PrivilegedCommandError, .refusedSystemDisk("disk0"))
        }
        XCTAssertThrowsError(try PrivilegedCommand.verifyVolume(bsdSlice: "disk7x").arguments()) { error in
            XCTAssertEqual(error as? PrivilegedCommandError, .invalidBSDSlice("disk7x"))
        }
    }

    func testRawImageReadsTheRawDeviceIntoAnImgFile() throws {
        let argv = try PrivilegedCommand
            .rawImageDisk(bsdDisk: "disk7",
                          destinationPath: "/tmp/denpod-disk7.img")
            .arguments()
        XCTAssertEqual(argv,
                       ["/bin/dd", "if=/dev/rdisk7",
                        "of=/tmp/denpod-disk7.img", "bs=1m"])
    }

    func testRawImageRefusesTraversalNetworkAndNonImageDestinations() {
        let refused = [
            "",
            "backup.dmg",
            "/tmp/../backup.img",
            "backup..img",
            "https://example.com/backup.img",
            "/tmp/backup.img\n"
        ]
        for path in refused {
            XCTAssertThrowsError(
                try PrivilegedCommand.rawImageDisk(bsdDisk: "disk7",
                                                   destinationPath: path).arguments(),
                path)
        }
    }

    func testDFUAcceptsOnlyTheThreeBootloaderExtensions() throws {
        for path in ["/tmp/denpod.dfu", "/tmp/denpod.bin", "/tmp/denpod.img"] {
            let argv = try PrivilegedCommand.dfuFlashBootloader(imagePath: path).arguments()
            XCTAssertTrue(PrivilegedCommand.dfuUtilCandidatePaths.contains(argv[0]),
                          "dfu-util resolves to a fixed candidate, got \(argv[0])")
            XCTAssertEqual(Array(argv.suffix(2)), ["-D", path])
        }
    }

    func testDFURefusesOtherFilesAndTraversal() {
        let refused = [
            "",
            "/tmp/denpod.dmg",
            "/tmp/../denpod.bin",
            "denpod..bin",
            "https://example.com/denpod.bin",
            "/tmp/denpod.bin\n"
        ]
        for path in refused {
            XCTAssertThrowsError(
                try PrivilegedCommand.dfuFlashBootloader(imagePath: path).arguments(),
                path)
        }
    }

    func testEjectDiskIsTheFixedVectorRefusesDiskZeroAndRunsUnprivileged() throws {
        XCTAssertEqual(try PrivilegedCommand.ejectDisk(bsdDisk: "disk7").arguments(),
                       ["/usr/sbin/diskutil", "eject", "/dev/disk7"])
        XCTAssertThrowsError(try PrivilegedCommand.ejectDisk(bsdDisk: "disk0").arguments()) { error in
            XCTAssertEqual(error as? PrivilegedCommandError, .refusedSystemDisk("disk0"))
        }
        XCTAssertFalse(DenPodHelperRunner.requiresElevation(subcommand: "eject"))
    }

    func testIPodBootloaderFlashesWithMks5lbootBlInstNeverSingle() throws {
        let argv = try PrivilegedCommand
            .dfuFlashBootloader(imagePath: "/tmp/bootloader-ipod6g.ipod").arguments()
        XCTAssertEqual(argv.count, 3)
        XCTAssertTrue(argv[0].hasSuffix("/mks5lboot"), argv[0])
        XCTAssertEqual(argv[1], "--bl-inst")
        XCTAssertEqual(argv[2], "/tmp/bootloader-ipod6g.ipod")
        XCTAssertFalse(argv.contains("--single"))
    }

    // MARK: - §7.6/§7.7: the store before anything happens

    func testStoreStartsEmptyAndIdle() {
        let store = CompanionStore()
        XCTAssertNil(store.monitor.connectedDevice)
        XCTAssertEqual(store.roomState, .idle)

        XCTAssertEqual(store.pendingCount, 0)
        XCTAssertTrue(store.pendingBreakdown.isEmpty)
        XCTAssertNil(store.overflowBytes)
        XCTAssertNil(store.currentPlan)

        XCTAssertTrue(store.stagedTracks.isEmpty)
        XCTAssertTrue(store.deviceSnapshot.entries.isEmpty)
        XCTAssertEqual(store.deviceSnapshot.freeBytes, 0)

        XCTAssertFalse(store.isSyncing)
        XCTAssertEqual(store.syncProgress, 0)
        XCTAssertTrue(store.lastFailures.isEmpty)
        XCTAssertFalse(store.interruptedResumeAvailable)
        XCTAssertNil(store.availableUpdate)
        XCTAssertNil(store.statusMessage)
    }

    func testStoreSettingsStartAtTheDocumentedDefaults() {
        let store = CompanionStore()
        XCTAssertEqual(store.accent, .terracotta)
        XCTAssertEqual(store.density, .compact)
        XCTAssertEqual(store.selectedSection, .albums)
        XCTAssertNil(store.selectedTrackID)
        XCTAssertTrue(store.showFormatAndBitrate)
        XCTAssertFalse(store.smartShuffling)
        XCTAssertFalse(store.scrobblingEnabled)
        XCTAssertEqual(store.backlightTimeoutSeconds, 15)
        XCTAssertEqual(store.backlightBrightness, .medium)
        XCTAssertEqual(store.sleepTimerMinutes, 0)
        XCTAssertEqual(store.batteryIconVisibility, .whenCharging)
        XCTAssertEqual(store.volume255, 200)
        XCTAssertFalse(store.volumeLimitEnabled)
        XCTAssertEqual(store.equalizerPreset, "Off")
        XCTAssertFalse(store.convertAllToAAC320)
    }

    func testConvertAllToAAC320IsOffAndCanBeTurnedOnAndOff() {
        let store = CompanionStore()
        XCTAssertFalse(store.convertAllToAAC320)
        store.convertAllToAAC320 = true
        XCTAssertTrue(store.convertAllToAAC320)
        store.convertAllToAAC320 = false
        XCTAssertFalse(store.convertAllToAAC320)
    }

    // MARK: - battery icon, preserved volume, monotonic timestamp

    func testPlayerChoicesAreIndependentAndSyncThroughStore() throws {
        let store = CompanionStore()
        store.applyDeviceSettings(DeviceSettings(playerLayout: .sleeve, progressStyle: .studio))
        XCTAssertFalse(store.settingsAndPlaylistsDirty)
        store.progressStyle = .waveform
        store.markSettingsChanged()
        XCTAssertTrue(store.settingsAndPlaylistsDirty)
        let saved = try DeviceSettings.decodeBinary(store.deviceSettings.encodeBinary())
        XCTAssertEqual(saved.playerLayout, .sleeve)
        XCTAssertEqual(saved.progressStyle, .waveform)
        store.applyDeviceSettings(saved)
        store.playerLayout = .besideCover
        store.markSettingsChanged()
        XCTAssertEqual(store.deviceSettings.playerLayout, .besideCover)
        XCTAssertEqual(store.deviceSettings.progressStyle, .waveform)
    }

    func testBatteryIconVisibilityRoundTripsThroughStoreAndMarksDirty() {
        let store = CompanionStore()
        XCTAssertEqual(store.batteryIconVisibility, .whenCharging)
        XCTAssertFalse(store.settingsAndPlaylistsDirty)

        store.batteryIconVisibility = .always
        store.markSettingsChanged()
        XCTAssertTrue(store.settingsAndPlaylistsDirty)
        XCTAssertEqual(store.deviceSettings.batteryIconVisibility, .always)
        XCTAssertEqual(store.deviceSettings.encodeBinary()[33],
                       DeviceSettings.BatteryIconVisibility.always.rawValue)

        store.applyDeviceSettings(DeviceSettings(batteryIconVisibility: .whenCharging))
        XCTAssertEqual(store.batteryIconVisibility, .whenCharging)
        XCTAssertFalse(store.settingsAndPlaylistsDirty)
    }

    func testVolume255IsPreservedInsteadOfResetToAConstant() {
        let store = CompanionStore()
        store.applyDeviceSettings(DeviceSettings(volume255: 73))
        XCTAssertEqual(store.volume255, 73)
        XCTAssertEqual(store.deviceSettings.volume255, 73)

        store.volume255 = 250
        XCTAssertEqual(store.deviceSettings.volume255, 250)
        XCTAssertEqual(store.deviceSettings.encodeBinary()[14], 250)
    }

    func testSettingsTimestampStrictlyIncreasesAndIsNeverZero() {
        let store = CompanionStore()
        store.markSettingsChanged()
        let first = store.deviceSettings.updatedUnixSeconds
        XCTAssertGreaterThan(first, 0)

        // Two marks inside one second still move strictly forwards.
        store.markSettingsChanged()
        let second = store.deviceSettings.updatedUnixSeconds
        XCTAssertGreaterThan(second, first)

        // A device timestamp in the future is a floor, never a step back.
        store.applyDeviceSettings(
            DeviceSettings(updatedUnixSeconds: 4_000_000_000))
        store.markSettingsChanged()
        XCTAssertGreaterThan(store.deviceSettings.updatedUnixSeconds, 4_000_000_000)
    }

    // MARK: - the snapshot gate (P0)

    private func tempDeviceDir(_ label: String) throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPod\(label)-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    private func connectedStore(to dir: URL, id: String = "mock-gate") -> (CompanionStore, DeviceMonitor) {
        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor, secretStore: InMemorySecretStore())
        store.updateFeedURL = ""
        let device = ConnectedDevice(
            id: id, name: "DenPod Classic", mountURL: dir, bsdDisk: "disk99",
            totalBytes: 100_000_000, freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 1, failureCode: nil)
        monitor.setDevicesForTesting(connected: device, attached: nil)
        return (store, monitor)
    }

    func testSnapshotIsNotLoadedUntilTheDeviceHasBeenRead() async throws {
        let dir = try tempDeviceDir("Gate")
        defer { try? FileManager.default.removeItem(at: dir) }
        let (store, _) = connectedStore(to: dir)

        XCTAssertNil(store.snapshotLoadedDeviceID)
        XCTAssertFalse(store.isSnapshotLoaded)

        await store.refreshFromDevice()
        XCTAssertEqual(store.snapshotLoadedDeviceID, "mock-gate")
        XCTAssertTrue(store.isSnapshotLoaded)
    }

    /// A settings-only sync asked before the first read finishes must load
    /// the snapshot first: the device's index record and playlists survive,
    /// and the pending settings (battery icon) are written.
    func testSettingsOnlySyncBeforeFirstReadPreservesIndexAndPlaylists() async throws {
        let dir = try tempDeviceDir("GateSync")
        defer { try? FileManager.default.removeItem(at: dir) }
        let music = dir.appendingPathComponent("Music/Existing.flac")
        try FileManager.default.createDirectory(
            at: music.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data("existing-device-track".utf8).write(to: music)
        let kept = DenPodIndexTrack(
            contentHash: try ContentHash.of(fileAt: music),
            path: "Music/Existing.flac", artist: "Kept Artist",
            album: "Album", title: "Existing",
            lengthBytes: 21, durationMilliseconds: 1000,
            track: 1, disc: 1, year: 2000, format: .flac, bitrateKilobits: 1000)
        let indexURL = dir.appendingPathComponent(DenPodIndexWriter.fileName)
        _ = try DenPodIndexWriter.write([kept], to: indexURL)
        try PlaylistDirectory.sync(
            [DenPodPlaylist(name: "On Device",
                            trackPaths: ["Music/Existing.flac"])], to: dir)

        let (store, _) = connectedStore(to: dir, id: "mock-gate-sync")
        XCTAssertFalse(store.isSnapshotLoaded)
        store.batteryIconVisibility = .always
        store.markSettingsChanged()

        await store.startSync()

        XCTAssertTrue(store.isSnapshotLoaded)
        let records = try DenPodIndexWriter.readTracks(at: indexURL)
        XCTAssertEqual(records.count, 1, "the index was not emptied")
        XCTAssertEqual(records.first?.artist, "Kept Artist")
        XCTAssertEqual(try PlaylistDirectory.readAll(from: dir).map(\.name),
                       ["On Device"], "the device playlist was not deleted")
        XCTAssertEqual(try DeviceSettingsStore.read(from: dir)?.batteryIconVisibility,
                       .always)
        XCTAssertTrue(FileManager.default.fileExists(atPath: music.path))
    }

    /// The write-side guard of the same gate: an index behind a snapshot
    /// that read no entries is never overwritten with zero records — when
    /// the read was NOT clean (`readWasClean == false`), because then the
    /// empty snapshot may simply be a failed read of a full volume.
    func testIndexGuardRefusesToOverwriteNonEmptyIndexWithZeroRecords() async throws {
        let dir = try tempDeviceDir("GateZero")
        defer { try? FileManager.default.removeItem(at: dir) }
        let indexURL = dir.appendingPathComponent(DenPodIndexWriter.fileName)
        let kept = DenPodIndexTrack(
            contentHash: ContentHash(String(repeating: "ab", count: 32))!,
            path: "Music/Gone.flac", artist: "Kept Artist", album: "Album",
            title: "Gone", lengthBytes: 10, format: .flac)
        _ = try DenPodIndexWriter.write([kept], to: indexURL)
        let indexBefore = try Data(contentsOf: indexURL)

        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor,
                                   secretStore: InMemorySecretStore())
        store.updateFeedURL = ""
        monitor.setSnapshotForTesting(DeviceSnapshot(
            entries: [], freeBytes: 50_000_000, readWasClean: false))
        monitor.setDevicesForTesting(connected: ConnectedDevice(
            id: "mock-gate-zero", name: "DenPod Classic", mountURL: dir,
            bsdDisk: "disk99", totalBytes: 100_000_000,
            freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 1, failureCode: nil), attached: nil)
        store.markSettingsChanged()
        await store.startSync()

        XCTAssertEqual(try Data(contentsOf: indexURL), indexBefore,
                       "the non-empty index is preserved byte for byte")
        XCTAssertTrue(store.statusMessage?.contains("could not be written") ?? false,
                      store.statusMessage ?? "nil")
    }

    /// The other half of the guard: a CLEAN empty read is a genuinely
    /// empty device, and repairing its index down to zero records is
    /// allowed — the refusal above is only for unclean reads.
    func testIndexGuardAllowsEmptyRepairAfterCleanEmptyRead() async throws {
        let dir = try tempDeviceDir("GateZeroClean")
        defer { try? FileManager.default.removeItem(at: dir) }
        let indexURL = dir.appendingPathComponent(DenPodIndexWriter.fileName)
        let kept = DenPodIndexTrack(
            contentHash: ContentHash(String(repeating: "ab", count: 32))!,
            path: "Music/Gone.flac", artist: "Kept Artist", album: "Album",
            title: "Gone", lengthBytes: 10, format: .flac)
        _ = try DenPodIndexWriter.write([kept], to: indexURL)

        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor,
                                   secretStore: InMemorySecretStore())
        store.updateFeedURL = ""
        monitor.setSnapshotForTesting(DeviceSnapshot(
            entries: [], freeBytes: 50_000_000, readWasClean: true))
        monitor.setDevicesForTesting(connected: ConnectedDevice(
            id: "mock-gate-zero-clean", name: "DenPod Classic", mountURL: dir,
            bsdDisk: "disk99", totalBytes: 100_000_000,
            freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 1, failureCode: nil), attached: nil)
        store.markSettingsChanged()
        await store.startSync()

        let records = try DenPodIndexWriter.readTracks(at: indexURL)
        XCTAssertTrue(records.isEmpty,
                      "a clean empty read repairs the index to zero records")
        XCTAssertFalse(store.statusMessage?.contains("could not be written")
                       ?? true, store.statusMessage ?? "nil")
    }

    /// `readWasClean` on the real walk: a readable empty volume is clean,
    /// a mount that cannot be listed at all is not — the two facts an
    /// empty entry list cannot tell apart on its own.
    func testSnapshotReadWasCleanReflectsWhetherTheVolumeCouldBeRead() async throws {
        let dir = try tempDeviceDir("CleanRead")
        defer { try? FileManager.default.removeItem(at: dir) }
        func device(at url: URL, id: String) -> ConnectedDevice {
            ConnectedDevice(
                id: id, name: "DenPod Classic", mountURL: url,
                bsdDisk: "disk99", totalBytes: 100_000_000,
                freeBytes: 50_000_000,
                version: DenPodVersion(major: 0, minor: 1, patch: 0),
                bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
                boardID: 1, failureCode: nil)
        }
        let monitor = DeviceMonitor()

        let readable = await monitor.readDeviceSnapshot(
            from: device(at: dir, id: "mock-clean"))
        XCTAssertTrue(readable.readWasClean)
        XCTAssertTrue(readable.entries.isEmpty)

        let missing = dir.appendingPathComponent("no-such-volume",
                                                 isDirectory: true)
        let unreadable = await monitor.readDeviceSnapshot(
            from: device(at: missing, id: "mock-unclean"))
        XCTAssertFalse(unreadable.readWasClean)
        XCTAssertTrue(unreadable.entries.isEmpty)
    }

    // MARK: - strict device reads (COMP-01/COMP-03)

    /// A corrupt playlist on the device blocks the load: playlists stay
    /// exactly as they were locally, the snapshot is not marked loaded,
    /// and the status says why — instead of syncing an empty list over
    /// the device's playlists.
    func testCorruptPlaylistBlocksLoadAndLeavesPlaylistsUntouched() async throws {
        let dir = try tempDeviceDir("CorruptPlaylist")
        defer { try? FileManager.default.removeItem(at: dir) }
        try PlaylistDirectory.sync(
            [DenPodPlaylist(name: "On Device",
                            trackPaths: ["Music/a.flac"])], to: dir)
        try FileManager.default.createDirectory(
            at: PlaylistDirectory.directoryURL(for: dir)
                .appendingPathComponent("Broken.m3u"),
            withIntermediateDirectories: true)

        let (store, _) = connectedStore(to: dir, id: "mock-corrupt-playlist")
        store.playlists = [DenPodPlaylist(name: "Local",
                                          trackPaths: ["Music/x.flac"])]
        await store.refreshFromDevice()

        XCTAssertFalse(store.isSnapshotLoaded)
        XCTAssertNil(store.snapshotLoadedDeviceID)
        XCTAssertEqual(store.playlists.map(\.name), ["Local"],
                       "the local playlist list is untouched")
        XCTAssertTrue(store.statusMessage?
            .contains("could not be read") ?? false,
            store.statusMessage ?? "nil")
    }

    /// The same strictness for settings: both siblings corrupt is a read
    /// failure with the same blocked outcome, not defaults.
    func testCorruptSettingsBlockLoad() async throws {
        let dir = try tempDeviceDir("CorruptSettings")
        defer { try? FileManager.default.removeItem(at: dir) }
        try DeviceSettingsStore.write(
            DeviceSettings(batteryIconVisibility: .always), to: dir)
        try Data("garbage".utf8).write(
            to: DeviceSettingsStore.binaryURL(for: dir))
        try Data("garbage".utf8).write(
            to: DeviceSettingsStore.jsonURL(for: dir))

        let (store, _) = connectedStore(to: dir, id: "mock-corrupt-settings")
        await store.refreshFromDevice()

        XCTAssertFalse(store.isSnapshotLoaded)
        XCTAssertTrue(store.statusMessage?
            .contains("could not be read") ?? false,
            store.statusMessage ?? "nil")
    }

    /// An edit made BEFORE the read survives hydration for its field,
    /// while untouched fields take the device's values — and the store
    /// stays dirty for the edited ones.
    func testSettingsEditBeforeReadSurvivesHydrationPerField() async throws {
        let dir = try tempDeviceDir("DirtyBefore")
        defer { try? FileManager.default.removeItem(at: dir) }
        try DeviceSettingsStore.write(DeviceSettings(
            accentIndex: 1, volume255: 73, albumViewList: true,
            updatedUnixSeconds: 12_345,
            batteryIconVisibility: .whenCharging), to: dir)

        let (store, _) = connectedStore(to: dir, id: "mock-dirty-before")
        store.batteryIconVisibility = .always
        store.accent = .red
        store.markSettingsChanged()

        await store.refreshFromDevice()

        XCTAssertTrue(store.isSnapshotLoaded)
        XCTAssertEqual(store.batteryIconVisibility, .always,
                       "the pre-read edit wins for its field")
        XCTAssertEqual(store.accent, .red)
        XCTAssertEqual(store.volume255, 73, "untouched fields hydrate")
        XCTAssertTrue(store.albumViewList)
        XCTAssertTrue(store.settingsAndPlaylistsDirty)
    }

    /// No edits: hydration is total and the store ends clean.
    func testCleanHydrationAppliesEveryFieldAndClearsDirty() async throws {
        let dir = try tempDeviceDir("CleanHydrate")
        defer { try? FileManager.default.removeItem(at: dir) }
        try DeviceSettingsStore.write(DeviceSettings(
            accentIndex: 1, volume255: 73, albumViewList: true,
            updatedUnixSeconds: 12_345,
            batteryIconVisibility: .always), to: dir)

        let (store, _) = connectedStore(to: dir, id: "mock-clean-hydrate")
        await store.refreshFromDevice()

        XCTAssertTrue(store.isSnapshotLoaded)
        XCTAssertEqual(store.accent, .blue)
        XCTAssertEqual(store.batteryIconVisibility, .always)
        XCTAssertEqual(store.volume255, 73)
        XCTAssertTrue(store.albumViewList)
        XCTAssertFalse(store.settingsAndPlaylistsDirty)
    }

    /// An edit made DURING "Reading device…" (the snapshot read held open
    /// by the test delay hook) likewise survives: the dirty bitset is
    /// captured before the first await and re-consulted after it.
    func testSettingsEditDuringReadSurvivesHydrationPerField() async throws {
        let dir = try tempDeviceDir("DirtyDuring")
        defer { try? FileManager.default.removeItem(at: dir) }
        try DeviceSettingsStore.write(DeviceSettings(
            volume255: 73, updatedUnixSeconds: 12_345,
            batteryIconVisibility: .whenCharging), to: dir)

        let (store, monitor) = connectedStore(to: dir, id: "mock-dirty-during")
        monitor.snapshotDelayForTesting = 0.6
        let refresh = Task { @MainActor in
            await store.refreshFromDevice()
        }
        try await Task.sleep(nanoseconds: 150_000_000)
        store.batteryIconVisibility = .always
        store.markSettingsChanged()
        await refresh.value

        XCTAssertTrue(store.isSnapshotLoaded)
        XCTAssertEqual(store.batteryIconVisibility, .always,
                       "the mid-read edit wins for its field")
        XCTAssertEqual(store.volume255, 73, "untouched fields still hydrate")
        XCTAssertTrue(store.settingsAndPlaylistsDirty)
    }

    /// The pickers disable ONLY while a device is connected and not yet
    /// read: disconnected editing stays allowed (and dirty-tracked).
    func testSettingsEditingDisabledOnlyWhileConnectedAndNotLoaded() async throws {
        let disconnected = CompanionStore(
            monitor: DeviceMonitor(), secretStore: InMemorySecretStore())
        XCTAssertFalse(disconnected.settingsEditingDisabled)

        let dir = try tempDeviceDir("EditingDisabled")
        defer { try? FileManager.default.removeItem(at: dir) }
        let (store, _) = connectedStore(to: dir, id: "mock-editing-disabled")
        XCTAssertTrue(store.settingsEditingDisabled)

        await store.refreshFromDevice()
        XCTAssertTrue(store.isSnapshotLoaded)
        XCTAssertFalse(store.settingsEditingDisabled)
    }

    // MARK: - inspected device codec (COMP-02)

    /// The codec inspected from the device file wins over the blanket
    /// toggle and over the Mac source; only with no inspection does the
    /// blanket inference apply.
    func testResolvedIndexFormatPrefersInspectedDeviceCodec() {
        let hash = ContentHash(String(repeating: "d", count: 64))!
        let track = Track(contentHash: hash, path: "Music/Song.bin",
                          bytes: 1, format: .flac, sampleRate: 44_100,
                          bitDepth: 16)
        for ext in ["m4a", "m4b", "mp4"] {
            XCTAssertEqual(
                CompanionStore.resolvedIndexFormat(
                    for: track, entryPath: "Music/Song.\(ext)",
                    blanketAAC320: true, deviceFormat: .alac),
                .alac, ext)
            XCTAssertEqual(
                CompanionStore.resolvedIndexFormat(
                    for: track, entryPath: "Music/Song.\(ext)",
                    blanketAAC320: true, deviceFormat: nil),
                .aacLC, "\(ext) fallback keeps the blanket inference")
        }
        XCTAssertEqual(
            CompanionStore.resolvedIndexFormat(
                for: track, entryPath: "Music/Song.m4a",
                blanketAAC320: true, deviceFormat: .aacLC),
            .aacLC)
        XCTAssertEqual(
            CompanionStore.unknownIndexFormat(
                entryPath: "Music/Song.m4a", deviceFormat: .alac),
            .alac)
        XCTAssertEqual(
            CompanionStore.unknownIndexFormat(
                entryPath: "Music/Song.m4a", deviceFormat: nil),
            .aacLC)
        XCTAssertEqual(
            CompanionStore.unknownIndexFormat(
                entryPath: "Music/Song.flac", deviceFormat: nil),
            .flac)
    }

    // MARK: - persisted sync identities (COMP-05)

    /// A persisted identity map merges on load (before the snapshot's
    /// identities are corrected), prunes hashes no longer on the device,
    /// and makes `destinationPath` dedup a reduced file against its
    /// source across sessions.
    func testPersistedSyncIdentitiesMergePruneAndDedup() async throws {
        let dir = try tempDeviceDir("Identities")
        defer { try? FileManager.default.removeItem(at: dir) }
        let deviceFile = dir.appendingPathComponent("Music/Song.flac")
        try FileManager.default.createDirectory(
            at: deviceFile.deletingLastPathComponent(),
            withIntermediateDirectories: true)
        try Data("device-reduced-bytes".utf8).write(to: deviceFile)
        let deviceHash = try ContentHash.of(fileAt: deviceFile)

        let libraryDir = dir.appendingPathComponent("library", isDirectory: true)
        let sourceDir = libraryDir.appendingPathComponent("other",
                                                          isDirectory: true)
        try FileManager.default.createDirectory(
            at: sourceDir, withIntermediateDirectories: true)
        let sourceFile = sourceDir.appendingPathComponent("Song.flac")
        try Data("source-bytes".utf8).write(to: sourceFile)
        let sourceHash = try ContentHash.of(fileAt: sourceFile)
        let staleHash = try ContentHash.of(
            fileAt: {
                let f = libraryDir.appendingPathComponent("gone.flac")
                try Data("gone".utf8).write(to: f)
                return f
            }())

        try FileManager.default.createDirectory(
            at: DeviceSettingsStore.directoryURL(for: dir),
            withIntermediateDirectories: true)
        let persisted: [String: String] = [
            deviceHash.hex: sourceHash.hex,
            staleHash.hex: sourceHash.hex,
        ]
        try JSONEncoder().encode(persisted).write(
            to: CompanionStore.syncIdentitiesURL(for: dir))

        let (store, _) = connectedStore(to: dir, id: "mock-identities")
        await store.refreshFromDevice()

        XCTAssertTrue(store.isSnapshotLoaded)
        XCTAssertEqual(store.deviceSnapshot.entries.first?.sourceHash,
                       sourceHash,
                       "the persisted identity corrects the snapshot entry")
        XCTAssertEqual(store.sourceHashByDeviceHash,
                       [deviceHash: sourceHash],
                       "the stale persisted entry is pruned")

        await store.addFiles(urls: [sourceFile], kind: .music)
        XCTAssertEqual(store.stagedTracks.map(\.path), ["Music/Song.flac"],
                       "cross-session dedup recognises the reduced file")
    }

    /// Writing a file records its device->source pair in
    /// `.denpod/sync-identities.json` immediately, so the next session
    /// merges it instead of re-transferring.
    func testSyncPersistsSyncIdentities() async throws {
        let dir = try tempDeviceDir("PersistIdentities")
        defer { try? FileManager.default.removeItem(at: dir) }
        let libraryDir = dir.appendingPathComponent("library", isDirectory: true)
        try FileManager.default.createDirectory(
            at: libraryDir, withIntermediateDirectories: true)
        let song = libraryDir.appendingPathComponent("Song.flac")
        let bytes = Data("persisted-sync-bytes".utf8)
        try bytes.write(to: song)
        let songHash = try ContentHash.of(fileAt: song)

        let (store, _) = connectedStore(to: dir, id: "mock-persist-identities")
        await store.refreshFromDevice()
        await store.addFiles(urls: [song], kind: .music)
        await store.startSync()

        XCTAssertTrue(FileManager.default.fileExists(
            atPath: CompanionStore.syncIdentitiesURL(for: dir).path))
        XCTAssertEqual(CompanionStore.loadSyncIdentities(from: dir),
                       [songHash: songHash],
                       "a plain copy persists device hash -> its source")
    }

    /// Interrupted-sync temporaries planted on the volume are gone after
    /// the next sync starts (the sweep at sync start).
    func testSyncSweepsStaleTemporariesAtStart() async throws {
        let dir = try tempDeviceDir("SweepAtSync")
        defer { try? FileManager.default.removeItem(at: dir) }
        let staleRoot = dir.appendingPathComponent(
            ".denpod-tmp-\(UUID().uuidString)")
        try Data("stale".utf8).write(to: staleRoot)
        let staleMusic = dir.appendingPathComponent(
            "Music/.denpod-index-\(UUID().uuidString).tmp")
        try FileManager.default.createDirectory(
            at: staleMusic.deletingLastPathComponent(),
            withIntermediateDirectories: true)
        try Data("stale".utf8).write(to: staleMusic)

        let libraryDir = dir.appendingPathComponent("library", isDirectory: true)
        try FileManager.default.createDirectory(
            at: libraryDir, withIntermediateDirectories: true)
        let song = libraryDir.appendingPathComponent("Song.flac")
        try Data("sweep-sync-bytes".utf8).write(to: song)

        let (store, _) = connectedStore(to: dir, id: "mock-sweep-sync")
        await store.refreshFromDevice()
        await store.addFiles(urls: [song], kind: .music)
        await store.startSync()

        XCTAssertFalse(FileManager.default.fileExists(atPath: staleRoot.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: staleMusic.path))
        XCTAssertTrue(FileManager.default.fileExists(
            atPath: dir.appendingPathComponent("Music/Song.flac").path))
    }

    // MARK: - cross-session dedup and blanket AAC destinations

    func testDestinationDedupsAgainstDeviceSnapshotAcrossSessions() async throws {
        let dir = try tempDeviceDir("Dedup")
        defer { try? FileManager.default.removeItem(at: dir) }
        let deviceFile = dir.appendingPathComponent("Music/Song.flac")
        try FileManager.default.createDirectory(
            at: deviceFile.deletingLastPathComponent(), withIntermediateDirectories: true)
        let deviceBytes = Data("device bytes one".utf8)
        try deviceBytes.write(to: deviceFile)

        let libraryDir = dir.appendingPathComponent("library", isDirectory: true)
        try FileManager.default.createDirectory(at: libraryDir, withIntermediateDirectories: true)
        let different = libraryDir.appendingPathComponent("Song.flac")
        try Data("different bytes entirely".utf8).write(to: different)
        let sameDir = libraryDir.appendingPathComponent("other", isDirectory: true)
        try FileManager.default.createDirectory(at: sameDir, withIntermediateDirectories: true)
        let same = sameDir.appendingPathComponent("Song.flac")
        try deviceBytes.write(to: same)

        let (store, _) = connectedStore(to: dir, id: "mock-dedup")
        await store.refreshFromDevice()
        XCTAssertTrue(store.isSnapshotLoaded)
        XCTAssertEqual(store.deviceSnapshot.entries.map(\.path), ["Music/Song.flac"])

        await store.addFiles(urls: [different], kind: .music)
        XCTAssertEqual(store.stagedTracks.map(\.path), ["Music/Song 2.flac"],
                       "a different file takes the next free name, not the device's")

        await store.addFiles(urls: [same], kind: .music)
        XCTAssertEqual(store.stagedTracks.map(\.path),
                       ["Music/Song 2.flac", "Music/Song.flac"],
                       "the device's own content keeps its path")
    }

    func testBlanketAACDestinationExtensionAndIndexFormat() async throws {
        let hash = ContentHash(String(repeating: "d", count: 64))!
        for format in [AudioFormat.flac, .wav, .aiff, .mp3, .alac] {
            let track = Track(contentHash: hash, path: "Music/Song.bin",
                              bytes: 1, format: format, sampleRate: 44_100,
                              bitDepth: 16)
            XCTAssertEqual(
                CompanionStore.plannedDestinationExtension(
                    for: "bin", kind: .music, format: format,
                    blanketAAC320: true),
                "m4a", format.name)
            let resolved = CompanionStore.resolvedIndexFormat(
                for: track, entryPath: "Music/Song.m4a", blanketAAC320: true)
            XCTAssertEqual(resolved, .aacLC, format.name)
            XCTAssertEqual(DenPodIndexWriter.formatByte(resolved), 6, format.name)
        }
        // Games are not audio and are never rewritten.
        XCTAssertEqual(
            CompanionStore.plannedDestinationExtension(
                for: "gb", kind: .games, format: .flac, blanketAAC320: true),
            "gb")

        let dir = try tempDeviceDir("BlanketDest")
        defer { try? FileManager.default.removeItem(at: dir) }
        let flac = dir.appendingPathComponent("Tone.flac")
        try Data("flac".utf8).write(to: flac)
        let mp3 = dir.appendingPathComponent("Tune.mp3")
        try Data("mp3".utf8).write(to: mp3)
        let store = CompanionStore(monitor: DeviceMonitor(),
                                   secretStore: InMemorySecretStore())
        store.convertAllToAAC320 = true
        await store.addFiles(urls: [flac, mp3], kind: .music)
        XCTAssertEqual(store.stagedTracks.map(\.path),
                       ["Music/Tone.m4a", "Music/Tune.m4a"])
    }

    /// A non-native-rate MP3 (MPEG-2/2.5, the podcast file) converts to
    /// AAC-LC at sync: staging names it `.m4a`, and the index fallback —
    /// with no inspection of the device file available — must still say
    /// AAC-LC (byte 6), never the source's MP3. A native-rate MP3 keeps
    /// its extension and its MP3 record, and games are never rewritten.
    func testLowRateMP3DestinationExtensionAndIndexFormat() {
        let hash = ContentHash(String(repeating: "e", count: 64))!
        for rate in [UInt32(22_050), 24_000, 16_000] {
            XCTAssertEqual(
                CompanionStore.plannedDestinationExtension(
                    for: "mp3", kind: .podcasts, format: .mp3,
                    sampleRate: rate),
                "m4a", "\(rate) Hz")

            let track = Track(contentHash: hash, path: "Podcasts/Episode.mp3",
                              bytes: 1, format: .mp3, sampleRate: rate,
                              bitDepth: 16, kind: .podcasts)
            let resolved = CompanionStore.resolvedIndexFormat(
                for: track, entryPath: "Podcasts/Episode.m4a")
            XCTAssertEqual(resolved, .aacLC, "\(rate) Hz")
            XCTAssertEqual(DenPodIndexWriter.formatByte(resolved), 6,
                           "\(rate) Hz")
        }
        for rate in [UInt32(32_000), 44_100, 48_000] {
            XCTAssertEqual(
                CompanionStore.plannedDestinationExtension(
                    for: "mp3", kind: .music, format: .mp3,
                    sampleRate: rate),
                "mp3", "\(rate) Hz")

            let track = Track(contentHash: hash, path: "Music/Song.mp3",
                              bytes: 1, format: .mp3, sampleRate: rate,
                              bitDepth: 16)
            let resolved = CompanionStore.resolvedIndexFormat(
                for: track, entryPath: "Music/Song.mp3")
            XCTAssertEqual(resolved, .mp3, "\(rate) Hz")
            XCTAssertEqual(DenPodIndexWriter.formatByte(resolved), 5,
                           "\(rate) Hz")
        }
        XCTAssertEqual(
            CompanionStore.plannedDestinationExtension(
                for: "mp3", kind: .games, format: .mp3,
                sampleRate: 22_050),
            "mp3")
    }

    // MARK: - refusals surfaced, never a silent "up to date"

    func testRefusalNoteIsEmptyWithoutRefusalsAndNamesThemWith() {
        XCTAssertEqual(CompanionStore.refusalNote(for: []), "")
        let note = CompanionStore.refusalNote(for: [
            .caseOnlyRename(heldPath: "Music/Track.flac", path: "Music/track.flac"),
        ])
        XCTAssertTrue(note.contains("1 item was not planned"), note)
        XCTAssertTrue(note.contains("Music/track.flac"), note)
        XCTAssertTrue(note.contains("Music/Track.flac"), note)
    }

    func testCaseOnlyRefusalReachesStatusMessageAfterSync() async throws {
        let dir = try tempDeviceDir("Refusal")
        defer { try? FileManager.default.removeItem(at: dir) }
        let held = dir.appendingPathComponent("Music/Track.flac")
        try FileManager.default.createDirectory(
            at: held.deletingLastPathComponent(), withIntermediateDirectories: true)
        let content = Data("held-content".utf8)
        try content.write(to: held)

        let (store, _) = connectedStore(to: dir, id: "mock-refusal")
        await store.refreshFromDevice()

        let libraryDir = dir.appendingPathComponent("library", isDirectory: true)
        try FileManager.default.createDirectory(at: libraryDir, withIntermediateDirectories: true)
        let staged = libraryDir.appendingPathComponent("track.flac")
        try content.write(to: staged)
        await store.addFiles(urls: [staged], kind: .music)

        XCTAssertEqual(store.planRefusals,
                       [.caseOnlyRename(heldPath: "Music/Track.flac",
                                        path: "Music/track.flac")])

        await store.startSync()
        let message = try XCTUnwrap(store.statusMessage)
        XCTAssertTrue(message.contains("not planned"), message)
        XCTAssertTrue(message.contains("Music/track.flac"), message)
        XCTAssertNotEqual(message, "Sync complete.")
        XCTAssertNotEqual(message, "Up to date")
    }

    // MARK: - symlinks, NFD destinations, hash-verified reuse, album artist

    func testSymlinkToRegularAudioStagesAndDanglingDoesNot() async throws {
        let dir = try tempDeviceDir("Symlink")
        defer { try? FileManager.default.removeItem(at: dir) }
        let target = dir.appendingPathComponent("real/tone.flac")
        try FileManager.default.createDirectory(
            at: target.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data("linked-bytes".utf8).write(to: target)
        let link = dir.appendingPathComponent("tone-link.flac")
        try FileManager.default.createSymbolicLink(at: link, withDestinationURL: target)
        let dangling = dir.appendingPathComponent("gone.flac")
        try FileManager.default.createSymbolicLink(
            at: dangling,
            withDestinationURL: dir.appendingPathComponent("missing.flac"))

        let store = CompanionStore(monitor: DeviceMonitor(),
                                   secretStore: InMemorySecretStore())
        await store.addFiles(urls: [link], kind: .music)
        XCTAssertEqual(store.stagedTracks.map(\.path), ["Music/tone-link.flac"])

        await store.addFiles(urls: [dangling], kind: .music)
        XCTAssertEqual(store.stagedTracks.count, 1,
                       "a link resolving to nothing stages nothing")
    }

    func testStagedDestinationPathIsNFD() async throws {
        let dir = try tempDeviceDir("NFD")
        defer { try? FileManager.default.removeItem(at: dir) }
        let file = dir.appendingPathComponent("Café.flac")
        try Data("accented".utf8).write(to: file)

        let store = CompanionStore(monitor: DeviceMonitor(),
                                   secretStore: InMemorySecretStore())
        await store.addFiles(urls: [file], kind: .music)

        let path = try XCTUnwrap(store.stagedTracks.first?.path)
        XCTAssertEqual(Array(path.utf8),
                       Array("Music/Café.flac"
                           .decomposedStringWithCanonicalMapping.utf8))
    }

    func testPreviousIndexRecordReusedOnlyWhenHashStillMatches() async throws {
        let dir = try tempDeviceDir("Reuse")
        defer { try? FileManager.default.removeItem(at: dir) }
        let deviceFile = dir.appendingPathComponent("Music/Track.flac")
        try FileManager.default.createDirectory(
            at: deviceFile.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data("track-bytes-one".utf8).write(to: deviceFile)
        let indexURL = dir.appendingPathComponent(DenPodIndexWriter.fileName)
        let kept = DenPodIndexTrack(
            contentHash: try ContentHash.of(fileAt: deviceFile),
            path: "Music/Track.flac", artist: "Kept Artist", album: "Album",
            title: "Kept Title", lengthBytes: 15, durationMilliseconds: 1000,
            track: 1, disc: 1, year: 2000, format: .flac, bitrateKilobits: 1000)
        _ = try DenPodIndexWriter.write([kept], to: indexURL)

        let (store, _) = connectedStore(to: dir, id: "mock-reuse")
        await store.refreshFromDevice()
        store.markSettingsChanged()
        await store.startSync()
        var records = try DenPodIndexWriter.readTracks(at: indexURL)
        XCTAssertEqual(records.first?.artist, "Kept Artist",
                       "the same bytes keep their record")

        // The file is replaced behind the companion's back: its hash no
        // longer matches the kept record, so the old tags are not inherited.
        try Data("track-bytes-two-changed".utf8).write(to: deviceFile)
        await store.refreshFromDevice()
        store.markSettingsChanged()
        await store.startSync()
        records = try DenPodIndexWriter.readTracks(at: indexURL)
        XCTAssertEqual(records.count, 1)
        XCTAssertEqual(records.first?.artist, "")
        XCTAssertEqual(records.first?.title, "")
    }

    func testAlbumArtistWinsInWrittenIndexRecord() async throws {
        func id3(frames: [(String, String)]) -> Data {
            var body: [UInt8] = []
            for (id, text) in frames {
                let payload = [UInt8(3)] + Array(text.utf8)
                body += Array(id.utf8)
                body += [0, 0, 0, UInt8(payload.count), 0, 0]
                body += payload
            }
            let size = body.count
            let header: [UInt8] = [0x49, 0x44, 0x33, 3, 0, 0,
                                   UInt8((size >> 21) & 0x7F), UInt8((size >> 14) & 0x7F),
                                   UInt8((size >> 7) & 0x7F), UInt8(size & 0x7F)]
            return Data(header + body) + Data("fake-audio".utf8)
        }

        let dir = try tempDeviceDir("AlbumArtist")
        defer { try? FileManager.default.removeItem(at: dir) }
        let song = dir.appendingPathComponent("Song.mp3")
        try id3(frames: [("TPE1", "Track Artist"),
                         ("TPE2", "Album Artist")]).write(to: song)

        let deviceDir = dir.appendingPathComponent("device", isDirectory: true)
        try FileManager.default.createDirectory(at: deviceDir, withIntermediateDirectories: true)
        let (store, _) = connectedStore(to: deviceDir, id: "mock-album-artist")
        await store.refreshFromDevice()
        await store.addFiles(urls: [song], kind: .music)
        await store.startSync()

        let records = try DenPodIndexWriter.readTracks(
            at: deviceDir.appendingPathComponent(DenPodIndexWriter.fileName))
        XCTAssertEqual(records.first?.artist, "Album Artist",
                       "the album artist is the record's artist when the file names one")
    }

    func testPendingCountIsThePlansCountAndZeroWithoutOne() {
        let store = CompanionStore()
        XCTAssertNil(store.currentPlan)
        XCTAssertEqual(store.pendingCount, 0)
        XCTAssertTrue(store.pendingBreakdown.isEmpty)
    }

    func testDefaultUpdateFeedIsTheGitHubLatestReleaseManifest() throws {
        let feed = CompanionStore.defaultUpdateFeedURL
        XCTAssertFalse(feed.isEmpty)
        let url = try XCTUnwrap(URL(string: feed))
        XCTAssertEqual(url.scheme, "https")
        XCTAssertEqual(url.host, "github.com")
        XCTAssertEqual(url.path,
                       "/deandromi/DenPod/releases/latest/download/denpod-update-manifest")
    }

    func testStoreSettingsEQAndPlaylistsSyncToVolumeAndServiceModeGuardsWrites() async throws {
        struct MockServiceTransport: ServiceModeTransport {
            func queryStatus() async throws -> ServiceModeStatus {
                ServiceModeStatus(isReadOnly: true, canUnlock: true, unlockedOnce: false, refusalCode: 7)
            }
            func requestWriteUnlock() async throws -> ServiceModeStatus {
                ServiceModeStatus(isReadOnly: false, canUnlock: true, unlockedOnce: true, refusalCode: 0)
            }
            func relock() async throws -> ServiceModeStatus {
                ServiceModeStatus(isReadOnly: true, canUnlock: true, unlockedOnce: true, refusalCode: 0)
            }
        }

        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor, serviceModeTransport: MockServiceTransport())
        // No network in a unit test: the empty URL keeps checkForUpdates offline.
        store.updateFeedURL = ""

        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodStoreSync-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let serviceDevice = ConnectedDevice(
            id: "mock-disk",
            name: "DenPod Service",
            mountURL: dir,
            bsdDisk: "disk99",
            totalBytes: 100_000_000,
            freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 1,
            failureCode: nil,
            isServiceMode: true
        )
        monitor.setDevicesForTesting(connected: serviceDevice, attached: nil)
        await store.refreshFromDevice()
        // Service status is queried on explicit action only, never polled
        // by a device refresh (it elevates through osascript).
        await store.refreshServiceModeStatus()

        XCTAssertTrue(store.isServiceMode)
        XCTAssertTrue(store.serviceModeReadOnly)
        XCTAssertEqual(store.serviceRefusalCode, 7)

        store.accent = .blue
        store.backlightBrightness = .high
        store.sleepTimerMinutes = 45
        store.setEQBand(2, decibels: 6)
        store.addPlaylist(name: "Favorites", trackPaths: ["Music/Track.flac"])
        await store.startSync()
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: DeviceSettingsStore.binaryURL(for: dir).path))

        await store.requestServiceWriteUnlock()
        XCTAssertFalse(store.serviceModeReadOnly)

        await store.startSync()
        let readBack = try DeviceSettingsStore.read(from: dir)
        XCTAssertEqual(readBack?.accentIndex, 1) // blue
        XCTAssertEqual(readBack?.brightness, .high)
        XCTAssertEqual(readBack?.sleepTimerMinutes, 40)
        XCTAssertEqual(readBack?.eqCustomActive, true)
        XCTAssertEqual(readBack?.eqCustomDB, [0, 0, 6, 0, 0])
        let lists = try PlaylistDirectory.readAll(from: dir)
        XCTAssertEqual(lists.map(\.name), ["Favorites"])

        await store.relockServiceMode()
        XCTAssertTrue(store.serviceModeReadOnly)
    }

    func testAdaptiveThemeTokensAndLiquidGlassViewsInstantiate() {
        XCTAssertEqual(DenPodAccent.allCases.count, 5)
        _ = DenPodTheme.ground
        _ = DenPodTheme.canvas
        _ = DenPodTheme.surface
        _ = DenPodTheme.ink
        _ = DenPodTheme.muted
        _ = DenPodTheme.hairline
        XCTAssertEqual(DenPodTheme.roomCutout, .white)

        let store = CompanionStore()
        _ = ContentView().environment(store)
        _ = SyncControlFooter().environment(store)
        _ = DeviceSettingsView().environment(store)
        _ = UpdatesAndRepairView().environment(store)
        for section in SidebarSection.allCases {
            _ = LibraryBrowserView(section: section).environment(store)
        }
    }

    func testHelperServiceModeTransportParsesStatusAndConfirmState() async throws {
        let unlockedJSON = #"{"version":1,"isReadOnly":false,"canUnlock":true,"unlockedOnce":true,"refusalCode":0,"awaitingHardwareConfirm":false}"#
        let transport = HelperServiceModeTransport(
            diskProvider: { "disk9" },
            helperRunner: { args in
                XCTAssertEqual(args.last, "disk9")
                return (true, unlockedJSON, nil)
            }
        )
        let status = try await transport.requestWriteUnlock()
        XCTAssertFalse(status.isReadOnly)
        XCTAssertTrue(status.unlockedOnce)

        let confirmJSON = #"{"version":1,"isReadOnly":true,"canUnlock":true,"unlockedOnce":false,"refusalCode":0,"awaitingHardwareConfirm":true}"#
        let confirmTransport = HelperServiceModeTransport(
            diskProvider: { "disk9" },
            helperRunner: { _ in (true, confirmJSON, nil) }
        )
        do {
            _ = try await confirmTransport.requestWriteUnlock()
            XCTFail("expected hardwareConfirmationPending")
        } catch let error as ServiceModeError {
            XCTAssertEqual(error, .hardwareConfirmationPending)
        }
    }

    func testScrobbleKeychainFlushAndPodcastEpisodeDownloadToStage() async throws {
        final class MockTransport: HTTPTransport, @unchecked Sendable {
            let wavData: Data
            var requests: [URLRequest] = []
            init(wavData: Data) { self.wavData = wavData }
            func data(for request: URLRequest) async throws -> (Data, HTTPURLResponse) {
                requests.append(request)
                let resp = HTTPURLResponse(url: request.url!, statusCode: 200, httpVersion: nil, headerFields: nil)!
                if request.url?.pathExtension == "wav" {
                    return (wavData, resp)
                }
                return (Data(#"{"status":"ok"}"#.utf8), resp)
            }
        }

        // Minimal 1-second 44.1kHz stereo 16-bit PCM WAV header + silence.
        var wav = Data("RIFF".utf8)
        let dataSize: UInt32 = 4096
        let riffSize = UInt32(36 + dataSize)
        wav.append(contentsOf: withUnsafeBytes(of: riffSize.littleEndian, Array.init))
        wav.append(contentsOf: "WAVEfmt ".utf8)
        wav.append(contentsOf: [16, 0, 0, 0, 1, 0, 2, 0])
        wav.append(contentsOf: [0x44, 0xAC, 0x00, 0x00, 0x10, 0xB1, 0x02, 0x00])
        wav.append(contentsOf: [4, 0, 16, 0])
        wav.append(contentsOf: "data".utf8)
        wav.append(contentsOf: withUnsafeBytes(of: dataSize.littleEndian, Array.init))
        wav.append(Data(count: Int(dataSize)))

        let transport = MockTransport(wavData: wav)
        let secrets = InMemorySecretStore()
        let monitor = DeviceMonitor()

        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodStoreScrobble-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        try ScrobbleHistoryStore.append(
            ScrobbleEntry(artist: "Artist", track: "Track", playedAtUnixSeconds: 1_760_000_100),
            to: dir
        )

        let store = CompanionStore(monitor: monitor, secretStore: secrets)
        // No network in a unit test: the empty URL keeps checkForUpdates offline.
        store.updateFeedURL = ""
        store.listenBrainzToken = "my-secret-token"
        store.saveScrobbleCredentials()
        XCTAssertEqual(secrets.read(account: "listenbrainz.token"), "my-secret-token")

        let device = ConnectedDevice(
            id: "mock-scrobble",
            name: "DenPod Classic",
            mountURL: dir,
            bsdDisk: "disk12",
            totalBytes: 100_000_000,
            freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 1,
            failureCode: nil
        )
        monitor.setDevicesForTesting(connected: device, attached: nil)
        await store.refreshFromDevice()
        XCTAssertEqual(store.pendingScrobbleCount, 1)

        store.scrobblingEnabled = true
        let sent = await store.flushPendingScrobbles(transport: transport)
        XCTAssertEqual(sent, 1)
        XCTAssertEqual(store.pendingScrobbleCount, 0)
        XCTAssertTrue(try ScrobbleHistoryStore.read(from: dir).isEmpty)

        let episode = PodcastEpisode(
            title: "Episode One",
            guid: "ep-1",
            enclosureURL: URL(string: "https://example.com/ep1.wav")!
        )
        let client = PodcastFeedClient(transport: transport)
        await store.downloadAndStagePodcastEpisode(episode, client: client)
        XCTAssertEqual(store.stagedTracks.count, 1)
        XCTAssertEqual(store.stagedTracks.first?.kind, .podcasts)
    }

    func testConvertedTracksUseTargetM4APathAndPlayableIndexFormat() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodConvertPath-\(UUID().uuidString)", isDirectory: true)
        let dupDir = dir.appendingPathComponent("dup", isDirectory: true)
        try FileManager.default.createDirectory(at: dupDir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let wmaURL = dir.appendingPathComponent("tone.wma")
        let dupWmaURL = dupDir.appendingPathComponent("tone.wma")
        let apeURL = dir.appendingPathComponent("lossless.ape")
        let flacURL = dir.appendingPathComponent("native.flac")

        try Data("wma-1".utf8).write(to: wmaURL)
        try Data("wma-2".utf8).write(to: dupWmaURL)
        try Data("ape-1".utf8).write(to: apeURL)
        try Data("flac-1".utf8).write(to: flacURL)

        let store = CompanionStore(monitor: DeviceMonitor(), secretStore: InMemorySecretStore())
        await store.addFiles(urls: [wmaURL, dupWmaURL, apeURL, flacURL], kind: .music)

        XCTAssertEqual(store.stagedTracks.count, 4)
        XCTAssertEqual(store.stagedTracks[0].path, "Music/tone.m4a")
        XCTAssertEqual(store.stagedTracks[1].path, "Music/tone 2.m4a")
        XCTAssertEqual(store.stagedTracks[2].path, "Music/lossless.m4a")
        XCTAssertEqual(store.stagedTracks[3].path, "Music/native.flac")

        let wmaFmt = CompanionStore.resolvedIndexFormat(
            for: store.stagedTracks[0], entryPath: store.stagedTracks[0].path)
        let apeFmt = CompanionStore.resolvedIndexFormat(
            for: store.stagedTracks[2], entryPath: store.stagedTracks[2].path)
        let flacFmt = CompanionStore.resolvedIndexFormat(
            for: store.stagedTracks[3], entryPath: store.stagedTracks[3].path)

        XCTAssertEqual(wmaFmt, .aacLC)
        XCTAssertEqual(apeFmt, .alac)
        XCTAssertEqual(flacFmt, .flac)

        let records = [
            DenPodIndexTrack(contentHash: store.stagedTracks[0].contentHash,
                             path: store.stagedTracks[0].path,
                             artist: "Artist", album: "Album", title: "Lossy Converted",
                             lengthBytes: 1000, format: wmaFmt),
            DenPodIndexTrack(contentHash: store.stagedTracks[2].contentHash,
                             path: store.stagedTracks[2].path,
                             artist: "Artist", album: "Album", title: "Lossless Converted",
                             lengthBytes: 2000, format: apeFmt),
        ]
        XCTAssertEqual(DenPodIndexWriter.formatByte(records[0].format), 6)
        XCTAssertEqual(records[0].flags & DenPodIndexWriter.flagUnplayable, 0)
        XCTAssertEqual(DenPodIndexWriter.formatByte(records[1].format), 2)
        XCTAssertEqual(records[1].flags & DenPodIndexWriter.flagUnplayable, 0)

        let encoded = try DenPodIndexWriter.encode(records)
        let parsed = try DenPodIndexWriter.readTracks(from: encoded)
        XCTAssertEqual(parsed.map(\.format), [.aacLC, .alac])
    }

    func testConnectedDeviceWithExistingTracksDoesNotScheduleRemovals() async throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodKeepExisting-\(UUID().uuidString)", isDirectory: true)
        let musicDir = dir.appendingPathComponent("Music", isDirectory: true)
        try FileManager.default.createDirectory(at: musicDir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let existingFile = musicDir.appendingPathComponent("Existing.flac")
        try Data("existing-device-track-bytes".utf8).write(to: existingFile)

        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor, secretStore: InMemorySecretStore())
        // No network in a unit test: the empty URL keeps checkForUpdates offline.
        store.updateFeedURL = ""
        let device = ConnectedDevice(
            id: "mock-existing",
            name: "DenPod Classic",
            mountURL: dir,
            bsdDisk: "disk14",
            totalBytes: 100_000_000,
            freeBytes: 50_000_000,
            version: DenPodVersion(major: 0, minor: 1, patch: 0),
            bootloaderVersion: DenPodVersion(major: 0, minor: 1, patch: 0),
            boardID: 1,
            failureCode: nil
        )
        monitor.setDevicesForTesting(connected: device, attached: nil)

        await store.refreshFromDevice()
        XCTAssertEqual(store.deviceSnapshot.entries.count, 1)
        XCTAssertEqual(store.pendingCount, 0)
        XCTAssertEqual(store.currentPlan?.items.isEmpty, true)

        await store.startSync()
        XCTAssertTrue(FileManager.default.fileExists(atPath: existingFile.path))
    }

    func testVerifyFirmwarePartChecksEmbeddedPayloadLengthAndDigest() throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodPartVerify-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let payloadBytes: [UInt8] = Array("DENPOD-RAW-PAYLOAD-704-BYTES-0123456789".utf8)
            + [UInt8](repeating: 0x5A, count: 665)
        let digest = SHA256.hash(data: Data(payloadBytes))
        let payloadHash = ContentHash(digest.map { String(format: "%02x", $0) }.joined())!
        let signature = Ed25519Signature((0..<64).map { UInt8($0 &+ 1) })!

        let bootManifest = BootManifestRecord(
            slot: .zero,
            boardID: 0x06,
            loadAddress: 0x0800_0000,
            imageLength: UInt32(payloadBytes.count),
            imageSector: 0x4100,
            keyID: 0x64B1,
            imageSHA256: payloadHash,
            signature: signature
        )
        let manifest = UpdateManifest(
            boardID: 0x06,
            bootloader: UpdateManifest.BootloaderRelease(
                version: DenPodVersion(major: 0, minor: 1, patch: 0),
                imageLength: 1024,
                appleChecksum: 1,
                imageSHA256: payloadHash
            ),
            firmware: UpdateManifest.FirmwareRelease(
                version: DenPodVersion(major: 0, minor: 1, patch: 1),
                slot: .zero,
                loadAddress: 0x0800_0000,
                imageLength: UInt32(payloadBytes.count),
                keyID: 0x64B1,
                imageSHA256: payloadHash,
                signature: signature
            )
        )

        var part = Data(repeating: 0, count: 256 * 512)
        part.replaceSubrange(0..<8, with: Array("DENPBOOT".utf8))
        part.replaceSubrange(512..<1024, with: bootManifest.encoded())
        part.append(contentsOf: payloadBytes)
        part.append(contentsOf: [UInt8](repeating: 0, count: 512 - (payloadBytes.count % 512)))

        let partURL = dir.appendingPathComponent("valid.part")
        try part.write(to: partURL)
        XCTAssertNil(UpdatesAndRepairView.verifyFirmwarePart(at: partURL, against: manifest))

        // Corrupt 1 payload byte -> refused.
        var tampered = part
        tampered[256 * 512] ^= 0xFF
        let tamperedURL = dir.appendingPathComponent("tampered.part")
        try tampered.write(to: tamperedURL)
        XCTAssertNotNil(UpdatesAndRepairView.verifyFirmwarePart(at: tamperedURL, against: manifest))

        // Release expecting a different payload length -> refused.
        let wrongLenManifest = UpdateManifest(
            boardID: 0x06,
            bootloader: manifest.bootloader,
            firmware: UpdateManifest.FirmwareRelease(
                version: manifest.firmware.version,
                slot: .zero,
                loadAddress: 0x0800_0000,
                imageLength: UInt32(payloadBytes.count + 16),
                keyID: 0x64B1,
                imageSHA256: payloadHash,
                signature: signature
            )
        )
        XCTAssertNotNil(UpdatesAndRepairView.verifyFirmwarePart(at: partURL, against: wrongLenManifest))
    }

    // MARK: - Wave 2A regression tests

    func testDFUSignatureRecognisesWTFProductIDs() {
        for pid in [UInt16(0x1223), 0x1245] {
            let dfu = USBIdentity(vendorID: 0x05AC, productID: pid,
                                  vendorName: "Apple Inc.", productName: nil)
            XCTAssertTrue(DeviceSignature.isDFU(dfu),
                          String(format: "0x%04X should be DFU/WTF", pid))
            XCTAssertTrue(DeviceSignature.isDevice(dfu))
        }
        let normalClassic = USBIdentity(vendorID: 0x05AC, productID: 0x1261,
                                        vendorName: "Apple Inc.",
                                        productName: "Apple Mobile Device (USB Multi-mode)")
        XCTAssertFalse(DeviceSignature.isDFU(normalClassic),
                       "a normal-mode Classic PID is not DFU")
    }

    func testHelperOutcomeDisplayTextSurfacesRealStderrOverGenericExitStatus() {
        let outcome = DenPodHelperRunner.Outcome(
            ok: false, stdout: "", stderr: "disk7: resource busy\n",
            error: "command exited with status 1", exitCode: 1)
        XCTAssertEqual(outcome.displayText, "disk7: resource busy")

        let stdoutOutcome = DenPodHelperRunner.Outcome(
            ok: false, stdout: "volume is dirty", stderr: "",
            error: "DenPodHelper exited with status 1.", exitCode: 1)
        XCTAssertEqual(stdoutOutcome.displayText, "volume is dirty")

        let named = DenPodHelperRunner.Outcome(
            ok: false, stdout: "", stderr: "raw stderr",
            error: "a named refusal", exitCode: 1)
        XCTAssertEqual(named.displayText, "a named refusal",
                       "a named error still wins over the streams")
    }

    func testCheckForUpdatesWithDFUDeviceDoesNotRefuseWrongBoard() async {
        let monitor = DeviceMonitor()
        let store = CompanionStore(monitor: monitor,
                                   secretStore: InMemorySecretStore())
        store.updateFeedURL = ""
        let release = UpdateManifest.localDevelopment(
            boardID: 6,
            bootloaderVersion: DenPodVersion(major: 1, minor: 0, patch: 0),
            firmwareVersion: DenPodVersion(major: 2, minor: 0, patch: 0),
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

        XCTAssertNil(store.availableUpdate,
                     "DFU has no board to decide against: \(String(describing: store.availableUpdate))")
        if case let .refused(refusal)? = store.availableUpdate {
            XCTFail("DFU must not emit a refusal: \(refusal)")
        }
        XCTAssertEqual(store.activeManifest?.boardID, 6,
                       "the manifest is still populated for the DFU card")
        XCTAssertTrue(store.statusMessage?.contains("DFU") ?? false,
                      "status: \(store.statusMessage ?? "nil")")
    }

    func testBundledManifestFallbackVerificationPassesEvenIfActiveManifestDiffers() throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodBundledFallback-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let payloadBytes: [UInt8] = Array("DENPOD-RAW-PAYLOAD-704-BYTES-0123456789".utf8)
            + [UInt8](repeating: 0x5A, count: 665)
        let digest = SHA256.hash(data: Data(payloadBytes))
        let payloadHash = ContentHash(digest.map { String(format: "%02x", $0) }.joined())!
        let signature = Ed25519Signature((0..<64).map { UInt8($0 &+ 1) })!

        let bootManifest = BootManifestRecord(
            slot: .zero, boardID: 0x06, loadAddress: 0x0800_0000,
            imageLength: UInt32(payloadBytes.count), imageSector: 0x4100,
            keyID: 0x64B1, imageSHA256: payloadHash, signature: signature)
        let bundled = UpdateManifest(
            boardID: 0x06,
            bootloader: UpdateManifest.BootloaderRelease(
                version: DenPodVersion(major: 0, minor: 1, patch: 0),
                imageLength: 1024, appleChecksum: 1, imageSHA256: payloadHash),
            firmware: UpdateManifest.FirmwareRelease(
                version: DenPodVersion(major: 0, minor: 1, patch: 1),
                slot: .zero, loadAddress: 0x0800_0000,
                imageLength: UInt32(payloadBytes.count), keyID: 0x64B1,
                imageSHA256: payloadHash, signature: signature))
        // A drifted feed manifest: different board and payload length.
        let active = UpdateManifest(
            boardID: 0x07,
            bootloader: bundled.bootloader,
            firmware: UpdateManifest.FirmwareRelease(
                version: DenPodVersion(major: 0, minor: 2, patch: 0),
                slot: .zero, loadAddress: 0x0800_0000,
                imageLength: UInt32(payloadBytes.count + 64), keyID: 0x64B1,
                imageSHA256: payloadHash, signature: signature))

        var part = Data(repeating: 0, count: 256 * 512)
        part.replaceSubrange(0..<8, with: Array("DENPBOOT".utf8))
        part.replaceSubrange(512..<1024, with: bootManifest.encoded())
        part.append(contentsOf: payloadBytes)
        part.append(contentsOf: [UInt8](repeating: 0, count: 512 - (payloadBytes.count % 512)))
        let partURL = dir.appendingPathComponent("bundled.part")
        try part.write(to: partURL)

        // The bundled file verifies against the bundled manifest...
        XCTAssertNil(UpdatesAndRepairView.verifyFirmwarePart(at: partURL, against: bundled))
        // ...and the drifted active manifest would refuse the same bytes,
        // which is exactly why bundled verification prefers bundled.
        XCTAssertNotNil(UpdatesAndRepairView.verifyFirmwarePart(at: partURL, against: active))
        XCTAssertEqual(
            FirmwareVerification.preferredManifest(
                bundled: bundled, active: active, isBundledFile: true),
            bundled)
        XCTAssertEqual(
            FirmwareVerification.preferredManifest(
                bundled: bundled, active: active, isBundledFile: false),
            active)
    }

    // MARK: - Wave 3 regression tests

    func testDFUWizardMorphVisualStateMapsEveryPhaseAndDFUStepsArePreserved() {
        XCTAssertFalse(UpdatesAndRepairView.dfuSteps.isEmpty,
                       "the shared DFU guide must survive the card refactor")
        XCTAssertEqual(UpdatesAndRepairView.dfuSteps, BootloaderDFUCard.dfuSteps)

        let device = DFUDetectedDevice(
            vendorID: 0x05AC, productID: 0x1223,
            modelName: "iPod Nano 3G / Classic", mode: "DFU",
            dfuState: 2, rawOutput: "[INFO] IOKit: found [05ac:1223]")
        let phases: [(DFUUpdateWizardPhase, DFUMorphVisualState)] = [
            (.scanning(attempt: 3), .scanning),
            (.detected(device), .detected),
            (.flashing(device), .flashing),
            (.succeeded(DFUFlashSuccess(
                device: device, imageName: "bootloader.ipod",
                usedElevation: false, transcript: "flashed")), .succeeded),
            (.failed(DFUFlashFailure(
                message: "flash failed", detail: "flash failed",
                device: device)), .failed),
        ]
        for (phase, expected) in phases {
            XCTAssertEqual(DFUUpdateWizardView.morphVisualState(for: phase), expected,
                           "\(phase) must morph to \(expected)")
        }
        XCTAssertEqual(Set(phases.map { $0.1 }), Set(DFUMorphVisualState.allCases),
                       "all five phases map 1-to-1 onto the morph states")
    }

    func testRepairWizardMorphVisualStateMapsEveryPhase() {
        let success = RepairWizardSuccess(
            targetName: "DenPod", bsdDisk: "disk7", bsdSlice: "disk7s2",
            journalWasClean: true, ranRepair: false, backup: nil,
            lostAndFound: [], relockedServiceMode: false, ejected: true,
            transcript: "clean", finishedAt: Date(timeIntervalSince1970: 0))
        let failure = RepairWizardFailure(
            stage: "Journal Repair", message: "repair failed",
            detail: "repair failed", backup: nil)
        let phases: [(RepairWizardPhase, RepairMorphVisualState)] = [
            (.preStart, .ready),
            (.claiming, .scanning),
            (.probing, .scanning),
            (.backingUp(fraction: 0.5, bytesWritten: 50, totalBytes: 100), .backingUp),
            (.awaitingUnlock(attempt: 2), .awaitingUnlock),
            (.repairing, .repairing),
            (.ejecting, .repairing),
            (.succeeded(success), .succeeded),
            (.failed(failure), .failed),
        ]
        for (phase, expected) in phases {
            XCTAssertEqual(RepairWizardView.morphVisualState(for: phase), expected,
                           "\(phase) must morph to \(expected)")
        }
        XCTAssertEqual(Set(phases.map { $0.1 }), Set(RepairMorphVisualState.allCases),
                       "every repair phase maps onto a morph state and all seven are covered")
    }
}
