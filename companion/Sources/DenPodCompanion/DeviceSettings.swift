// DenPod companion — device settings stored in `.denpod/settings.json` and
// `.denpod/settings.bin`.
//
// The 64-byte binary layout mirrors `firmware/den_prefs.c`
// (`den_prefs_decode_settings_bin`) so the firmware can import settings on
// unmount with a CRC-32C check and never parse JSON in flash.

import Foundation

/// Settings synchronised between the Mac companion and `.denpod/settings.{json,bin}`.
public struct DeviceSettings: Codable, Equatable, Sendable {
    public enum RepeatMode: UInt8, Codable, CaseIterable, Identifiable, Sendable {
        case off = 0
        case all = 1
        case one = 2

        public var id: UInt8 { rawValue }

        public var displayName: String {
            switch self {
            case .off: return "Off"
            case .all: return "All"
            case .one: return "One"
            }
        }
    }

    public enum ReplayGainMode: UInt8, Codable, CaseIterable, Identifiable, Sendable {
        case off = 0
        case track = 1
        case album = 2

        public var id: UInt8 { rawValue }

        public var displayName: String {
            switch self {
            case .off: return "Off"
            case .track: return "Track"
            case .album: return "Album"
            }
        }
    }

    /// The five playback rates `settings.bin` byte 36 carries
    /// (`DEN_PREFS_SETTINGS_BIN_SPEED_OFFSET` in `firmware/den_prefs.h`).
    ///
    /// The raw value is the firmware's own level index and the labels are
    /// `shared/ui/den_ui_router_settings.c`'s `den_ui_settings_speed` row
    /// verbatim. `rate` is the Q16.16 step over 65536 from
    /// `shared/services/audio/den_audio_speed.c`'s table
    /// (`{65536, 55706, 75366, 81920, 98304}`). The C decoder refuses a byte
    /// at or above `DEN_PREFS_PLAYBACK_SPEED_LEVELS` (5), so `decodeBinary`
    /// refuses anything outside these five cases rather than clamping it.
    /// Byte 36 was reserved zero before the setting existed, so an old binary
    /// decodes to `.normal` and the binary version stays 1.
    public enum DevicePlaybackSpeed: UInt8, Codable, CaseIterable, Identifiable, Sendable {
        case normal = 0
        case slow = 1
        case brisk = 2
        case fast = 3
        case fastest = 4

        public var id: UInt8 { rawValue }

        /// The playback rate as a multiplier; 1.0 is unity.
        public var rate: Double {
            switch self {
            case .normal: return 1.0
            case .slow: return 0.85
            case .brisk: return 1.15
            case .fast: return 1.25
            case .fastest: return 1.5
            }
        }

        /// The firmware settings row's own label.
        public var displayName: String {
            switch self {
            case .normal: return "1.0x"
            case .slow: return "0.85x"
            case .brisk: return "1.15x"
            case .fast: return "1.25x"
            case .fastest: return "1.5x"
            }
        }
    }

    /// The six volume-limit levels `settings.bin` byte 12 carries
    /// (`volumeLimitByteOffset`) and the device's state log stores under
    /// `DEN_PREFS_KEY_VOLUME_LIMIT`.
    ///
    /// The raw value is the firmware's own level index, bounded by
    /// `DEN_PREFS_VOLUME_LIMIT_LEVELS` (6) in `firmware/den_prefs.h`. Raw 1 is
    /// the legacy Off/On flag's "on": the wire used to carry only 0 or 1, and
    /// "on" has always meant the 80% cap — the firmware's own settings row
    /// still labels that index "On" (`den_ui_settings_volume_limits` in
    /// `shared/ui/den_ui_router_settings.c`), while 2...5 are the finer 60%,
    /// 70%, 85% and 90% caps. `decodeBinary` refuses a byte outside these six
    /// cases rather than clamping it, exactly as it refuses an unknown
    /// playback-speed byte.
    public enum VolumeLimitLevel: UInt8, CaseIterable, Codable, Equatable, Sendable {
        case off = 0
        case percent80 = 1
        case percent60 = 2
        case percent70 = 3
        case percent85 = 4
        case percent90 = 5

        /// The picker's order: Off, then the caps ascending by percentage.
        /// (`allCases` is declaration order, which follows the wire index.)
        public static var orderedCases: [VolumeLimitLevel] {
            [.off, .percent60, .percent70, .percent80, .percent85, .percent90]
        }

        public var displayName: String {
            switch self {
            case .off: return "Off"
            case .percent80: return "80%"
            case .percent60: return "60%"
            case .percent70: return "70%"
            case .percent85: return "85%"
            case .percent90: return "90%"
            }
        }
    }

    public enum BacklightTimeout: UInt8, Codable, CaseIterable, Identifiable, Sendable {
        case seconds5 = 0
        case seconds15 = 1
        case seconds30 = 2
        case seconds60 = 3
        case alwaysOn = 4

        public var id: UInt8 { rawValue }

        public var seconds: Int {
            switch self {
            case .seconds5: return 5
            case .seconds15: return 15
            case .seconds30: return 30
            case .seconds60: return 60
            case .alwaysOn: return 0
            }
        }

        public var displayName: String {
            switch self {
            case .seconds5: return "5 seconds"
            case .seconds15: return "15 seconds"
            case .seconds30: return "30 seconds"
            case .seconds60: return "60 seconds"
            case .alwaysOn: return "Always on"
            }
        }

        public init(seconds: Int) {
            switch seconds {
            case 5: self = .seconds5
            case 15: self = .seconds15
            case 30: self = .seconds30
            case 60: self = .seconds60
            case 0: self = .alwaysOn
            default: self = .seconds15
            }
        }
    }

    /// When the battery icon is shown on the DenPod's status bar (byte 33 of
    /// `settings.bin`, JSON key `batteryIconVisibility`). Byte 0 in an old
    /// binary is the legacy value and decodes to `.whenCharging`.
    public enum BatteryIconVisibility: UInt8, CaseIterable, Codable, Hashable,
                                       Identifiable, Sendable {
        case whenCharging = 0
        case always = 1

        public var id: UInt8 { rawValue }

        public var displayName: String {
            switch self {
            case .whenCharging: return "When charging"
            case .always: return "Always"
            }
        }
    }

    /// The backlight's four brightness steps.
    ///
    /// The raw value is the byte `settings.bin` stores at offset 23 (`1…4`);
    /// `level` is the firmware's own PWM step for it. `optionIndex` is the
    /// 0-based position a picker shows, the same order the firmware's backlight
    /// option list uses.
    public enum BacklightBrightness: UInt8, Codable, Equatable, Sendable,
                                      CaseIterable, Identifiable {
        case low = 1
        case medium = 2
        case high = 3
        case max = 4

        public var id: UInt8 { rawValue }

        public var level: UInt8 {
            switch self {
            case .low: return 0x10
            case .medium: return 0x20
            case .high: return 0x30
            case .max: return 0x3F
            }
        }

        public var percent: Int {
            switch self {
            case .low: return 25
            case .medium: return 50
            case .high: return 75
            case .max: return 100
            }
        }

        /// 0…3, matching the firmware's backlight option index.
        public var optionIndex: Int { Int(rawValue) - 1 }

        public var displayName: String { "\(percent)%" }

        public init(percent: Int) {
            switch percent {
            case 25: self = .low
            case 50: self = .medium
            case 75: self = .high
            case 100: self = .max
            default: self = .medium
            }
        }
    }

    public enum EQPreset: UInt8, Codable, CaseIterable, Identifiable, Sendable {
        case off = 0
        case flat = 1
        case warm = 2
        case rock = 3
        case jazz = 4
        case classical = 5
        case vocal = 6

        public var id: UInt8 { rawValue }

        public var displayName: String {
            switch self {
            case .off: return "Off"
            case .flat: return "Flat"
            case .warm: return "Warm"
            case .rock: return "Rock"
            case .jazz: return "Jazz"
            case .classical: return "Classical"
            case .vocal: return "Vocal"
            }
        }

        public init(displayName: String) {
            self = Self.allCases.first {
                $0.displayName.caseInsensitiveCompare(displayName) == .orderedSame
            } ?? .off
        }
    }

    public enum CodecError: Error, Equatable, LocalizedError {
        case invalidLength(Int)
        case badMagic(UInt32)
        case unsupportedVersion(UInt16)
        case checksumMismatch(expected: UInt32, actual: UInt32)
        case invalidField(String)

        public var errorDescription: String? {
            switch self {
            case .invalidLength(let count):
                return "settings.bin must be 64 bytes (got \(count))"
            case .badMagic(let found):
                return String(format: "unexpected settings.bin magic 0x%08X", found)
            case .unsupportedVersion(let version):
                return "unsupported settings.bin version \(version)"
            case .checksumMismatch:
                return "settings.bin failed its CRC-32C check"
            case .invalidField(let name):
                return "settings.bin has an invalid \(name)"
            }
        }
    }

    public static let binaryBytes = 64
    public static let binaryMagic: UInt32 = 0x5453_4E44  // "DNST" LE
    public static let binaryVersion: UInt16 = 1
    public static let flagEQCustomActive: UInt16 = 0x0001
    public static let eqBandCount = 5
    public static let eqMinDB: Int8 = -12
    public static let eqMaxDB: Int8 = 12
    /// `settings.bin` byte 12, the volume limit. The domain is the six
    /// `VolumeLimitLevel` cases (`0...5`, bounded by
    /// `DEN_PREFS_VOLUME_LIMIT_LEVELS` in `firmware/den_prefs.h`): byte 1 is
    /// the legacy Off/On flag's "on" and means the 80% cap, so a binary written
    /// by an older companion still decodes to the same level here.
    public static let volumeLimitByteOffset = 12
    /// `settings.bin` byte 36, the playback speed level
    /// (`DEN_PREFS_SETTINGS_BIN_SPEED_OFFSET`). Domain `0...4`.
    public static let playbackSpeedByteOffset = 36

    public var accentIndex: UInt8
    public var backlight: BacklightTimeout
    public var brightness: BacklightBrightness
    public var shuffle: Bool
    public var repeatMode: RepeatMode
    /// The volume limit as one of the firmware's six levels (byte 12).
    public var volumeLimitLevel: VolumeLimitLevel
    /// Backwards-compatible Off/On view of `volumeLimitLevel`: the legacy
    /// wire flag's "on" always meant the 80% cap, so `true` maps to
    /// `.percent80` and any level above Off reads back as `true`.
    public var volumeLimit: Bool {
        get { volumeLimitLevel != .off }
        set { volumeLimitLevel = newValue ? .percent80 : .off }
    }
    public var eqPreset: EQPreset
    public var volume255: UInt8
    public var albumViewList: Bool
    public var showFormat: Bool
    public var replayGain: ReplayGainMode
    public var eqCustomActive: Bool
    public var eqCustomDB: [Int8]
    public var updatedUnixSeconds: UInt64
    /// Companion sleep timer in minutes: one of 0 (off), 10 through 120 in tens.
    /// Stored in `settings.bin` byte 32, which was reserved zero before the
    /// setting existed, so byte 0 in an old binary decodes to off here and
    /// the firmware's version stays 1. Assignment through the memberwise
    /// init is clamped/snapped to the allowed set (see
    /// `clampedSleepTimerMinutes`); the binary decoder instead refuses a
    /// byte outside the set, mirroring the brightness byte at offset 23.
    public var sleepTimerMinutes: Int
    /// Bytes 34 and 35 default to zero on older devices.
    public enum PlayerLayout: UInt8, Codable, CaseIterable, Sendable {
        case besideCover, sleeve
    }

    public enum ProgressStyle: UInt8, Codable, CaseIterable, Sendable {
        case studio, playhead, waveform
    }

    public var playerLayout: PlayerLayout
    public var progressStyle: ProgressStyle
    /// Battery icon visibility in `settings.bin` byte 33 (after the sleep
    /// timer at byte 32; bytes 24..31 are `updatedUnixSeconds` and are not
    /// touched by this setting).
    public var batteryIconVisibility: BatteryIconVisibility
    /// The playback rate in `settings.bin` byte 36. Zero (1.0x) is both the
    /// default and the value an older binary carries in its reserved byte.
    public var playbackSpeed: DevicePlaybackSpeed

    public init(
        accentIndex: UInt8 = 0,
        backlight: BacklightTimeout = .seconds15,
        brightness: BacklightBrightness = .medium,
        shuffle: Bool = false,
        repeatMode: RepeatMode = .off,
        volumeLimit: Bool = false,
        volumeLimitLevel: VolumeLimitLevel? = nil,
        eqPreset: EQPreset = .off,
        volume255: UInt8 = 200,
        albumViewList: Bool = false,
        showFormat: Bool = true,
        replayGain: ReplayGainMode = .off,
        eqCustomActive: Bool = false,
        eqCustomDB: [Int8] = [0, 0, 0, 0, 0],
        updatedUnixSeconds: UInt64 = 0,
        sleepTimerMinutes: Int = 0,
        batteryIconVisibility: BatteryIconVisibility = .whenCharging,
        playerLayout: PlayerLayout = .besideCover,
        progressStyle: ProgressStyle = .studio,
        playbackSpeed: DevicePlaybackSpeed = .normal
    ) {
        self.accentIndex = min(accentIndex, 4)
        self.backlight = backlight
        self.brightness = brightness
        self.shuffle = shuffle
        self.repeatMode = repeatMode
        // An explicit level wins over the legacy Bool; the Bool's "on" has
        // always meant the 80% cap, so old callers keep their exact wire byte.
        self.volumeLimitLevel = volumeLimitLevel ?? (volumeLimit ? .percent80 : .off)
        self.eqPreset = eqPreset
        self.volume255 = volume255
        self.albumViewList = albumViewList
        self.showFormat = showFormat
        self.replayGain = replayGain
        self.eqCustomActive = eqCustomActive
        self.eqCustomDB = Self.clampedEQBands(eqCustomDB)
        self.updatedUnixSeconds = updatedUnixSeconds
        self.sleepTimerMinutes = Self.clampedSleepTimerMinutes(sleepTimerMinutes)
        self.playerLayout = playerLayout
        self.progressStyle = progressStyle
        self.batteryIconVisibility = batteryIconVisibility
        self.playbackSpeed = playbackSpeed
    }

    private enum CodingKeys: String, CodingKey {
        case accentIndex
        case backlight
        case brightness
        case shuffle
        case repeatMode
        case volumeLimit
        case volumeLimitLevel
        case eqPreset
        case volume255
        case albumViewList
        case showFormat
        case replayGain
        case eqCustomActive
        case eqCustomDB
        case updatedUnixSeconds
        case sleepTimerMinutes
        case batteryIconVisibility, playerLayout, progressStyle
        case playbackSpeed
    }

    /// `settings.json` is read from volumes written by older companions, so a
    /// missing `brightness` key keeps the firmware's middle step instead of
    /// failing the whole decode, a missing `sleepTimerMinutes` key keeps the
    /// timer off, and a missing `volumeLimitLevel` key falls back to the
    /// legacy `volumeLimit` Off/On Bool (whose "on" meant the 80% cap) before
    /// defaulting to Off. `encode(to:)` writes every key, including both
    /// `volumeLimitLevel` and the legacy `volumeLimit` Bool, so a settings
    /// file this companion writes still decodes in an older one. Decoding goes
    /// through the memberwise init, so clamping and snapping apply on this
    /// path too.
    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        let volumeLimitLevel: VolumeLimitLevel
        if let level = try container.decodeIfPresent(VolumeLimitLevel.self,
                                                     forKey: .volumeLimitLevel) {
            volumeLimitLevel = level
        } else if let legacy = try container.decodeIfPresent(Bool.self,
                                                             forKey: .volumeLimit) {
            volumeLimitLevel = legacy ? .percent80 : .off
        } else {
            volumeLimitLevel = .off
        }
        self.init(
            accentIndex: try container.decode(UInt8.self, forKey: .accentIndex),
            backlight: try container.decode(BacklightTimeout.self, forKey: .backlight),
            brightness: try container.decodeIfPresent(BacklightBrightness.self,
                                                      forKey: .brightness) ?? .medium,
            shuffle: try container.decode(Bool.self, forKey: .shuffle),
            repeatMode: try container.decode(RepeatMode.self, forKey: .repeatMode),
            volumeLimitLevel: volumeLimitLevel,
            eqPreset: try container.decode(EQPreset.self, forKey: .eqPreset),
            volume255: try container.decode(UInt8.self, forKey: .volume255),
            albumViewList: try container.decode(Bool.self, forKey: .albumViewList),
            showFormat: try container.decode(Bool.self, forKey: .showFormat),
            replayGain: try container.decode(ReplayGainMode.self, forKey: .replayGain),
            eqCustomActive: try container.decode(Bool.self, forKey: .eqCustomActive),
            eqCustomDB: try container.decode([Int8].self, forKey: .eqCustomDB),
            updatedUnixSeconds: try container.decode(UInt64.self, forKey: .updatedUnixSeconds),
            sleepTimerMinutes: try container.decodeIfPresent(Int.self,
                                                             forKey: .sleepTimerMinutes) ?? 0,
            batteryIconVisibility: try container.decodeIfPresent(
                BatteryIconVisibility.self, forKey: .batteryIconVisibility)
                ?? .whenCharging,
            playerLayout: try container.decodeIfPresent(PlayerLayout.self, forKey: .playerLayout) ?? .besideCover,
            progressStyle: try container.decodeIfPresent(ProgressStyle.self, forKey: .progressStyle) ?? .studio,
            playbackSpeed: try container.decodeIfPresent(DevicePlaybackSpeed.self, forKey: .playbackSpeed) ?? .normal
        )
    }

    /// Writes every key, including the legacy `volumeLimit` Off/On Bool next
    /// to `volumeLimitLevel`: an older companion reads only the Bool, and its
    /// "on" is exactly the 80% cap this level carries, so the file stays
    /// readable in both directions.
    public func encode(to encoder: Encoder) throws {
        var container = encoder.container(keyedBy: CodingKeys.self)
        try container.encode(accentIndex, forKey: .accentIndex)
        try container.encode(backlight, forKey: .backlight)
        try container.encode(brightness, forKey: .brightness)
        try container.encode(shuffle, forKey: .shuffle)
        try container.encode(repeatMode, forKey: .repeatMode)
        try container.encode(volumeLimitLevel, forKey: .volumeLimitLevel)
        try container.encode(volumeLimit, forKey: .volumeLimit)
        try container.encode(eqPreset, forKey: .eqPreset)
        try container.encode(volume255, forKey: .volume255)
        try container.encode(albumViewList, forKey: .albumViewList)
        try container.encode(showFormat, forKey: .showFormat)
        try container.encode(replayGain, forKey: .replayGain)
        try container.encode(eqCustomActive, forKey: .eqCustomActive)
        try container.encode(eqCustomDB, forKey: .eqCustomDB)
        try container.encode(updatedUnixSeconds, forKey: .updatedUnixSeconds)
        try container.encode(sleepTimerMinutes, forKey: .sleepTimerMinutes)
        try container.encode(batteryIconVisibility, forKey: .batteryIconVisibility)
        try container.encode(playerLayout, forKey: .playerLayout)
        try container.encode(progressStyle, forKey: .progressStyle)
        try container.encode(playbackSpeed, forKey: .playbackSpeed)
    }

    /// The sleep-timer values the picker offers, in minutes: 0 is off.
    public static let sleepTimerMinutesOptions = Array(stride(from: 0, through: 120, by: 10))

    /// Clamp to 0…120 and snap to the nearest offered value (a tie goes to
    /// the smaller one). This is the programmatic and JSON path; the binary
    /// path refuses a byte outside the set instead of snapping it.
    public static func clampedSleepTimerMinutes(_ minutes: Int) -> Int {
        let clamped = min(max(minutes, 0), 120)
        var best = 0
        var bestDistance = Int.max
        for option in sleepTimerMinutesOptions {
            let distance = abs(option - clamped)
            if distance < bestDistance {
                best = option
                bestDistance = distance
            }
        }
        return best
    }

    public static func clampedEQBands(_ bands: [Int8]) -> [Int8] {
        var result = [Int8](repeating: 0, count: eqBandCount)
        for index in 0..<min(bands.count, eqBandCount) {
            result[index] = min(max(bands[index], eqMinDB), eqMaxDB)
        }
        return result
    }

    public func encodeBinary() -> Data {
        var block = [UInt8](repeating: 0, count: Self.binaryBytes)
        let clampedAccent = min(accentIndex, 4)
        let clampedBands = Self.clampedEQBands(eqCustomDB)
        let flags: UInt16 = eqCustomActive ? Self.flagEQCustomActive : 0

        RecordBytes.put(Self.binaryMagic, into: &block, at: 0)
        RecordBytes.put(Self.binaryVersion, into: &block, at: 4)
        RecordBytes.put(flags, into: &block, at: 6)
        block[8] = clampedAccent
        block[9] = backlight.rawValue
        block[10] = shuffle ? 1 : 0
        block[11] = repeatMode.rawValue
        block[Self.volumeLimitByteOffset] = volumeLimitLevel.rawValue
        block[13] = eqPreset.rawValue
        block[14] = volume255
        block[15] = albumViewList ? 1 : 0
        block[16] = showFormat ? 1 : 0
        block[17] = replayGain.rawValue
        for index in 0..<Self.eqBandCount {
            block[18 + index] = UInt8(bitPattern: clampedBands[index])
        }
        block[23] = brightness.rawValue
        RecordBytes.put(updatedUnixSeconds, into: &block, at: 24)
        // Byte 32 was reserved zero before the sleep timer existed; writing
        // the clamped minutes there keeps version 1 readable by old firmware,
        // which simply never reads it.
        block[32] = UInt8(Self.clampedSleepTimerMinutes(sleepTimerMinutes))
        block[33] = batteryIconVisibility.rawValue
        block[34] = playerLayout.rawValue
        block[35] = progressStyle.rawValue
        // Byte 36 was reserved zero before playback speed existed; zero is
        // both that legacy value and 1.0x, so version 1 stays readable by
        // old firmware, which simply never reads the byte.
        block[Self.playbackSpeedByteOffset] = playbackSpeed.rawValue

        let crc = RecordCRC32C.checksum(block[0..<60], seed: 0)
        RecordBytes.put(crc, into: &block, at: 60)
        return Data(block)
    }

    public static func decodeBinary(_ data: Data) throws -> DeviceSettings {
        guard data.count == binaryBytes else {
            throw CodecError.invalidLength(data.count)
        }
        let block = [UInt8](data)
        let magic = RecordBytes.u32(block, at: 0)
        guard magic == binaryMagic else {
            throw CodecError.badMagic(magic)
        }
        let version = RecordBytes.u16(block, at: 4)
        guard version == binaryVersion else {
            throw CodecError.unsupportedVersion(version)
        }

        let storedCRC = RecordBytes.u32(block, at: 60)
        let actualCRC = RecordCRC32C.checksum(block[0..<60], seed: 0)
        guard storedCRC == actualCRC else {
            throw CodecError.checksumMismatch(expected: actualCRC, actual: storedCRC)
        }

        guard block[8] <= 4 else {
            throw CodecError.invalidField("accent")
        }
        guard let backlight = BacklightTimeout(rawValue: block[9]) else {
            throw CodecError.invalidField("backlight")
        }
        guard let repeatMode = RepeatMode(rawValue: block[11]) else {
            throw CodecError.invalidField("repeatMode")
        }
        // Byte 12 is the volume limit: one of the six VolumeLimitLevel cases
        // (0...5, bounded by DEN_PREFS_VOLUME_LIMIT_LEVELS). A byte outside
        // the six levels is refused rather than clamped to a guessed level,
        // exactly as an unknown playback-speed byte is; byte 1 remains the
        // legacy Off/On flag's "on" and decodes to the 80% cap.
        guard let volumeLimitLevel = VolumeLimitLevel(rawValue: block[Self.volumeLimitByteOffset]) else {
            throw CodecError.invalidField("volumeLimit")
        }
        guard let eqPreset = EQPreset(rawValue: block[13]) else {
            throw CodecError.invalidField("eqPreset")
        }
        guard let replayGain = ReplayGainMode(rawValue: block[17]) else {
            throw CodecError.invalidField("replayGain")
        }
        let brightness: BacklightBrightness
        if block[23] == 0 {
            // Byte 23 was reserved zero before the setting existed; an old
            // settings.bin therefore means the firmware's middle step.
            brightness = .medium
        } else if let value = BacklightBrightness(rawValue: block[23]) {
            brightness = value
        } else {
            throw CodecError.invalidField("brightness")
        }
        // Byte 32 was reserved zero before the sleep timer existed, so 0 is
        // both the legacy value and Off; any byte outside the offered set is
        // refused, exactly as an unknown brightness byte is.
        guard Self.sleepTimerMinutesOptions.contains(Int(block[32])) || [15, 45].contains(block[32]) else {
            throw CodecError.invalidField("sleepTimer")
        }
        // Byte 33 was reserved zero before this setting existed, so the legacy
        // 0 naturally decodes to `.whenCharging`; any other unknown byte is
        // refused rather than guessed at.
        guard let batteryIconVisibility = BatteryIconVisibility(rawValue: block[33]) else {
            throw CodecError.invalidField("batteryIconVisibility")
        }

        guard let playerLayout = PlayerLayout(rawValue: block[34]) else {
            throw CodecError.invalidField("playerLayout")
        }
        guard let progressStyle = ProgressStyle(rawValue: block[35]) else {
            throw CodecError.invalidField("progressStyle")
        }
        // Byte 36 carries the playback speed level; the C decoder refuses
        // anything at or above DEN_PREFS_PLAYBACK_SPEED_LEVELS (5), so an
        // unknown byte is refused here too rather than clamped to 1.0x.
        guard let playbackSpeed = DevicePlaybackSpeed(rawValue: block[Self.playbackSpeedByteOffset]) else {
            throw CodecError.invalidField("playbackSpeed")
        }
        let flags = RecordBytes.u16(block, at: 6)
        var bands = [Int8](repeating: 0, count: eqBandCount)
        for index in 0..<eqBandCount {
            let signed = Int8(bitPattern: block[18 + index])
            bands[index] = min(max(signed, eqMinDB), eqMaxDB)
        }

        return DeviceSettings(
            accentIndex: block[8],
            backlight: backlight,
            brightness: brightness,
            shuffle: block[10] != 0,
            repeatMode: repeatMode,
            volumeLimitLevel: volumeLimitLevel,
            eqPreset: eqPreset,
            volume255: block[14],
            albumViewList: block[15] != 0,
            showFormat: block[16] != 0,
            replayGain: replayGain,
            eqCustomActive: (flags & flagEQCustomActive) != 0,
            eqCustomDB: bands,
            updatedUnixSeconds: RecordBytes.u64(block, at: 24),
            sleepTimerMinutes: Int(block[32]),
            batteryIconVisibility: batteryIconVisibility,
            playerLayout: playerLayout,
            progressStyle: progressStyle,
            playbackSpeed: playbackSpeed
        )
    }
}

/// The battery icon visibility setting, also reachable without the
/// `DeviceSettings` prefix.
public typealias BatteryIconVisibility = DeviceSettings.BatteryIconVisibility

/// The playback speed setting, also reachable without the `DeviceSettings`
/// prefix.
public typealias DevicePlaybackSpeed = DeviceSettings.DevicePlaybackSpeed

/// Reads and writes `.denpod/settings.json` and `.denpod/settings.bin` on a device volume.
public enum DeviceSettingsStore {
    public static let directoryName = ".denpod"
    public static let jsonFileName = "settings.json"
    public static let binaryFileName = "settings.bin"

    public static func directoryURL(for mountURL: URL) -> URL {
        mountURL.appendingPathComponent(directoryName, isDirectory: true)
    }

    public static func jsonURL(for mountURL: URL) -> URL {
        directoryURL(for: mountURL).appendingPathComponent(jsonFileName)
    }

    public static func binaryURL(for mountURL: URL) -> URL {
        directoryURL(for: mountURL).appendingPathComponent(binaryFileName)
    }

    // MARK: - verified sidecar paths

    /// The most a settings sidecar read will load: `settings.bin` is exactly
    /// 64 bytes and `settings.json` a few hundred, so 1 MB is far past any
    /// legitimate file and an oversized file is refused before its bytes are
    /// loaded into memory.
    private static let maximumSidecarBytes = 1024 * 1024

    public static func write(_ settings: DeviceSettings, to mountURL: URL) throws {
        // `.denpod` is created only through the verified helper: a symlinked
        // `.denpod` (or any symlink component up from the mount) is refused
        // before AND after creation, so settings are never written outside
        // the mounted volume (C2/CC7 class). Throws `SafeMountPathError` when
        // the path is unsafe.
        _ = try SafeMountPath.createVerifiedDirectory(directoryURL(for: mountURL),
                                                      relativeTo: mountURL)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        let jsonData = try encoder.encode(settings)
        let binData = settings.encodeBinary()

        // Binary first: the firmware reads `.bin` only, and the companion's
        // own read picks the newer timestamp of the two. Writing `.bin`
        // first means a kill between the two writes leaves the firmware's
        // file already holding the new settings (and the companion read
        // agreeing with it), rather than the firmware's file lagging a
        // generation behind the JSON.
        try writeAtomically(binData, to: binaryURL(for: mountURL),
                            relativeTo: mountURL)
        try writeAtomically(jsonData, to: jsonURL(for: mountURL),
                            relativeTo: mountURL)
    }

    /// `writeAtomically(_:to:relativeTo:)` is the mount-aware form: the target
    /// is verified with `SafeMountPath.verifiedFileURL` first, so a symlinked
    /// destination or a symlinked `.denpod` parent is refused with
    /// `SafeMountPathError` before a byte is written (C2/CC7 class).
    public static func writeAtomically(_ data: Data, to url: URL,
                                       relativeTo mount: URL) throws {
        let verified = try SafeMountPath.verifiedFileURL(url, relativeTo: mount)
        try writeAtomically(data, to: verified)
    }

    /// Write `data` to a hidden temporary sibling, `fsync` it
    /// (`synchronize()`), then atomically replace the destination. A cable
    /// pull mid-write leaves either the old file or the new one at the
    /// destination, never a partial `settings.bin` the firmware would refuse
    /// or, worse, half-read. Public because the companion's other small
    /// `.denpod` files (the sync-identity map) are written the same way —
    /// one atomic-write implementation, not one per file (§3.1.2).
    public static func writeAtomically(_ data: Data, to url: URL) throws {
        let directory = url.deletingLastPathComponent()
        let temporary = directory.appendingPathComponent(
            ".\(url.lastPathComponent)-tmp-\(UUID().uuidString)")
        var replaced = false
        defer {
            if !replaced { try? FileManager.default.removeItem(at: temporary) }
        }
        try data.write(to: temporary, options: .withoutOverwriting)
        let handle = try FileHandle(forWritingTo: temporary)
        do {
            try handle.synchronize()
            try handle.close()
        } catch {
            try? handle.close()
            throw error
        }
        if FileManager.default.fileExists(atPath: url.path) {
            _ = try FileManager.default.replaceItemAt(url, withItemAt: temporary)
        } else {
            try FileManager.default.moveItem(at: temporary, to: url)
        }
        replaced = true
    }

    public static func read(from mountURL: URL) throws -> DeviceSettings? {
        let fm = FileManager.default
        // Both sidecar paths are verified BEFORE they are touched: a
        // symlinked `.denpod`, a symlinked settings file, or any escape from
        // the mount throws `SafeMountPathError` — it is never read through
        // and never reported as "no settings were written" (C2/CC7 class).
        // A plain missing file passes verification and reads as absent.
        let binPath = try SafeMountPath.verifiedFileURL(binaryURL(for: mountURL),
                                                        relativeTo: mountURL)
        let jsonPath = try SafeMountPath.verifiedFileURL(jsonURL(for: mountURL),
                                                         relativeTo: mountURL)

        let hasBin = fm.fileExists(atPath: binPath.path)
        let hasJSON = fm.fileExists(atPath: jsonPath.path)

        guard hasBin || hasJSON else { return nil }

        // Decode each sibling independently: one corrupt file must not
        // lose the valid other (a cable pull can stale one of them), and
        // "both unreadable" is a real error to surface, not an empty
        // settings object the caller would treat as defaults. A containment
        // refusal, though, always propagates: it is not corruption.
        var decodedBin: DeviceSettings?
        var binError: Error?
        if hasBin {
            do {
                decodedBin = try DeviceSettings.decodeBinary(
                    try SafeMountPath.readVerifiedFile(
                        binPath, relativeTo: mountURL,
                        maximumBytes: maximumSidecarBytes))
            } catch let error as SafeMountPathError {
                throw error
            } catch {
                binError = error
            }
        }
        var decodedJSON: DeviceSettings?
        var jsonError: Error?
        if hasJSON {
            do {
                decodedJSON = try JSONDecoder().decode(
                    DeviceSettings.self,
                    from: try SafeMountPath.readVerifiedFile(
                        jsonPath, relativeTo: mountURL,
                        maximumBytes: maximumSidecarBytes))
            } catch let error as SafeMountPathError {
                throw error
            } catch {
                jsonError = error
            }
        }

        switch (decodedBin, decodedJSON) {
        case let (.some(bin), .some(json)):
            return json.updatedUnixSeconds > bin.updatedUnixSeconds ? json : bin
        case let (.some(bin), .none):
            return bin
        case let (.none, .some(json)):
            return json
        case (.none, .none):
            // At least one file exists (guarded above) and neither decoded:
            // throw the captured error rather than returning nil, which
            // means "no settings were ever written".
            throw binError ?? jsonError!
        }
    }
}
