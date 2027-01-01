// DenPod companion — the Swift side of the host simulator's C ABI.
//
// `tests/host/firmware/den_host_sim.h` is the contract: a 292-byte status
// struct, the panel's own 320x240 pixels, and a stereo PCM pull the audio
// engine calls from its real-time thread. Nothing in this file decides a §5
// visual or a §4 screen — the C library composes the firmware's own `den_app`,
// `den_library_bridge` and `den_playback_bridge` over the fake HAL, and this is
// only the hand that turns its wheel and reads its panel.
//
// The status struct is read through a byte buffer of exactly
// `den_sim_status_size()` bytes rather than a mirrored Swift tuple layout. The
// C header uses plain fixed-width types, but a Swift `(UInt8, …)` tuple is a
// layout promise this file should not have to keep; an offset into a checked
// buffer is one table and one assertion (`DenSimStatusLayout.size == 292`).
//
// §14.5's word for a green host run is `tested`, never `run`: the fake panel is
// a model of the hardware the hal lane owns, not the hardware.

import AVFoundation
import CoreGraphics
import Darwin
import DenPodCompanion
import Foundation
import Observation

// MARK: - the C ABI, in Swift's terms

/// The bits `shared/hal/den_wheel.h` gives each contact, named as the simulator
/// header names them. A press is one model call, not a synthetic wheel phase.
public enum SimButton: UInt32, CaseIterable, Sendable {
    case centre = 0x0004
    case play = 0x0008
    case menu = 0x0010
    case hold = 0x0020
    case prev = 0x0040
    case next = 0x0080

    public var displayName: String {
        switch self {
        case .centre: return "Centre"
        case .play: return "Play"
        case .menu: return "Menu"
        case .hold: return "Hold"
        case .prev: return "Previous"
        case .next: return "Next"
        }
    }
}

/// `shared/ui/den_ui_router.h`'s `den_ui_screen`, in the header's order.
///
/// The values are the router's, not an index into a Swift array: the simulator
/// header forwards a screen id straight to `den_ui_router_show`, so a case
/// inserted in the middle of this enum would silently draw another screen.
public enum SimScreen: UInt32, CaseIterable, Identifiable, Sendable {
    case root = 0
    case albums = 1
    case albumInfo = 2
    case artists = 3
    case artistDetail = 4
    case playlists = 5
    case playlistDetail = 6
    case podcasts = 7
    case podcastDetail = 8
    case audiobooks = 9
    case audiobookDetail = 10
    case settings = 12
    case equalizer = 13
    case nowPlaying = 14
    case charging = 15
    case sync = 16
    case error = 17
    case games = 18
    case game2048 = 19
    case sudoku = 20
    case needle = 21
    case chess = 22
    case timeline = 23
    case solitaire = 24
    case minesweeper = 25
    case othello = 26
    case snake = 27
    case connect4 = 28
    case tetris = 29
    case memory = 30

    public var id: UInt32 { rawValue }

    public var displayName: String {
        switch self {
        case .root: return "Root"
        case .albums: return "Albums"
        case .albumInfo: return "Album Info"
        case .artists: return "Artists"
        case .artistDetail: return "Artist Detail"
        case .playlists: return "Playlists"
        case .playlistDetail: return "Playlist Detail"
        case .podcasts: return "Podcasts"
        case .podcastDetail: return "Podcast Detail"
        case .audiobooks: return "Audiobooks"
        case .audiobookDetail: return "Audiobook Detail"
        case .settings: return "Settings"
        case .equalizer: return "Equalizer"
        case .nowPlaying: return "Now Playing"
        case .charging: return "Charging"
        case .sync: return "Syncing"
        case .error: return "Error"
        case .games: return "Games"
        case .game2048: return "2048"
        case .sudoku: return "Sudoku"
        case .needle: return "Needle Drop"
        case .chess: return "Chess"
        case .timeline: return "Music Timeline"
        case .solitaire: return "Solitaire"
        case .minesweeper: return "Minesweeper"
        case .othello: return "Othello"
        case .snake: return "Snake"
        case .connect4: return "Connect Four"
        case .tetris: return "Tetris"
        case .memory: return "Cover Memory"
        }
    }
}

/// `den_sim_status`'s offsets, in bytes.
///
/// Seven `uint32_t` fields (28), eight `uint8_t` fields (8), then four
/// `char[64]` fields (256): 292 bytes in total. `statusSize()` is asserted
/// against this before the first field is read, so a C compiler that pads or a
/// header that grows is a refusal at load rather than a silent misread.
public enum DenSimStatusLayout {
    public static let size = 292

    public static let screen = 0
    public static let sampleRateHz = 4
    public static let elapsedMS = 8
    public static let durationMS = 12
    public static let watchdogSlips = 16
    public static let scrobbleCount = 20
    public static let pcmBufferedFrames = 24

    public static let booted = 28
    public static let backlightOn = 29
    public static let displayOn = 30
    public static let playing = 31
    public static let muted = 32
    public static let volume255 = 33
    public static let batteryPercent = 34
    public static let safeMode = 35

    public static let title = 36
    public static let artist = 100
    public static let album = 164
    public static let format = 228
    public static let textBytes = 64
}

/// One decoded `den_sim_status`. Values only: the controller replaces a whole
/// value so SwiftUI sees a change or does not.
public struct SimTelemetry: Equatable, Sendable {
    public let screen: UInt32
    public let screenName: String
    public let sampleRateHz: UInt32
    public let elapsedMS: UInt32
    public let durationMS: UInt32
    public let watchdogSlips: UInt32
    public let scrobbleCount: UInt32
    public let pcmBufferedFrames: UInt32
    public let booted: Bool
    public let backlightOn: Bool
    public let displayOn: Bool
    public let playing: Bool
    public let muted: Bool
    public let volume255: UInt8
    public let batteryPercent: UInt8
    public let safeMode: Bool
    public let title: String
    public let artist: String
    public let album: String
    public let format: String

    public init(screen: UInt32 = 0,
                screenName: String = SimScreen.root.displayName,
                sampleRateHz: UInt32 = 0,
                elapsedMS: UInt32 = 0,
                durationMS: UInt32 = 0,
                watchdogSlips: UInt32 = 0,
                scrobbleCount: UInt32 = 0,
                pcmBufferedFrames: UInt32 = 0,
                booted: Bool = false,
                backlightOn: Bool = false,
                displayOn: Bool = false,
                playing: Bool = false,
                muted: Bool = false,
                volume255: UInt8 = 0,
                batteryPercent: UInt8 = 0,
                safeMode: Bool = false,
                title: String = "",
                artist: String = "",
                album: String = "",
                format: String = "") {
        self.screen = screen
        self.screenName = screenName
        self.sampleRateHz = sampleRateHz
        self.elapsedMS = elapsedMS
        self.durationMS = durationMS
        self.watchdogSlips = watchdogSlips
        self.scrobbleCount = scrobbleCount
        self.pcmBufferedFrames = pcmBufferedFrames
        self.booted = booted
        self.backlightOn = backlightOn
        self.displayOn = displayOn
        self.playing = playing
        self.muted = muted
        self.volume255 = volume255
        self.batteryPercent = batteryPercent
        self.safeMode = safeMode
        self.title = title
        self.artist = artist
        self.album = album
        self.format = format
    }

    /// The zero value `den_sim_get_state` writes after stop.
    public static let empty = SimTelemetry()

    /// Decode exactly `den_sim_status`'s bytes. A short buffer is treated as
    /// all zeroes rather than read past its end.
    public init(rawBytes: [UInt8]) {
        let bytes = rawBytes.count >= DenSimStatusLayout.size
            ? rawBytes
            : [UInt8](repeating: 0, count: DenSimStatusLayout.size)

        func u32(_ offset: Int) -> UInt32 {
            UInt32(bytes[offset])
                | (UInt32(bytes[offset + 1]) << 8)
                | (UInt32(bytes[offset + 2]) << 16)
                | (UInt32(bytes[offset + 3]) << 24)
        }

        func text(_ offset: Int) -> String {
            let slice = bytes[offset..<(offset + DenSimStatusLayout.textBytes)]
            let end = slice.firstIndex(of: 0) ?? slice.endIndex
            return String(decoding: slice[..<end], as: UTF8.self)
        }

        let screen = u32(DenSimStatusLayout.screen)
        self.init(
            screen: screen,
            screenName: SimScreen(rawValue: screen)?.displayName
                ?? "Screen \(screen)",
            sampleRateHz: u32(DenSimStatusLayout.sampleRateHz),
            elapsedMS: u32(DenSimStatusLayout.elapsedMS),
            durationMS: u32(DenSimStatusLayout.durationMS),
            watchdogSlips: u32(DenSimStatusLayout.watchdogSlips),
            scrobbleCount: u32(DenSimStatusLayout.scrobbleCount),
            pcmBufferedFrames: u32(DenSimStatusLayout.pcmBufferedFrames),
            booted: bytes[DenSimStatusLayout.booted] != 0,
            backlightOn: bytes[DenSimStatusLayout.backlightOn] != 0,
            displayOn: bytes[DenSimStatusLayout.displayOn] != 0,
            playing: bytes[DenSimStatusLayout.playing] != 0,
            muted: bytes[DenSimStatusLayout.muted] != 0,
            volume255: bytes[DenSimStatusLayout.volume255],
            batteryPercent: bytes[DenSimStatusLayout.batteryPercent],
            safeMode: bytes[DenSimStatusLayout.safeMode] != 0,
            title: text(DenSimStatusLayout.title),
            artist: text(DenSimStatusLayout.artist),
            album: text(DenSimStatusLayout.album),
            format: text(DenSimStatusLayout.format))
    }
}

// MARK: - loading the dylib

public enum DenPodSimLibraryError: Error, Equatable, LocalizedError, Sendable {
    case notFound([String])
    case openFailed(path: String, reason: String)
    case missingSymbol(path: String, symbol: String)
    case abiMismatch(expected: Int, actual: Int)

    public var errorDescription: String? {
        switch self {
        case .notFound(let paths):
            return "libdenpod_sim.dylib was not found. Looked in: "
                + paths.joined(separator: ", ")
        case .openFailed(let path, let reason):
            return "libdenpod_sim.dylib at \(path) could not be opened: \(reason)"
        case .missingSymbol(let path, let symbol):
            return "libdenpod_sim.dylib at \(path) does not export \(symbol)"
        case .abiMismatch(let expected, let actual):
            return "den_sim_status is \(actual) bytes; this Swift bridge expects "
                + "\(expected). The library and the header are not the same build."
        }
    }
}

/// The loaded host simulator, and one Swift method per exported `den_sim_*`.
///
/// `@unchecked Sendable`: every symbol below is a C function over the
/// library's own `pthread_mutex_t`, and the handle is only closed in `deinit`,
/// after the controller has stopped its audio callback. The methods are safe to
/// call from the audio engine's real-time thread (`pullPCM`) and from the
/// display pump (`advanceUS`, `copyRGBA`) at the same time, which is exactly
/// what the C header promises.
public final class DenPodSimLibrary: @unchecked Sendable {

    public static let dylibName = "libdenpod_sim.dylib"

    private typealias StatusSizeFn = @convention(c) () -> UInt32
    private typealias StartFn = @convention(c) () -> Int32
    private typealias StopFn = @convention(c) () -> Void
    private typealias LoadVolumeFn = @convention(c) (UnsafePointer<CChar>?) -> Int32
    private typealias SaveStateFn = @convention(c) (UnsafePointer<CChar>?) -> Int32
    private typealias SetPacingFn = @convention(c) (Int32) -> Void
    private typealias AdvanceFn = @convention(c) (UInt64) -> Void
    private typealias WheelFn = @convention(c) (Int32) -> Void
    private typealias ButtonFn = @convention(c) (UInt32, Int32) -> Void
    private typealias BatteryFn = @convention(c) (UInt8, UInt8, UInt8) -> Void
    private typealias ShowScreenFn = @convention(c) (UInt32) -> Void
    private typealias CopyRGBAFn = @convention(c) (UnsafeMutablePointer<UInt8>?,
                                                  UInt32) -> UInt32
    private typealias PullPCMFn = @convention(c) (UnsafeMutablePointer<Int16>?,
                                                  UInt32,
                                                  UnsafeMutablePointer<UInt32>?,
                                                  UnsafeMutablePointer<UInt8>?,
                                                  UnsafeMutablePointer<UInt8>?) -> UInt32
    private typealias GetStateFn = @convention(c) (UnsafeMutableRawPointer?) -> Void

    private let handle: UnsafeMutableRawPointer
    private let statusSizeSymbol: StatusSizeFn
    private let startSymbol: StartFn
    private let stopSymbol: StopFn
    private let loadVolumeSymbol: LoadVolumeFn
    private let saveStateSymbol: SaveStateFn
    private let setPacingSymbol: SetPacingFn
    private let advanceSymbol: AdvanceFn
    private let wheelSymbol: WheelFn
    private let buttonSymbol: ButtonFn
    private let batterySymbol: BatteryFn
    private let showScreenSymbol: ShowScreenFn
    private let copyRGBASymbol: CopyRGBAFn
    private let pullPCMSymbol: PullPCMFn
    private let getStateSymbol: GetStateFn

    /// The path the handle was opened from, for a diagnostic line.
    public let path: String

    private init(path: String,
                 handle: UnsafeMutableRawPointer,
                 statusSizeSymbol: StatusSizeFn,
                 startSymbol: StartFn,
                 stopSymbol: StopFn,
                 loadVolumeSymbol: LoadVolumeFn,
                 saveStateSymbol: SaveStateFn,
                 setPacingSymbol: SetPacingFn,
                 advanceSymbol: AdvanceFn,
                 wheelSymbol: WheelFn,
                 buttonSymbol: ButtonFn,
                 batterySymbol: BatteryFn,
                 showScreenSymbol: ShowScreenFn,
                 copyRGBASymbol: CopyRGBAFn,
                 pullPCMSymbol: PullPCMFn,
                 getStateSymbol: GetStateFn) {
        self.path = path
        self.handle = handle
        self.statusSizeSymbol = statusSizeSymbol
        self.startSymbol = startSymbol
        self.stopSymbol = stopSymbol
        self.loadVolumeSymbol = loadVolumeSymbol
        self.saveStateSymbol = saveStateSymbol
        self.setPacingSymbol = setPacingSymbol
        self.advanceSymbol = advanceSymbol
        self.wheelSymbol = wheelSymbol
        self.buttonSymbol = buttonSymbol
        self.batterySymbol = batterySymbol
        self.showScreenSymbol = showScreenSymbol
        self.copyRGBASymbol = copyRGBASymbol
        self.pullPCMSymbol = pullPCMSymbol
        self.getStateSymbol = getStateSymbol
    }

    deinit {
        dlclose(handle)
    }

    // MARK: searching

    /// The places the library is looked for, in order.
    ///
    /// The environment variable is first because a development build can point
    /// at the library it just made; the bundle paths are what a shipped app
    /// uses; the source and working-directory walk is what `swift test` needs,
    /// where `build/firmware/libdenpod_sim.dylib` sits above the package.
    public static func searchPaths() -> [String] {
        var paths: [String] = []

        func append(_ path: String?) {
            guard let path, !path.isEmpty, !paths.contains(path) else { return }
            paths.append(path)
        }

        append(ProcessInfo.processInfo.environment["DENPOD_SIM_DYLIB"])
        append(Bundle.main.privateFrameworksURL?
            .appendingPathComponent(dylibName).path)
        append(Bundle.main.bundleURL
            .appendingPathComponent("Contents/Frameworks/\(dylibName)").path)
        append(Bundle.main.executableURL?
            .deletingLastPathComponent()
            .appendingPathComponent(dylibName).path)

        var roots: [URL] = [URL(fileURLWithPath: FileManager.default.currentDirectoryPath)]
        roots.append(URL(fileURLWithPath: #filePath).deletingLastPathComponent())

        for root in roots {
            var directory = root.standardizedFileURL
            for _ in 0..<10 {
                append(directory
                    .appendingPathComponent("build/firmware/\(dylibName)").path)
                let parent = directory.deletingLastPathComponent()
                if parent.path == directory.path { break }
                directory = parent
            }
        }
        return paths
    }

    /// Load the first candidate that opens and exports the whole contract.
    public static func load() throws -> DenPodSimLibrary {
        let candidates = searchPaths()
        let existing = candidates.filter {
            FileManager.default.fileExists(atPath: $0)
        }
        guard !existing.isEmpty else {
            throw DenPodSimLibraryError.notFound(candidates)
        }

        var lastFailure: DenPodSimLibraryError?
        for path in existing {
            do {
                return try open(path: path)
            } catch let error as DenPodSimLibraryError {
                lastFailure = error
            }
        }
        throw lastFailure ?? .notFound(candidates)
    }

    private static func open(path: String) throws -> DenPodSimLibrary {
        guard let handle = path.withCString({
            dlopen($0, RTLD_NOW | RTLD_LOCAL)
        }) else {
            throw DenPodSimLibraryError.openFailed(
                path: path, reason: String(cString: dlerror()))
        }

        func symbol<T>(_ name: String, as type: T.Type) throws -> T {
            _ = dlerror()
            guard let found = name.withCString({ dlsym(handle, $0) }) else {
                let reason = dlerror().map { String(cString: $0) }
                    ?? "the symbol is absent"
                dlclose(handle)
                throw DenPodSimLibraryError.missingSymbol(
                    path: path, symbol: "\(name) (\(reason))")
            }
            return unsafeBitCast(found, to: T.self)
        }

        do {
            let statusSize = try symbol("den_sim_status_size",
                                        as: StatusSizeFn.self)
            let actual = Int(statusSize())
            guard actual == DenSimStatusLayout.size else {
                dlclose(handle)
                throw DenPodSimLibraryError.abiMismatch(
                    expected: DenSimStatusLayout.size, actual: actual)
            }

            return DenPodSimLibrary(
                path: path,
                handle: handle,
                statusSizeSymbol: statusSize,
                startSymbol: try symbol("den_sim_start", as: StartFn.self),
                stopSymbol: try symbol("den_sim_stop", as: StopFn.self),
                loadVolumeSymbol: try symbol("den_sim_load_volume",
                                             as: LoadVolumeFn.self),
                saveStateSymbol: try symbol("den_sim_save_state_image",
                                            as: SaveStateFn.self),
                setPacingSymbol: try symbol("den_sim_set_audio_pacing",
                                            as: SetPacingFn.self),
                advanceSymbol: try symbol("den_sim_advance_us",
                                          as: AdvanceFn.self),
                wheelSymbol: try symbol("den_sim_wheel_turn", as: WheelFn.self),
                buttonSymbol: try symbol("den_sim_button", as: ButtonFn.self),
                batterySymbol: try symbol("den_sim_set_battery",
                                          as: BatteryFn.self),
                showScreenSymbol: try symbol("den_sim_show_screen",
                                             as: ShowScreenFn.self),
                copyRGBASymbol: try symbol("den_sim_copy_rgba",
                                           as: CopyRGBAFn.self),
                pullPCMSymbol: try symbol("den_sim_pull_pcm",
                                          as: PullPCMFn.self),
                getStateSymbol: try symbol("den_sim_get_state",
                                           as: GetStateFn.self))
        } catch {
            // `symbol` closes the handle on a missing symbol; the ABI refusal
            // above closes it too. Anything else leaves it to the thrower.
            throw error
        }
    }

    // MARK: the exported calls

    /// `(uint32_t)sizeof(den_sim_status)`, checked at load against 292.
    public func statusSize() -> UInt32 {
        statusSizeSymbol()
    }

    @discardableResult
    public func start() -> Int32 {
        startSymbol()
    }

    public func stop() {
        stopSymbol()
    }

    @discardableResult
    public func loadVolume(at url: URL) -> Int32 {
        url.path.withCString { loadVolumeSymbol($0) }
    }

    @discardableResult
    public func saveStateImage(to url: URL) -> Int32 {
        url.path.withCString { saveStateSymbol($0) }
    }

    public func setAudioPacing(_ enabled: Bool) {
        setPacingSymbol(enabled ? 1 : 0)
    }

    public func advanceUS(_ delta: UInt64) {
        advanceSymbol(delta)
    }

    public func wheelTurn(_ detents: Int32) {
        wheelSymbol(detents)
    }

    public func button(_ button: SimButton, down: Bool) {
        buttonSymbol(button.rawValue, down ? 1 : 0)
    }

    public func setBattery(percent: UInt8, usbPresent: Bool, charging: Bool) {
        batterySymbol(percent, usbPresent ? 1 : 0, charging ? 1 : 0)
    }

    public func showScreen(_ screen: SimScreen) {
        showScreenSymbol(screen.rawValue)
    }

    /// The panel as RGBA8888. Returns the C library's frame hash; the same hash
    /// means the same pixels and the same backlight/display bits.
    @discardableResult
    public func copyRGBA(into buffer: UnsafeMutablePointer<UInt8>,
                         capacity: Int) -> UInt32 {
        guard capacity >= 320 * 240 * 4 else { return 0 }
        return copyRGBASymbol(buffer, UInt32(capacity))
    }

    /// Pull stereo pairs from the library's capture ring.
    ///
    /// Callable from `AVAudioSourceNode`'s render block: the C side guards the
    /// ring with its own mutex and never allocates.
    @discardableResult
    public func pullPCM(into frames: UnsafeMutablePointer<Int16>,
                        maxFrames: UInt32,
                        sampleRate: UnsafeMutablePointer<UInt32>,
                        volume255: UnsafeMutablePointer<UInt8>,
                        muted: UnsafeMutablePointer<UInt8>) -> UInt32 {
        pullPCMSymbol(frames, maxFrames, sampleRate, volume255, muted)
    }

    /// The whole status struct, decoded.
    public func readStatus() -> SimTelemetry {
        var bytes = [UInt8](repeating: 0, count: DenSimStatusLayout.size)
        bytes.withUnsafeMutableBytes { raw in
            getStateSymbol(raw.baseAddress)
        }
        return SimTelemetry(rawBytes: bytes)
    }
}

// MARK: - the interactive controller

/// What the SwiftUI simulator owns: one library, one frame pump, one audio
/// engine, and the inspection numbers the panel shows.
///
/// The display pump advances the fake clock every 16 ms and copies the panel
/// only when its hash changes. The audio engine pulls PCM from the same
/// library on its own thread; the two are kept apart by the library's mutex,
/// not by this class.
@Observable
@MainActor
public final class DenPodSimulatorController {

    // MARK: what the window observes

    public private(set) var screenImage: CGImage?
    public private(set) var isRunning = false
    public private(set) var loadError: String?
    /// The path `libdenpod_sim.dylib` was loaded from once `start()`
    /// succeeded, nil otherwise — the window's clear "the simulator library
    /// is loaded" status line, and the diagnostic when it is not.
    public private(set) var loadedLibraryPath: String?
    public private(set) var status = SimTelemetry.empty

    /// The speaker's mute, separate from the firmware's codec mute. The audio
    /// output multiplies by zero for either.
    public var audioMuted = false {
        didSet { audioOutput?.userMuted = audioMuted }
    }

    /// The hold switch's current position, as the physical contact sees it.
    public private(set) var holdActive = false

    /// What the volume source last loaded: the built-in demo or a real folder.
    public private(set) var mountedVolumeLabel = "Demo Library"

    /// A sentence for the panel after the last action.
    public private(set) var lastActionNote: String?

    /// The coordinator's hook to the `0xDF` scrobble reader.
    ///
    /// `StateLogReader` is deliberately not referenced here: the reader is
    /// another file with its own owner, and the simulator only has to hand it
    /// the image and show what it answered.
    @ObservationIgnored
    public var onImportStateImage: ((URL) async -> String)?

    // MARK: what the window does not

    @ObservationIgnored private var library: DenPodSimLibrary?
    @ObservationIgnored private var audioOutput: SimAudioOutput?
    @ObservationIgnored private var displayTask: Task<Void, Never>?
    @ObservationIgnored private var lastFrameHash: UInt32 = 0
    @ObservationIgnored private var frameBuffer = [UInt8](
        repeating: 0, count: 320 * 240 * 4)
    @ObservationIgnored private var stagingURL: URL?
    @ObservationIgnored private var stateImageURL: URL?

    public init() {}

    // MARK: lifecycle

    /// Load the dylib, boot the firmware over the fake board and start the two
    /// pumps. A missing library or a refused boot is a message in `loadError`,
    /// not a trap: the panel stays drawable.
    public func start() {
        guard !isRunning else { return }
        loadError = nil
        loadedLibraryPath = nil

        let loaded: DenPodSimLibrary
        do {
            loaded = try DenPodSimLibrary.load()
        } catch {
            loadError = error.localizedDescription
            library = nil
            isRunning = false
            return
        }

        guard loaded.start() == 0 else {
            loadError = "The simulator firmware refused to boot."
            loaded.stop()
            library = nil
            isRunning = false
            return
        }

        library = loaded
        loadedLibraryPath = loaded.path
        loaded.setAudioPacing(true)
        status = loaded.readStatus()
        lastFrameHash = 0
        isRunning = true
        refreshFrame(force: true)
        lastActionNote = "Simulator booted over the fake HAL."
        startAudio(loaded)
        startDisplayPump()
    }

    /// Stop both pumps and release the 64 MiB state partition. Safe to call
    /// more than once.
    public func stop() {
        displayTask?.cancel()
        displayTask = nil
        audioOutput?.stop()
        audioOutput = nil
        library?.stop()
        library = nil
        loadedLibraryPath = nil
        isRunning = false
        holdActive = false
        lastFrameHash = 0
        screenImage = nil
        status = .empty
        removeStaging()
        if let stateImageURL {
            try? FileManager.default.removeItem(at: stateImageURL)
            self.stateImageURL = nil
        }
        mountedVolumeLabel = "Demo Library"
    }

    /// Stop and boot the built-in demo library again.
    public func reset() {
        stop()
        start()
        lastActionNote = "Reset to the built-in demo library."
    }

    // MARK: input

    public func turnWheel(_ detents: Int32) {
        guard let library, isRunning, detents != 0 else { return }
        library.wheelTurn(detents)
        refreshAfterInput()
    }

    public func setButton(_ button: SimButton, down: Bool) {
        guard let library, isRunning else { return }
        library.button(button, down: down)
        refreshAfterInput()
    }

    /// A press and its release. The C call advances 16 ms on each edge, so a
    /// hold that has to cross the firmware's 750 ms Menu or 3 s Centre timer
    /// works: the display pump keeps the fake clock moving while the mouse is
    /// down.
    public func tapButton(_ button: SimButton) {
        setButton(button, down: true)
        setButton(button, down: false)
    }

    /// Flip the hold switch. It is a level, not a tap: the contact stays closed
    /// while the switch is on.
    public func toggleHold() {
        guard let library, isRunning else { return }
        holdActive.toggle()
        library.button(.hold, down: holdActive)
        library.advanceUS(16_667)
        status = library.readStatus()
        refreshFrame()
        lastActionNote = holdActive
            ? "Hold is on; the wheel and buttons are locked."
            : "Hold is off."
    }

    public func setBattery(percent: UInt8, usbPresent: Bool, charging: Bool) {
        guard let library, isRunning else { return }
        library.setBattery(percent: percent,
                           usbPresent: usbPresent,
                           charging: charging)
        library.advanceUS(16_667)
        status = library.readStatus()
        refreshFrame()
        lastActionNote = "Battery \(percent)%"
            + (usbPresent ? (charging ? ", USB charging." : ", USB present.") : ".")
    }

    public func jumpToScreen(_ screen: SimScreen) {
        guard let library, isRunning else { return }
        library.showScreen(screen)
        library.advanceUS(16_667)
        status = library.readStatus()
        refreshFrame(force: true)
        lastActionNote = "Screen: \(screen.displayName)."
    }

    /// Release every contact. Called when the simulator view goes away, so a
    /// press that never saw its mouse-up cannot leave a button stuck down.
    public func releaseAllButtons() {
        guard let library, isRunning else { return }
        for button in SimButton.allCases where button != .hold {
            library.button(button, down: false)
        }
        if !holdActive {
            library.button(.hold, down: false)
        }
        refreshAfterInput()
    }

    // MARK: volumes

    /// Load a real volume folder: `denpod-index`, `Playlists/`, `Covers/`,
    /// `.denpod/settings.bin` and the tracks, relative to `directoryURL`.
    @discardableResult
    public func loadVolume(at directoryURL: URL) -> Bool {
        guard let library, isRunning else {
            lastActionNote = "Start the simulator before loading a volume."
            return false
        }
        let result = library.loadVolume(at: directoryURL)
        guard result == 0 else {
            removeStaging()
            mountedVolumeLabel = "Demo Library"
            lastActionNote = "The simulator refused "
                + "\"\(directoryURL.lastPathComponent)\"; the demo library is still loaded."
            refreshFrame(force: true)
            status = library.readStatus()
            return false
        }
        removeStaging()
        mountedVolumeLabel = directoryURL.lastPathComponent
        lastActionNote = "Loaded volume \"\(mountedVolumeLabel)\"."
        library.advanceUS(16_667)
        status = library.readStatus()
        refreshFrame(force: true)
        return true
    }

    /// Stage the app's library into a temporary volume, write §9.9's index,
    /// §9.10's covers, §9.8's settings and the M3U files, then hand the root to
    /// the simulator.
    ///
    /// This is the same set of writers the real sync uses; the simulator is a
    /// second reader of the same on-disk contract, not a second format.
    public func loadStagedLibrary(tracks: [Track],
                                  stagedFiles: [ContentHash: URL],
                                  playlists: [DenPodPlaylist],
                                  settings: DeviceSettings,
                                  cachedArtwork: (ContentHash) -> Data? = { _ in nil }) async -> String {
        guard let library, isRunning else {
            return "Start the simulator before loading a staged library."
        }

        // Keep the volume that is already loaded until the new one is complete:
        // a staging failure must not leave the C library pointing at a folder
        // this method has just deleted.
        let previousStaging = stagingURL
        stagingURL = nil
        let root = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-sim-\(UUID().uuidString)",
                                    isDirectory: true)
        do {
            try FileManager.default.createDirectory(at: root,
                                                    withIntermediateDirectories: true)
        } catch {
            stagingURL = previousStaging
            return "The staging folder could not be created: "
                + error.localizedDescription
        }
        stagingURL = root

        func abandon(_ note: String) -> String {
            try? FileManager.default.removeItem(at: root)
            stagingURL = previousStaging
            lastActionNote = note
            return note
        }

        var records: [DenPodIndexTrack] = []
        var coverCount = 0
        var skipped = 0

        for track in tracks {
            guard let source = stagedFiles[track.contentHash] else {
                skipped += 1
                continue
            }
            let path = Self.stagedPath(for: track)
            let destination = root.appendingPathComponent(path)
            do {
                try place(source, at: destination)
            } catch {
                skipped += 1
                continue
            }

            let facts = await Self.stagedFacts(for: source)
            let record = DenPodIndexTrack(
                contentHash: track.contentHash,
                path: path,
                artist: facts.artist,
                album: facts.album,
                title: facts.title,
                lengthBytes: track.bytes,
                durationMilliseconds: facts.durationMilliseconds,
                track: facts.track,
                disc: facts.disc,
                year: facts.year,
                format: track.format,
                bitrateKilobits: 0)
            records.append(record)

            if let art = await CoverArt.imageData(for: source) ?? cachedArtwork(track.contentHash),
               let images = DenPodCoverWriter.coverData(from: art),
               (try? DenPodCoverWriter.write(images,
                                             hash64: record.contentHashLow,
                                             to: root)) != nil {
                coverCount += 1
            }
        }

        guard !records.isEmpty else {
            return abandon(
                "No staged track had a readable source file; the loaded library is unchanged.")
        }

        do {
            try DenPodIndexWriter.write(
                records,
                to: root.appendingPathComponent(DenPodIndexWriter.fileName))
            try DeviceSettingsStore.write(settings, to: root)
            try PlaylistDirectory.sync(playlists, to: root)
        } catch {
            return abandon("The staged volume could not be written: "
                + error.localizedDescription)
        }

        guard library.loadVolume(at: root) == 0 else {
            // The C library has restored its demo library, so neither the
            // failed staging root nor the previous one is in use now.
            try? FileManager.default.removeItem(at: root)
            if let previousStaging {
                try? FileManager.default.removeItem(at: previousStaging)
            }
            stagingURL = nil
            mountedVolumeLabel = "Demo Library"
            let note = "The simulator refused the staged volume; the demo library is still loaded."
            lastActionNote = note
            refreshFrame(force: true)
            status = library.readStatus()
            return note
        }

        if let previousStaging {
            try? FileManager.default.removeItem(at: previousStaging)
        }
        mountedVolumeLabel = "Staged Library"
        lastActionNote = "Loaded \(records.count) staged track"
            + (records.count == 1 ? "" : "s")
            + (coverCount > 0 ? " with \(coverCount) cover"
                + (coverCount == 1 ? "" : "s") : "")
            + (skipped > 0 ? " (\(skipped) skipped)" : "")
            + "."
        library.advanceUS(16_667)
        status = library.readStatus()
        refreshFrame(force: true)
        return lastActionNote ?? ""
    }

    /// Write the 64 MiB `0xDF` state partition to a temporary file, for the
    /// scrobble reader the coordinator wires through `onImportStateImage`.
    public func exportStateImageToTemp() -> URL? {
        guard let library, isRunning else {
            lastActionNote = "Start the simulator before exporting its state image."
            return nil
        }
        if let previous = stateImageURL {
            try? FileManager.default.removeItem(at: previous)
            stateImageURL = nil
        }
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-state-\(UUID().uuidString).bin")
        guard library.saveStateImage(to: url) == 0 else {
            lastActionNote = "The state image could not be written."
            return nil
        }
        stateImageURL = url
        lastActionNote = "State image written (64 MiB)."
        return url
    }

    // MARK: frames

    /// Copy the panel and rebuild the image only when its hash changed.
    @discardableResult
    private func refreshFrame(force: Bool = false) -> Bool {
        guard let library, isRunning else { return false }
        let hash = frameBuffer.withUnsafeMutableBytes { raw -> UInt32 in
            guard let base = raw.bindMemory(to: UInt8.self).baseAddress else {
                return 0
            }
            return library.copyRGBA(into: base, capacity: raw.count)
        }
        guard hash != 0 else { return false }
        if !force && hash == lastFrameHash { return false }
        lastFrameHash = hash
        screenImage = Self.image(from: frameBuffer)
        return true
    }

    private func refreshAfterInput() {
        guard let library, isRunning else { return }
        refreshFrame()
        status = library.readStatus()
    }

    /// sRGB RGBA8888 at the panel's own 320x240; the view scales it to 640x480
    /// with nearest-neighbour interpolation.
    private static func image(from bytes: [UInt8]) -> CGImage? {
        let data = Data(bytes)
        guard let provider = CGDataProvider(data: data as CFData) else {
            return nil
        }
        let space = CGColorSpace(name: CGColorSpace.sRGB)
            ?? CGColorSpaceCreateDeviceRGB()
        return CGImage(width: 320,
                       height: 240,
                       bitsPerComponent: 8,
                       bitsPerPixel: 32,
                       bytesPerRow: 320 * 4,
                       space: space,
                       bitmapInfo: CGBitmapInfo(
                           rawValue: CGImageAlphaInfo.noneSkipLast.rawValue),
                       provider: provider,
                       decode: nil,
                       shouldInterpolate: false,
                       intent: .defaultIntent)
    }

    // MARK: pumps

    private func startDisplayPump() {
        displayTask?.cancel()
        displayTask = Task { @MainActor [weak self] in
            let clock = ContinuousClock()
            let interval = Duration.microseconds(16_667)
            var previous = clock.now - interval
            var tick = 0
            while !Task.isCancelled {
                guard let self, let library = self.library, self.isRunning else {
                    break
                }
                let start = clock.now
                // Include decode and presentation time. Bound catch-up after
                // sleep so a suspended window never replays a long backlog.
                let elapsed = min(start - previous, .milliseconds(80))
                previous = start
                library.advanceUS(UInt64(elapsed.components.attoseconds / 1_000_000_000_000))
                tick += 1
                let changed = self.refreshFrame()
                if changed || tick % 6 == 0 {
                    self.status = library.readStatus()
                }
                do {
                    try await clock.sleep(until: start + interval, tolerance: .microseconds(400))
                } catch {
                    break
                }
            }
        }
    }

    private func startAudio(_ library: DenPodSimLibrary) {
        let output = SimAudioOutput { frames, maxFrames, rate, volume, muted in
            library.pullPCM(into: frames,
                            maxFrames: maxFrames,
                            sampleRate: rate,
                            volume255: volume,
                            muted: muted)
        }
        output.userMuted = audioMuted
        output.start()
        audioOutput = output

        if !output.isActive {
            // No device (a Mac with no output, or `swift test` in a bare
            // session): keep the UI moving instead of stalling on a ring no
            // one drains. §14.7's audio promises stay on the device bench.
            library.setAudioPacing(false)
            lastActionNote = "Audio output unavailable"
                + (output.lastError.map { ": \($0)" } ?? "")
                + ". The screen runs unpaced."
        }
    }

    // MARK: staging helpers

    private func place(_ source: URL, at destination: URL) throws {
        let manager = FileManager.default
        try manager.createDirectory(at: destination.deletingLastPathComponent(),
                                    withIntermediateDirectories: true)
        if manager.fileExists(atPath: destination.path) {
            try manager.removeItem(at: destination)
        }
        do {
            try manager.createSymbolicLink(at: destination,
                                           withDestinationURL: source)
        } catch {
            try manager.copyItem(at: source, to: destination)
        }
    }

    private func removeStaging() {
        if let stagingURL {
            try? FileManager.default.removeItem(at: stagingURL)
        }
        stagingURL = nil
    }

    /// A safe path inside the staged volume. `Track.path` is already relative
    /// to the music volume, but the simulator reads a real directory tree, so a
    /// traversal or an absolute path has to become a path under it.
    private nonisolated static func stagedPath(for track: Track) -> String {
        if let path = try? PlaylistCodec.normalizeTrackPath(track.path),
           !path.isEmpty {
            return path
        }
        let ext = (track.path as NSString).pathExtension
        let suffix = ext.isEmpty ? "audio" : ext
        return "Music/\(track.contentHash.hex).\(suffix)"
    }

    // MARK: metadata and art, from the file's own tags

    private struct StagedFacts: Sendable {
        let title: String
        let artist: String
        let album: String
        let year: UInt16
        let track: UInt16
        let disc: UInt16
        let durationMilliseconds: UInt64
    }

    private nonisolated static func stagedFacts(for url: URL) async -> StagedFacts {
        await Task.detached(priority: .utility) {
            let asset = AVURLAsset(url: url)
            var title = ""
            var artist = ""
            var album = ""
            var year: UInt16 = 0
            var durationMilliseconds: UInt64 = 0
            let numbers = DenPodIndexWriter.numbers(at: url)

            if let duration = try? await asset.load(.duration) {
                let seconds = duration.seconds
                if seconds.isFinite, seconds > 0 {
                    durationMilliseconds = UInt64((seconds * 1000).rounded())
                }
            }

            if let items = try? await asset.load(.commonMetadata) {
                for item in items {
                    guard let key = item.commonKey,
                          let text = try? await item.load(.stringValue) else {
                        continue
                    }
                    switch key {
                    case .commonKeyTitle:
                        title = text
                    case .commonKeyArtist:
                        artist = text
                    case .commonKeyAlbumName:
                        album = text
                    case .commonKeyCreationDate:
                        let digits = text.prefix(4)
                        if digits.count == 4 { year = UInt16(digits) ?? 0 }
                    default:
                        break
                    }
                }
            }

            return StagedFacts(title: title,
                               artist: artist,
                               album: album,
                               year: year,
                               track: numbers.track,
                               disc: numbers.disc,
                               durationMilliseconds: durationMilliseconds)
        }.value
    }

}
