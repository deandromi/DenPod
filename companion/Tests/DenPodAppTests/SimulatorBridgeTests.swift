// DenPod companion app tests — the host simulator's C ABI, from Swift.
//
// The claims are `den_host_sim.h`'s own:
//
//   * `den_sim_status` is 292 bytes, and the Swift offset table reads exactly
//     that struct (seven u32, eight u8, four char[64]).
//   * `den_sim_start` boots the firmware over the fake board with the backlight
//     on and no watchdog slip.
//   * the panel copy is a valid 320x240 RGBA frame and its hash changes when
//     the wheel and Centre navigate.
//   * a demo album plays, and `den_sim_pull_pcm` answers stereo 44.1 kHz pairs.
//   * the `0xDF` state image is 64 MiB and begins `DNB1`.
//
// If `build/firmware/libdenpod_sim.dylib` has not been built, the tests skip
// rather than fail: this file is about the bridge, and the firmware lane owns
// whether the dylib exists. With the dylib present — the normal tree — no test
// skips and every assertion below runs against the real library.

import CoreGraphics
import XCTest
import DenPodCompanion
@testable import DenPodApp

final class SimulatorBridgeTests: XCTestCase {

    private var library: DenPodSimLibrary!

    override func setUpWithError() throws {
        do {
            library = try DenPodSimLibrary.load()
        } catch {
            throw XCTSkip("libdenpod_sim.dylib is not built: \(error)")
        }
        XCTAssertEqual(Int(library.statusSize()), DenSimStatusLayout.size,
                       "the C header and the Swift offset table disagree")
        XCTAssertEqual(library.start(), 0, "the simulator firmware did not boot")
        library.setAudioPacing(false)
    }

    override func tearDownWithError() throws {
        library?.stop()
        library = nil
    }

    // MARK: - the ABI

    func testStatusSizeIsExactlyTheCStruct() {
        XCTAssertEqual(DenSimStatusLayout.size, 292)
        XCTAssertEqual(Int(library.statusSize()), 292)
    }

    func testStatusOffsetsFollowTheCStruct() {
        // Seven u32 fields (0...24), eight u8 fields (28...35), then the text.
        XCTAssertEqual(DenSimStatusLayout.screen, 0)
        XCTAssertEqual(DenSimStatusLayout.pcmBufferedFrames, 24)
        XCTAssertEqual(DenSimStatusLayout.booted, 28)
        XCTAssertEqual(DenSimStatusLayout.safeMode, 35)
        XCTAssertEqual(DenSimStatusLayout.title, 36)
        XCTAssertEqual(DenSimStatusLayout.artist, 100)
        XCTAssertEqual(DenSimStatusLayout.album, 164)
        XCTAssertEqual(DenSimStatusLayout.format, 228)
        XCTAssertEqual(DenSimStatusLayout.format + DenSimStatusLayout.textBytes,
                       DenSimStatusLayout.size)
    }

    func testButtonBitsMatchTheWheelHeader() {
        XCTAssertEqual(SimButton.centre.rawValue, 0x0004)
        XCTAssertEqual(SimButton.play.rawValue, 0x0008)
        XCTAssertEqual(SimButton.menu.rawValue, 0x0010)
        XCTAssertEqual(SimButton.hold.rawValue, 0x0020)
        XCTAssertEqual(SimButton.prev.rawValue, 0x0040)
        XCTAssertEqual(SimButton.next.rawValue, 0x0080)
    }

    func testScreenValuesMatchTheRouterHeader() {
        // den_ui_router.h's den_ui_screen, in the header's order: every value
        // in 0...30 except the retired simulator ID 11, which stays unused.
        XCTAssertEqual(SimScreen.allCases.map(\.rawValue),
                       Array(0...10) + Array(12...30))
        XCTAssertEqual(SimScreen.allCases.count, 30)
        XCTAssertNil(SimScreen(rawValue: 11), "retired ID 11 must stay unused")
        XCTAssertEqual(SimScreen.nowPlaying.rawValue, 14)
        XCTAssertEqual(SimScreen.charging.rawValue, 15)
        XCTAssertEqual(SimScreen.sync.rawValue, 16)
        XCTAssertEqual(SimScreen.error.rawValue, 17)
        XCTAssertEqual(SimScreen.games.rawValue, 18)
        XCTAssertEqual(SimScreen.game2048.rawValue, 19)
        XCTAssertEqual(SimScreen.sudoku.rawValue, 20)
        XCTAssertEqual(SimScreen.needle.rawValue, 21)
        XCTAssertEqual(SimScreen.chess.rawValue, 22)
        XCTAssertEqual(SimScreen.timeline.rawValue, 23)
        XCTAssertEqual(SimScreen.solitaire.rawValue, 24)
        XCTAssertEqual(SimScreen.minesweeper.rawValue, 25)
        XCTAssertEqual(SimScreen.othello.rawValue, 26)
        XCTAssertEqual(SimScreen.snake.rawValue, 27)
        XCTAssertEqual(SimScreen.connect4.rawValue, 28)
        XCTAssertEqual(SimScreen.tetris.rawValue, 29)
        XCTAssertEqual(SimScreen.memory.rawValue, 30)
        XCTAssertEqual(SimScreen.nowPlaying.displayName, "Now Playing")
        XCTAssertEqual(SimScreen.games.displayName, "Games")
        XCTAssertEqual(SimScreen.game2048.displayName, "2048")
        XCTAssertEqual(SimScreen.sudoku.displayName, "Sudoku")
        XCTAssertEqual(SimScreen.needle.displayName, "Needle Drop")
        XCTAssertEqual(SimScreen.chess.displayName, "Chess")
        XCTAssertEqual(SimScreen.timeline.displayName, "Music Timeline")
        XCTAssertEqual(SimScreen.solitaire.displayName, "Solitaire")
        XCTAssertEqual(SimScreen.minesweeper.displayName, "Minesweeper")
        XCTAssertEqual(SimScreen.othello.displayName, "Othello")
        XCTAssertEqual(SimScreen.snake.displayName, "Snake")
        XCTAssertEqual(SimScreen.connect4.displayName, "Connect Four")
        XCTAssertEqual(SimScreen.tetris.displayName, "Tetris")
        XCTAssertEqual(SimScreen.memory.displayName, "Cover Memory")
    }

    // MARK: - boot

    func testStartBootsTheFirmwareCleanly() {
        let status = library.readStatus()
        XCTAssertTrue(status.booted)
        XCTAssertEqual(status.watchdogSlips, 0)
        XCTAssertTrue(status.backlightOn)
        XCTAssertTrue(status.displayOn)
        XCTAssertFalse(status.safeMode)
        XCTAssertEqual(status.sampleRateHz, 44_100)
        XCTAssertEqual(status.screen, SimScreen.root.rawValue)
        XCTAssertEqual(status.screenName, "Root")
        XCTAssertEqual(status.batteryPercent, 100)
    }

    // MARK: - the panel

    func testCopyRGBADrawsAValid320By240Frame() throws {
        var rgba = [UInt8](repeating: 0, count: 320 * 240 * 4)
        let hash = rgba.withUnsafeMutableBytes { raw -> UInt32 in
            library.copyRGBA(
                into: raw.bindMemory(to: UInt8.self).baseAddress!,
                capacity: raw.count)
        }
        XCTAssertNotEqual(hash, 0, "the panel copy refused the running library")

        let image = try XCTUnwrap(
            CGImage(width: 320,
                    height: 240,
                    bitsPerComponent: 8,
                    bitsPerPixel: 32,
                    bytesPerRow: 320 * 4,
                    space: CGColorSpace(name: CGColorSpace.sRGB)!,
                    bitmapInfo: CGBitmapInfo(
                        rawValue: CGImageAlphaInfo.noneSkipLast.rawValue),
                    provider: CGDataProvider(data: Data(rgba) as CFData)!,
                    decode: nil,
                    shouldInterpolate: false,
                    intent: .defaultIntent))
        XCTAssertEqual(image.width, 320)
        XCTAssertEqual(image.height, 240)

        // Alpha is opaque in every pixel the C library writes.
        XCTAssertTrue(stride(from: 3, to: rgba.count, by: 4)
            .allSatisfy { rgba[$0] == 255 })
    }

    // MARK: - the wheel, Centre, and the demo track

    func testWheelAndCentreNavigateAndPlayADemoTrack() throws {
        library.showScreen(.root)
        let rootHash = frameHash()
        XCTAssertNotEqual(rootHash, 0)

        // Root's first row is Albums; Centre opens it.
        library.button(.centre, down: true)
        library.button(.centre, down: false)
        var status = library.readStatus()
        XCTAssertEqual(status.screen, SimScreen.albums.rawValue)
        XCTAssertEqual(status.screenName, "Albums")
        XCTAssertNotEqual(frameHash(), rootHash, "the Albums frame did not draw")

        // Turn to the second album, then open its track list.
        library.wheelTurn(1)
        library.button(.centre, down: true)
        library.button(.centre, down: false)
        status = library.readStatus()
        XCTAssertEqual(status.screen, SimScreen.albumInfo.rawValue)
        let albumHash = frameHash()

        // Centre on the album's first row starts it and opens Now Playing.
        library.button(.centre, down: true)
        library.button(.centre, down: false)
        status = library.readStatus()
        XCTAssertEqual(status.screen, SimScreen.nowPlaying.rawValue)
        XCTAssertEqual(status.screenName, "Now Playing")
        XCTAssertTrue(status.playing)
        XCTAssertFalse(status.title.isEmpty)
        XCTAssertFalse(status.artist.isEmpty)
        XCTAssertEqual(status.sampleRateHz, 44_100)
        XCTAssertNotEqual(frameHash(), albumHash)

        // A simulated second is enough to put PCM in the capture ring.
        for _ in 0..<20 {
            library.advanceUS(50_000)
        }
        var pcm = [Int16](repeating: 0, count: 2_048 * 2)
        var sampleRate: UInt32 = 0
        var volume: UInt8 = 0
        var muted: UInt8 = 0
        let frames = pcm.withUnsafeMutableBufferPointer { buffer -> UInt32 in
            library.pullPCM(into: buffer.baseAddress!,
                            maxFrames: 2_048,
                            sampleRate: &sampleRate,
                            volume255: &volume,
                            muted: &muted)
        }
        XCTAssertGreaterThan(frames, 0, "the decoder produced no PCM")
        XCTAssertEqual(sampleRate, 44_100)
        XCTAssertLessThanOrEqual(frames, 2_048)
    }

    // MARK: - battery and an explicitly pushed screen

    func testBatteryAndErrorScreenUpdateTelemetry() {
        library.setBattery(percent: 5, usbPresent: false, charging: false)
        library.showScreen(.error)

        let status = library.readStatus()
        XCTAssertEqual(status.batteryPercent, 5)
        XCTAssertEqual(status.screen, SimScreen.error.rawValue)
        XCTAssertEqual(status.screenName, "Error")
        XCTAssertTrue(status.booted)
        XCTAssertTrue(status.backlightOn)
        XCTAssertFalse(status.safeMode)
    }

    // MARK: - the state partition

    func testSaveStateImageWritesADNB1Partition() throws {
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-state-\(UUID().uuidString).bin")
        defer { try? FileManager.default.removeItem(at: url) }

        XCTAssertEqual(library.saveStateImage(to: url), 0)

        let attributes = try FileManager.default.attributesOfItem(
            atPath: url.path)
        let size = (attributes[.size] as? NSNumber)?.intValue
        XCTAssertEqual(size, 64 * 1024 * 1024,
                       "the state partition is not 64 MiB")

        let handle = try FileHandle(forReadingFrom: url)
        defer { try? handle.close() }
        let header = try XCTUnwrap(try handle.read(upToCount: 4))
        XCTAssertEqual([UInt8](header), [0x44, 0x4E, 0x42, 0x31], "\"DNB1\"")
    }

    // MARK: - stop

    func testStopLeavesAZeroStatusAndNoFrame() {
        library.stop()

        let status = library.readStatus()
        XCTAssertFalse(status.booted)
        XCTAssertEqual(status.screen, 0)
        XCTAssertEqual(status.sampleRateHz, 0)
        XCTAssertEqual(status.scrobbleCount, 0)
        XCTAssertEqual(status.title, "")
        XCTAssertEqual(frameHash(), 0, "a stopped library must not copy a frame")
    }

    // MARK: - helpers

    private func frameHash() -> UInt32 {
        var rgba = [UInt8](repeating: 0, count: 320 * 240 * 4)
        return rgba.withUnsafeMutableBytes { raw -> UInt32 in
            library.copyRGBA(
                into: raw.bindMemory(to: UInt8.self).baseAddress!,
                capacity: raw.count)
        }
    }
}

/// The controller is the AppKit-facing half: a display pump, a CoreAudio
/// output and the SwiftUI image. This smoke test proves the three start and
/// stop together without a window; the detailed ABI claims are above.
@MainActor
final class SimulatorControllerTests: XCTestCase {

    func testControllerBootsRendersInputAndStops() throws {
        let controller = DenPodSimulatorController()
        controller.start()

        if let error = controller.loadError {
            throw XCTSkip("the host simulator did not load: \(error)")
        }

        XCTAssertTrue(controller.isRunning)
        XCTAssertTrue(controller.status.booted)
        XCTAssertNotNil(controller.screenImage)
        XCTAssertEqual(controller.screenImage?.width, 320)
        XCTAssertEqual(controller.screenImage?.height, 240)

        controller.turnWheel(1)
        controller.tapButton(.centre)
        XCTAssertEqual(controller.status.screen, SimScreen.artists.rawValue)
        XCTAssertEqual(controller.status.screenName, "Artists")

        controller.stop()
        XCTAssertFalse(controller.isRunning)
        XCTAssertNil(controller.screenImage)
        XCTAssertFalse(controller.status.booted)
    }

    /// The staged path is the same set of writers the real sync uses: index,
    /// settings, M3U, symlinked tracks, then the C library's own parser. The
    /// track here is silent WAV, which is enough to prove the handoff.
    func testStagedLibraryRoundTripsThroughTheIndex() async throws {
        let controller = DenPodSimulatorController()
        controller.start()
        if let error = controller.loadError {
            throw XCTSkip("the host simulator did not load: \(error)")
        }
        defer { controller.stop() }

        let folder = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-wav-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: folder,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: folder) }

        let wavURL = folder.appendingPathComponent("tone.wav")
        let byteCount = try makeSilentWAV(at: wavURL)
        let hash = try ContentHash.of(fileAt: wavURL)
        let path = "Music/Simulator/01 Tone.wav"
        let track = Track(contentHash: hash,
                          path: path,
                          bytes: byteCount,
                          format: .wav,
                          sampleRate: 44_100,
                          bitDepth: 16)
        let playlist = DenPodPlaylist(name: "Simulator Mix",
                                      trackPaths: [path])

        // A yellow folder cover, with no embedded metadata in the WAV.
        let yellow = try XCTUnwrap(Data(base64Encoded:
            "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP4/5ABAATDAeF8S1P5AAAAAElFTkSuQmCC"))
        try yellow.write(to: folder.appendingPathComponent("Cover.PNG"))
        let note = await controller.loadStagedLibrary(
            tracks: [track],
            stagedFiles: [hash: wavURL],
            playlists: [playlist],
            settings: DeviceSettings(updatedUnixSeconds: 1800000000, playerLayout: .sleeve))

        XCTAssertTrue(note.hasPrefix("Loaded 1 staged track"), note)
        XCTAssertEqual(controller.mountedVolumeLabel, "Staged Library")
        XCTAssertTrue(controller.status.booted)
        XCTAssertEqual(controller.status.screen, SimScreen.root.rawValue)
        XCTAssertTrue(note.contains("1 cover"), note)
        for _ in 0..<3 { controller.tapButton(.centre) }
        XCTAssertEqual(controller.status.screen, SimScreen.nowPlaying.rawValue)
        let image = try XCTUnwrap(controller.screenImage)
        let data = try XCTUnwrap(image.dataProvider?.data)
        let pixels = try XCTUnwrap(CFDataGetBytePtr(data))
        var tones = Set<UInt8>()
        for y in [160, 195, 234] {
            let at = y * image.bytesPerRow + 4 * 4
            XCTAssertGreaterThan(pixels[at], 190)
            XCTAssertGreaterThan(pixels[at + 1], 165)
            XCTAssertEqual(pixels[at + 2], 0)
            tones.insert(pixels[at])
        }
        XCTAssertEqual(tones.count, 3)
    }

    func testWheelMathMapsQuadrantsAnglesAndScrollDirection() {
        // Quadrants in SwiftUI coords (+x right, +y down).
        XCTAssertEqual(IPodWheelMath.quadrant(dx: 0, dy: -80), .menu)
        XCTAssertEqual(IPodWheelMath.quadrant(dx: 80, dy: 0), .next)
        XCTAssertEqual(IPodWheelMath.quadrant(dx: 0, dy: 80), .play)
        XCTAssertEqual(IPodWheelMath.quadrant(dx: -80, dy: 0), .prev)

        // Clockwise sweep across +/- pi emits +1 detents; CCW emits -1.
        var remainder: Double = 0
        XCTAssertEqual(
            IPodWheelMath.angularDetents(from: -.pi / 2, to: 0, remainder: &remainder),
            6
        )
        XCTAssertEqual(
            IPodWheelMath.angularDetents(from: .pi - 0.15, to: -.pi + 0.15, remainder: &remainder),
            1
        )
        remainder = 0
        XCTAssertEqual(
            IPodWheelMath.angularDetents(from: 0, to: -.pi / 2, remainder: &remainder),
            -6
        )

        // Scrolling down (negative macOS deltaY) moves down the list (+1).
        var scrollRem: CGFloat = 0
        XCTAssertEqual(
            IPodWheelMath.scrollDetents(deltaY: -1, hasPreciseDeltas: false, remainder: &scrollRem),
            1
        )
        XCTAssertEqual(
            IPodWheelMath.scrollDetents(deltaY: -6, hasPreciseDeltas: true, remainder: &scrollRem),
            0
        )
        XCTAssertEqual(
            IPodWheelMath.scrollDetents(deltaY: -6, hasPreciseDeltas: true, remainder: &scrollRem),
            1
        )
        XCTAssertEqual(
            IPodWheelMath.scrollDetents(deltaY: 12, hasPreciseDeltas: true, remainder: &scrollRem),
            -1
        )
    }

    func testDeviceSimulatorViewInstantiatesOnMainActor() {
        let controller = DenPodSimulatorController()
        let view = DeviceSimulatorView(controller: controller)
        _ = view
        let wiredView = DeviceSimulatorView(
            controller: controller,
            onImportStateImage: { _ in "ok" },
            stagedLibraryLoader: { _ in "loaded" }
        )
        _ = wiredView
    }

    // MARK: - a tiny, valid WAV for the staging round trip

    private func makeSilentWAV(at url: URL) throws -> UInt64 {
        let frames = 4_410          // 0.1 s at 44.1 kHz
        let dataBytes = frames * 4  // stereo, 16-bit
        var data = Data()

        func append16(_ value: UInt16) {
            data.append(UInt8(value & 0xFF))
            data.append(UInt8((value >> 8) & 0xFF))
        }
        func append32(_ value: UInt32) {
            data.append(UInt8(value & 0xFF))
            data.append(UInt8((value >> 8) & 0xFF))
            data.append(UInt8((value >> 16) & 0xFF))
            data.append(UInt8((value >> 24) & 0xFF))
        }

        data.append(contentsOf: Array("RIFF".utf8))
        append32(UInt32(36 + dataBytes))
        data.append(contentsOf: Array("WAVEfmt ".utf8))
        append32(16)
        append16(1)                 // PCM
        append16(2)                 // channels
        append32(44_100)
        append32(44_100 * 4)        // byte rate
        append16(4)                 // block align
        append16(16)                // bits per sample
        data.append(contentsOf: Array("data".utf8))
        append32(UInt32(dataBytes))
        data.append(Data(repeating: 0, count: dataBytes))

        try data.write(to: url)
        return UInt64(data.count)
    }
}
