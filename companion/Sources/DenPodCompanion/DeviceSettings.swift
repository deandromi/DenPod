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

    public var accentIndex: UInt8
    public var backlight: BacklightTimeout
    public var shuffle: Bool
    public var repeatMode: RepeatMode
    public var volumeLimit: Bool
    public var eqPreset: EQPreset
    public var volume255: UInt8
    public var albumViewList: Bool
    public var showFormat: Bool
    public var replayGain: ReplayGainMode
    public var eqCustomActive: Bool
    public var eqCustomDB: [Int8]
    public var updatedUnixSeconds: UInt64

    public init(
        accentIndex: UInt8 = 0,
        backlight: BacklightTimeout = .seconds15,
        shuffle: Bool = false,
        repeatMode: RepeatMode = .off,
        volumeLimit: Bool = false,
        eqPreset: EQPreset = .off,
        volume255: UInt8 = 200,
        albumViewList: Bool = false,
        showFormat: Bool = true,
        replayGain: ReplayGainMode = .off,
        eqCustomActive: Bool = false,
        eqCustomDB: [Int8] = [0, 0, 0, 0, 0],
        updatedUnixSeconds: UInt64 = 0
    ) {
        self.accentIndex = min(accentIndex, 4)
        self.backlight = backlight
        self.shuffle = shuffle
        self.repeatMode = repeatMode
        self.volumeLimit = volumeLimit
        self.eqPreset = eqPreset
        self.volume255 = volume255
        self.albumViewList = albumViewList
        self.showFormat = showFormat
        self.replayGain = replayGain
        self.eqCustomActive = eqCustomActive
        self.eqCustomDB = Self.clampedEQBands(eqCustomDB)
        self.updatedUnixSeconds = updatedUnixSeconds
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
        block[12] = volumeLimit ? 1 : 0
        block[13] = eqPreset.rawValue
        block[14] = volume255
        block[15] = albumViewList ? 1 : 0
        block[16] = showFormat ? 1 : 0
        block[17] = replayGain.rawValue
        for index in 0..<Self.eqBandCount {
            block[18 + index] = UInt8(bitPattern: clampedBands[index])
        }
        block[23] = 0
        RecordBytes.put(updatedUnixSeconds, into: &block, at: 24)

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
        guard let eqPreset = EQPreset(rawValue: block[13]) else {
            throw CodecError.invalidField("eqPreset")
        }
        guard let replayGain = ReplayGainMode(rawValue: block[17]) else {
            throw CodecError.invalidField("replayGain")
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
            shuffle: block[10] != 0,
            repeatMode: repeatMode,
            volumeLimit: block[12] != 0,
            eqPreset: eqPreset,
            volume255: block[14],
            albumViewList: block[15] != 0,
            showFormat: block[16] != 0,
            replayGain: replayGain,
            eqCustomActive: (flags & flagEQCustomActive) != 0,
            eqCustomDB: bands,
            updatedUnixSeconds: RecordBytes.u64(block, at: 24)
        )
    }
}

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

    public static func write(_ settings: DeviceSettings, to mountURL: URL) throws {
        let dir = directoryURL(for: mountURL)
        try FileManager.default.createDirectory(at: dir,
                                                withIntermediateDirectories: true)
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.prettyPrinted, .sortedKeys]
        let jsonData = try encoder.encode(settings)
        let binData = settings.encodeBinary()

        try jsonData.write(to: jsonURL(for: mountURL), options: .atomic)
        try binData.write(to: binaryURL(for: mountURL), options: .atomic)
    }

    public static func read(from mountURL: URL) throws -> DeviceSettings? {
        let fm = FileManager.default
        let binPath = binaryURL(for: mountURL)
        let jsonPath = jsonURL(for: mountURL)

        let hasBin = fm.fileExists(atPath: binPath.path)
        let hasJSON = fm.fileExists(atPath: jsonPath.path)

        guard hasBin || hasJSON else { return nil }

        let decodedBin: DeviceSettings? = try hasBin
            ? DeviceSettings.decodeBinary(try Data(contentsOf: binPath))
            : nil
        let decodedJSON: DeviceSettings? = try hasJSON
            ? JSONDecoder().decode(DeviceSettings.self,
                                   from: try Data(contentsOf: jsonPath))
            : nil

        switch (decodedBin, decodedJSON) {
        case let (.some(bin), .some(json)):
            return json.updatedUnixSeconds > bin.updatedUnixSeconds ? json : bin
        case let (.some(bin), .none):
            return bin
        case let (.none, .some(json)):
            return json
        case (.none, .none):
            return nil
        }
    }
}
