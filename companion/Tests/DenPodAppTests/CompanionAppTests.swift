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

    func testPendingCountIsThePlansCountAndZeroWithoutOne() {
        let store = CompanionStore()
        XCTAssertNil(store.currentPlan)
        XCTAssertEqual(store.pendingCount, 0)
        XCTAssertTrue(store.pendingBreakdown.isEmpty)
    }

    func testDefaultUpdateFeedIsTheGitHubPreviewManifest() throws {
        let feed = CompanionStore.defaultUpdateFeedURL
        XCTAssertFalse(feed.isEmpty)
        let url = try XCTUnwrap(URL(string: feed))
        XCTAssertEqual(url.scheme, "https")
        XCTAssertEqual(url.host, "github.com")
        XCTAssertEqual(url.path,
                       "/deandromi/DenPod/releases/download/preview/denpod-update-manifest")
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
        XCTAssertEqual(readBack?.sleepTimerMinutes, 45)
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
}
