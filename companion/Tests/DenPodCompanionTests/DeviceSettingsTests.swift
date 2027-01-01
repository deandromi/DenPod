import XCTest
@testable import DenPodCompanion

final class DeviceSettingsTests: XCTestCase {

    func testPlayerStylesRoundTripAndLegacyDefaults() throws {
        for layout in DeviceSettings.PlayerLayout.allCases {
            for style in DeviceSettings.ProgressStyle.allCases {
                let value = DeviceSettings(playerLayout: layout, progressStyle: style)
                let bytes = value.encodeBinary()
                XCTAssertEqual(bytes[34], layout.rawValue)
                XCTAssertEqual(bytes[35], style.rawValue)
                XCTAssertEqual(try DeviceSettings.decodeBinary(bytes), value)
                let json = try JSONEncoder().encode(value)
                XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: json), value)
            }
        }
        var old = try XCTUnwrap(JSONSerialization.jsonObject(with: JSONEncoder().encode(DeviceSettings())) as? [String: Any])
        old.removeValue(forKey: "playerLayout")
        old.removeValue(forKey: "progressStyle")
        let legacy = try JSONDecoder().decode(DeviceSettings.self, from: JSONSerialization.data(withJSONObject: old))
        XCTAssertEqual(legacy.playerLayout, .besideCover)
        XCTAssertEqual(legacy.progressStyle, .studio)
    }

    private var repositoryRoot: URL {
        URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
    }

    func testBinaryEncodingMatchesFirmwareLayoutAndCRC32C() throws {
        let settings = DeviceSettings(
            accentIndex: 3,
            backlight: .seconds30,
            brightness: .high,
            shuffle: true,
            repeatMode: .one,
            volumeLimit: true,
            eqPreset: .jazz,
            volume255: 180,
            albumViewList: true,
            showFormat: false,
            replayGain: .album,
            eqCustomActive: true,
            eqCustomDB: [-6, -2, 0, 5, 11],
            updatedUnixSeconds: 1_760_000_123,
            sleepTimerMinutes: 30
        )

        let data = settings.encodeBinary()
        XCTAssertEqual(data.count, 64)
        let bytes = [UInt8](data)

        // "DNST" LE
        XCTAssertEqual(Array(bytes[0..<4]), [0x44, 0x4E, 0x53, 0x54])
        XCTAssertEqual(bytes[4], 1)
        XCTAssertEqual(bytes[5], 0)
        XCTAssertEqual(bytes[6], 1) // eqCustomActive flag
        XCTAssertEqual(bytes[7], 0)
        XCTAssertEqual(bytes[8], 3) // red accent
        XCTAssertEqual(bytes[9], 2) // 30s backlight
        XCTAssertEqual(bytes[10], 1) // shuffle
        XCTAssertEqual(bytes[11], 2) // repeat one
        XCTAssertEqual(bytes[12], 1) // volume limit: legacy On = the 80% cap
        XCTAssertEqual(bytes[13], 4) // jazz
        XCTAssertEqual(bytes[14], 180)
        XCTAssertEqual(bytes[15], 1) // album view list
        XCTAssertEqual(bytes[16], 0) // show format false
        XCTAssertEqual(bytes[17], 2) // replayGain album
        XCTAssertEqual(Int8(bitPattern: bytes[18]), -6)
        XCTAssertEqual(Int8(bitPattern: bytes[19]), -2)
        XCTAssertEqual(Int8(bitPattern: bytes[20]), 0)
        XCTAssertEqual(Int8(bitPattern: bytes[21]), 5)
        XCTAssertEqual(Int8(bitPattern: bytes[22]), 11)
        XCTAssertEqual(bytes[23], 3) // 75% brightness
        XCTAssertEqual(bytes[32], 30) // sleep timer minutes

        let decoded = try DeviceSettings.decodeBinary(data)
        XCTAssertEqual(decoded, settings)
    }

    func testBrightnessCasesCarryTheirPercentLevelAndOptionIndex() {
        let cases = DeviceSettings.BacklightBrightness.allCases
        XCTAssertEqual(cases, [.low, .medium, .high, .max])
        XCTAssertEqual(cases.map(\.rawValue), [1, 2, 3, 4])
        XCTAssertEqual(cases.map(\.percent), [25, 50, 75, 100])
        XCTAssertEqual(cases.map(\.level), [0x10, 0x20, 0x30, 0x3F])
        XCTAssertEqual(cases.map(\.optionIndex), [0, 1, 2, 3])
        XCTAssertEqual(cases.map(\.displayName), ["25%", "50%", "75%", "100%"])
        XCTAssertEqual(DeviceSettings.BacklightBrightness(percent: 75), .high)
        XCTAssertEqual(DeviceSettings.BacklightBrightness(percent: 1), .medium)
    }

    func testBrightnessRoundTripsThroughBinaryAndJSON() throws {
        let settings = DeviceSettings(brightness: .max)
        XCTAssertEqual(try DeviceSettings.decodeBinary(settings.encodeBinary()).brightness,
                       .max)

        let json = try JSONEncoder().encode(settings)
        XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: json).brightness,
                       .max)
    }

    func testReservedZeroBrightnessByteDecodesAsMedium() throws {
        var bytes = [UInt8](DeviceSettings(brightness: .medium).encodeBinary())
        XCTAssertEqual(bytes[23], 2)
        bytes[23] = 0
        let crc = RecordCRC32C.checksum(bytes[0..<60], seed: 0)
        RecordBytes.put(crc, into: &bytes, at: 60)

        XCTAssertEqual(try DeviceSettings.decodeBinary(Data(bytes)).brightness, .medium)
    }

    func testDecodeRejectsABrightnessByteAboveFour() throws {
        var bytes = [UInt8](DeviceSettings().encodeBinary())
        bytes[23] = 5
        let crc = RecordCRC32C.checksum(bytes[0..<60], seed: 0)
        RecordBytes.put(crc, into: &bytes, at: 60)

        XCTAssertThrowsError(try DeviceSettings.decodeBinary(Data(bytes))) { error in
            XCTAssertEqual(error as? DeviceSettings.CodecError,
                           .invalidField("brightness"))
        }
    }

    func testSleepTimerRoundTripsEveryOptionThroughBinaryAndJSON() throws {
        XCTAssertEqual(DeviceSettings.sleepTimerMinutesOptions, [0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120])
        for minutes in DeviceSettings.sleepTimerMinutesOptions {
            let settings = DeviceSettings(sleepTimerMinutes: minutes)
            XCTAssertEqual(settings.sleepTimerMinutes, minutes)
            XCTAssertEqual(try DeviceSettings.decodeBinary(settings.encodeBinary()),
                           settings)

            let json = try JSONEncoder().encode(settings)
            XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: json),
                           settings)
        }
        XCTAssertEqual(DeviceSettings().sleepTimerMinutes, 0)
    }

    func testSleepTimerClampsAndSnapsOnInitAndJSONDecode() throws {
        XCTAssertEqual(DeviceSettings(sleepTimerMinutes: -5).sleepTimerMinutes, 0)
        XCTAssertEqual(DeviceSettings(sleepTimerMinutes: 7).sleepTimerMinutes, 10)
        XCTAssertEqual(DeviceSettings(sleepTimerMinutes: 8).sleepTimerMinutes, 10)
        XCTAssertEqual(DeviceSettings(sleepTimerMinutes: 20).sleepTimerMinutes, 20)
        XCTAssertEqual(DeviceSettings(sleepTimerMinutes: 23).sleepTimerMinutes, 20)
        XCTAssertEqual(DeviceSettings(sleepTimerMinutes: 100).sleepTimerMinutes, 100)
        XCTAssertEqual(DeviceSettings.clampedSleepTimerMinutes(37), 40)

        // A hand-edited settings.json goes through the same memberwise init.
        var object = try XCTUnwrap(
            JSONSerialization.jsonObject(
                with: JSONEncoder().encode(DeviceSettings(sleepTimerMinutes: 45))
            ) as? [String: Any])
        object["sleepTimerMinutes"] = 20
        let data = try JSONSerialization.data(withJSONObject: object)
        XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: data)
                           .sleepTimerMinutes, 20)
    }

    func testReservedZeroSleepTimerByteDecodesAsOff() throws {
        var bytes = [UInt8](DeviceSettings(sleepTimerMinutes: 30).encodeBinary())
        XCTAssertEqual(bytes[32], 30)
        bytes[32] = 0
        let crc = RecordCRC32C.checksum(bytes[0..<60], seed: 0)
        RecordBytes.put(crc, into: &bytes, at: 60)

        XCTAssertEqual(try DeviceSettings.decodeBinary(Data(bytes)).sleepTimerMinutes, 0)
    }

    func testDecodeRejectsASleepTimerByteOutsideTheOfferedSet() throws {
        for invalid: UInt8 in [1, 14, 16, 44, 61, 255] {
            var bytes = [UInt8](DeviceSettings().encodeBinary())
            bytes[32] = invalid
            let crc = RecordCRC32C.checksum(bytes[0..<60], seed: 0)
            RecordBytes.put(crc, into: &bytes, at: 60)

            XCTAssertThrowsError(try DeviceSettings.decodeBinary(Data(bytes))) { error in
                XCTAssertEqual(error as? DeviceSettings.CodecError,
                               .invalidField("sleepTimer"))
            }
        }
    }

    func testBatteryIconVisibilityRoundTripsByte33AndJSON() throws {
        XCTAssertEqual(DeviceSettings.BatteryIconVisibility.allCases,
                       [.whenCharging, .always])
        XCTAssertEqual(DeviceSettings.BatteryIconVisibility.allCases.map(\.rawValue),
                       [0, 1])
        XCTAssertEqual(DeviceSettings.BatteryIconVisibility.always.displayName, "Always")
        XCTAssertEqual(DeviceSettings.BatteryIconVisibility.whenCharging.displayName,
                       "When charging")
        XCTAssertEqual(DeviceSettings().batteryIconVisibility, .whenCharging)

        for visibility in DeviceSettings.BatteryIconVisibility.allCases {
            let settings = DeviceSettings(batteryIconVisibility: visibility)
            let bytes = settings.encodeBinary()
            XCTAssertEqual(bytes.count, 64)
            XCTAssertEqual(bytes[33], visibility.rawValue)
            XCTAssertEqual(try DeviceSettings.decodeBinary(bytes), settings)

            let json = try JSONEncoder().encode(settings)
            XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: json),
                           settings)
            XCTAssertTrue(String(decoding: json, as: UTF8.self)
                .contains("\"batteryIconVisibility\""))
        }
    }

    func testLegacyZeroBatteryByteDecodesAsWhenChargingAndUnknownIsRefused() throws {
        // Byte 33 was reserved zero before the setting existed: a legacy
        // binary decodes to `.whenCharging`, and any other byte is refused
        // rather than guessed at.
        var legacy = [UInt8](DeviceSettings(batteryIconVisibility: .always)
            .encodeBinary())
        legacy[33] = 0
        let crc = RecordCRC32C.checksum(legacy[0..<60], seed: 0)
        RecordBytes.put(crc, into: &legacy, at: 60)
        XCTAssertEqual(try DeviceSettings.decodeBinary(Data(legacy))
            .batteryIconVisibility, .whenCharging)

        for invalid: UInt8 in [2, 255] {
            var bytes = [UInt8](DeviceSettings().encodeBinary())
            bytes[33] = invalid
            let invalidCRC = RecordCRC32C.checksum(bytes[0..<60], seed: 0)
            RecordBytes.put(invalidCRC, into: &bytes, at: 60)
            XCTAssertThrowsError(try DeviceSettings.decodeBinary(Data(bytes))) { error in
                XCTAssertEqual(error as? DeviceSettings.CodecError,
                               .invalidField("batteryIconVisibility"))
            }
        }
    }

    func testJSONWithoutBatteryIconVisibilityDefaultsToWhenCharging() throws {
        let encoded = try JSONEncoder().encode(
            DeviceSettings(batteryIconVisibility: .always))
        var object = try XCTUnwrap(
            JSONSerialization.jsonObject(with: encoded) as? [String: Any])
        object.removeValue(forKey: "batteryIconVisibility")
        let data = try JSONSerialization.data(withJSONObject: object)
        XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: data)
            .batteryIconVisibility, .whenCharging)
    }

    func testJSONWithoutSleepTimerDefaultsToOff() throws {
        let encoded = try JSONEncoder().encode(DeviceSettings(sleepTimerMinutes: 60))
        var object = try XCTUnwrap(
            JSONSerialization.jsonObject(with: encoded) as? [String: Any])
        object.removeValue(forKey: "sleepTimerMinutes")
        let data = try JSONSerialization.data(withJSONObject: object)

        XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: data)
                           .sleepTimerMinutes, 0)
    }

    func testJSONWithoutBrightnessDefaultsToMedium() throws {
        let encoded = try JSONEncoder().encode(DeviceSettings(brightness: .max))
        var object = try XCTUnwrap(
            JSONSerialization.jsonObject(with: encoded) as? [String: Any])
        object.removeValue(forKey: "brightness")
        let data = try JSONSerialization.data(withJSONObject: object)

        XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: data).brightness,
                       .medium)
    }

    // MARK: - playback speed (settings.bin byte 36) and the volume-limit byte

    func testPlaybackSpeedRoundTripsEveryLevelThroughBinaryAndJSON() throws {
        let cases = DeviceSettings.DevicePlaybackSpeed.allCases
        XCTAssertEqual(cases.map(\.rawValue), [0, 1, 2, 3, 4])
        // The firmware settings row's own labels, den_ui_settings_speed.
        XCTAssertEqual(cases.map(\.displayName), ["1.0x", "0.85x", "1.15x", "1.25x", "1.5x"])
        XCTAssertEqual(cases.map(\.rate), [1.0, 0.85, 1.15, 1.25, 1.5])
        XCTAssertEqual(DeviceSettings().playbackSpeed, .normal)

        for speed in cases {
            let settings = DeviceSettings(playbackSpeed: speed)
            let bytes = settings.encodeBinary()
            XCTAssertEqual(bytes.count, 64)
            XCTAssertEqual(bytes[DeviceSettings.playbackSpeedByteOffset], speed.rawValue)
            XCTAssertEqual(try DeviceSettings.decodeBinary(bytes), settings)

            let json = try JSONEncoder().encode(settings)
            XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: json), settings)
            XCTAssertTrue(String(decoding: json, as: UTF8.self).contains("\"playbackSpeed\""))
        }
    }

    func testDecodeRejectsAPlaybackSpeedByteOutsideTheFiveLevels() throws {
        // den_prefs_decode_settings_bin refuses bytes[36] >= 5.
        for invalid: UInt8 in [5, 6, 255] {
            var bytes = [UInt8](DeviceSettings().encodeBinary())
            bytes[DeviceSettings.playbackSpeedByteOffset] = invalid
            let crc = RecordCRC32C.checksum(bytes[0..<60], seed: 0)
            RecordBytes.put(crc, into: &bytes, at: 60)

            XCTAssertThrowsError(try DeviceSettings.decodeBinary(Data(bytes))) { error in
                XCTAssertEqual(error as? DeviceSettings.CodecError,
                               .invalidField("playbackSpeed"))
            }
        }
    }

    func testDecodeRejectsAVolumeLimitByteAboveFive() throws {
        // The wire domain is the six VolumeLimitLevel cases (0...5, bounded
        // by DEN_PREFS_VOLUME_LIMIT_LEVELS in firmware/den_prefs.h). A byte
        // above 5 is refused rather than clamped to a guessed level, exactly
        // as an unknown playback-speed byte is.
        for invalid: UInt8 in [6, 7, 255] {
            var bytes = [UInt8](DeviceSettings().encodeBinary())
            bytes[DeviceSettings.volumeLimitByteOffset] = invalid
            let crc = RecordCRC32C.checksum(bytes[0..<60], seed: 0)
            RecordBytes.put(crc, into: &bytes, at: 60)

            XCTAssertThrowsError(try DeviceSettings.decodeBinary(Data(bytes))) { error in
                XCTAssertEqual(error as? DeviceSettings.CodecError,
                               .invalidField("volumeLimit"))
            }
        }
    }

    func testVolumeLimitLevelRoundTripsEveryCaseThroughBinaryAndJSON() throws {
        let cases = DeviceSettings.VolumeLimitLevel.allCases
        XCTAssertEqual(cases.map(\.rawValue), [0, 1, 2, 3, 4, 5])
        // Declaration order follows the wire index; the picker's order is Off
        // then the caps ascending by percentage.
        XCTAssertEqual(DeviceSettings.VolumeLimitLevel.orderedCases,
                       [.off, .percent60, .percent70, .percent80, .percent85, .percent90])
        XCTAssertEqual(cases.map(\.displayName),
                       ["Off", "80%", "60%", "70%", "85%", "90%"])
        XCTAssertEqual(DeviceSettings().volumeLimitLevel, .off)
        XCTAssertFalse(DeviceSettings().volumeLimit)

        for level in cases {
            let settings = DeviceSettings(volumeLimitLevel: level)
            let bytes = settings.encodeBinary()
            XCTAssertEqual(bytes.count, 64)
            XCTAssertEqual(bytes[DeviceSettings.volumeLimitByteOffset], level.rawValue)
            XCTAssertEqual(try DeviceSettings.decodeBinary(bytes), settings)
            XCTAssertEqual(try DeviceSettings.decodeBinary(bytes).volumeLimitLevel, level)
            // The computed Bool agrees with the level in both directions.
            XCTAssertEqual(settings.volumeLimit, level != .off)

            let json = try JSONEncoder().encode(settings)
            XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: json),
                           settings)
            let text = String(decoding: json, as: UTF8.self)
            XCTAssertTrue(text.contains("\"volumeLimitLevel\""))
            // The legacy Off/On key rides along so an older companion can
            // still read the file.
            XCTAssertTrue(text.contains("\"volumeLimit\""))
        }
    }

    func testLegacyVolumeLimitBoolAndJSONStayCompatible() throws {
        // The legacy init label: "on" has always meant the 80% cap on the
        // wire, so old callers keep their exact byte.
        XCTAssertEqual(DeviceSettings(volumeLimit: true).volumeLimitLevel, .percent80)
        XCTAssertEqual(DeviceSettings(volumeLimit: false).volumeLimitLevel, .off)
        XCTAssertEqual(
            DeviceSettings(volumeLimit: true).encodeBinary()[DeviceSettings.volumeLimitByteOffset],
            1)
        // An explicit level wins over the legacy Bool.
        XCTAssertEqual(
            DeviceSettings(volumeLimit: true, volumeLimitLevel: .percent60).volumeLimitLevel,
            .percent60)
        // The computed Bool writes back through the level.
        var settings = DeviceSettings()
        settings.volumeLimit = true
        XCTAssertEqual(settings.volumeLimitLevel, .percent80)
        settings.volumeLimit = false
        XCTAssertEqual(settings.volumeLimitLevel, .off)

        // A settings.json written by an older companion carries only the Bool.
        var object = try XCTUnwrap(
            JSONSerialization.jsonObject(
                with: JSONEncoder().encode(DeviceSettings(volumeLimitLevel: .percent90)))
            as? [String: Any])
        object.removeValue(forKey: "volumeLimitLevel")
        object["volumeLimit"] = true
        let legacy = try JSONDecoder().decode(DeviceSettings.self,
                                              from: JSONSerialization.data(withJSONObject: object))
        XCTAssertEqual(legacy.volumeLimitLevel, .percent80)
        XCTAssertTrue(legacy.volumeLimit)

        // Neither key present: Off.
        object.removeValue(forKey: "volumeLimit")
        let absent = try JSONDecoder().decode(DeviceSettings.self,
                                              from: JSONSerialization.data(withJSONObject: object))
        XCTAssertEqual(absent.volumeLimitLevel, .off)

        // Both keys present: the explicit level wins over the legacy Bool.
        object["volumeLimit"] = false
        object["volumeLimitLevel"] = 4
        let both = try JSONDecoder().decode(DeviceSettings.self,
                                            from: JSONSerialization.data(withJSONObject: object))
        XCTAssertEqual(both.volumeLimitLevel, .percent85)
        XCTAssertTrue(both.volumeLimit)

        // A file this companion writes carries the level's raw value and the
        // legacy Bool, so both directions of the wire agree.
        let encoded = try JSONEncoder().encode(DeviceSettings(volumeLimitLevel: .percent60))
        let newObject = try XCTUnwrap(
            JSONSerialization.jsonObject(with: encoded) as? [String: Any])
        XCTAssertEqual(newObject["volumeLimitLevel"] as? Int, 2)
        XCTAssertEqual(newObject["volumeLimit"] as? Bool, true)
    }

    func testJSONWithoutPlaybackSpeedDefaultsToNormal() throws {
        let encoded = try JSONEncoder().encode(
            DeviceSettings(playbackSpeed: .fastest))
        var object = try XCTUnwrap(
            JSONSerialization.jsonObject(with: encoded) as? [String: Any])
        object.removeValue(forKey: "playbackSpeed")
        let data = try JSONSerialization.data(withJSONObject: object)
        XCTAssertEqual(try JSONDecoder().decode(DeviceSettings.self, from: data)
            .playbackSpeed, .normal)
    }

    func testDecodeRejectsCorruptedCRC() throws {
        var bytes = [UInt8](DeviceSettings().encodeBinary())
        bytes[14] ^= 0x01
        XCTAssertThrowsError(try DeviceSettings.decodeBinary(Data(bytes))) { error in
            guard case DeviceSettings.CodecError.checksumMismatch = error else {
                XCTFail("expected checksumMismatch, got \(error)")
                return
            }
        }
    }

    func testEQBandsClampToTwelveDecibels() {
        let clamped = DeviceSettings.clampedEQBands([-20, -12, 0, 12, 25])
        XCTAssertEqual(clamped, [-12, -12, 0, 12, 12])
    }

    func testStoreWritesBothJSONAndBinaryAtomically() throws {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodSettings-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: dir) }

        let settings = DeviceSettings(
            accentIndex: 4,
            backlight: .alwaysOn,
            shuffle: true,
            repeatMode: .all,
            volumeLimit: false,
            eqPreset: .rock,
            volume255: 210,
            albumViewList: false,
            showFormat: true,
            replayGain: .track,
            eqCustomActive: true,
            eqCustomDB: [-3, 1, 2, -4, 6],
            updatedUnixSeconds: 99_999,
            sleepTimerMinutes: 45
        )

        try DeviceSettingsStore.write(settings, to: dir)
        XCTAssertTrue(FileManager.default.fileExists(atPath: DeviceSettingsStore.jsonURL(for: dir).path))
        XCTAssertTrue(FileManager.default.fileExists(atPath: DeviceSettingsStore.binaryURL(for: dir).path))

        let loaded = try DeviceSettingsStore.read(from: dir)
        XCTAssertEqual(loaded, settings)
    }

    // MARK: - sibling corruption (COMP-09/COMP-06)

    private func settingsTempDir() throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodSettingsSibling-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir
    }

    /// The binary is written FIRST (the firmware reads `.bin` only): after
    /// a write, `.bin`'s modification time is no later than `.json`'s, so a
    /// kill between the two writes leaves the firmware's file holding the
    /// new settings rather than a generation behind.
    func testStoreWritesBinaryBeforeJSON() throws {
        let dir = try settingsTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        try DeviceSettingsStore.write(DeviceSettings(accentIndex: 2), to: dir)

        let binDate = try XCTUnwrap(
            FileManager.default.attributesOfItem(
                atPath: DeviceSettingsStore.binaryURL(for: dir).path)[.modificationDate]
                as? Date)
        let jsonDate = try XCTUnwrap(
            FileManager.default.attributesOfItem(
                atPath: DeviceSettingsStore.jsonURL(for: dir).path)[.modificationDate]
                as? Date)
        XCTAssertTrue(binDate <= jsonDate,
                      "settings.bin (\(binDate)) written before settings.json (\(jsonDate))")
    }

    func testReadReturnsValidJSONSiblingWhenBinaryIsCorrupt() throws {
        let dir = try settingsTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let settings = DeviceSettings(accentIndex: 3, volume255: 42,
                                      updatedUnixSeconds: 500)
        try DeviceSettingsStore.write(settings, to: dir)
        try Data("not a settings binary".utf8).write(
            to: DeviceSettingsStore.binaryURL(for: dir))

        XCTAssertEqual(try DeviceSettingsStore.read(from: dir), settings)
    }

    func testReadReturnsValidBinarySiblingWhenJSONIsCorrupt() throws {
        let dir = try settingsTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        let settings = DeviceSettings(accentIndex: 1, volume255: 99,
                                      updatedUnixSeconds: 700)
        try DeviceSettingsStore.write(settings, to: dir)
        try Data("{corrupt json".utf8).write(
            to: DeviceSettingsStore.jsonURL(for: dir))

        XCTAssertEqual(try DeviceSettingsStore.read(from: dir), settings)
    }

    func testReadThrowsWhenBothSiblingsAreCorrupt() throws {
        let dir = try settingsTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        try DeviceSettingsStore.write(DeviceSettings(), to: dir)
        try Data("garbage bin".utf8).write(
            to: DeviceSettingsStore.binaryURL(for: dir))
        try Data("garbage json".utf8).write(
            to: DeviceSettingsStore.jsonURL(for: dir))

        XCTAssertThrowsError(try DeviceSettingsStore.read(from: dir))
    }

    func testReadThrowsWhenTheOnlySiblingIsCorrupt() throws {
        let dir = try settingsTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        try FileManager.default.createDirectory(
            at: DeviceSettingsStore.directoryURL(for: dir),
            withIntermediateDirectories: true)
        try Data("garbage".utf8).write(
            to: DeviceSettingsStore.binaryURL(for: dir))

        XCTAssertThrowsError(try DeviceSettingsStore.read(from: dir))
    }

    func testReadReturnsNilWhenNeitherSiblingExists() throws {
        let dir = try settingsTempDir()
        defer { try? FileManager.default.removeItem(at: dir) }
        XCTAssertNil(try DeviceSettingsStore.read(from: dir))
    }

    func testFirmwareCDecoderMatchesSwiftBinaryOutput() throws {
        let root = repositoryRoot
        let prefsSource = root.appendingPathComponent("firmware/den_prefs.c")
        let prefsImportSource = root.appendingPathComponent("firmware/den_prefs_import.c")
        let crcSource = root.appendingPathComponent("shared/services/state/den_crc32c.c")
        let logSource = root.appendingPathComponent("shared/services/state/den_state_log.c")

        let workDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodPrefsInterop-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: workDir, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: workDir) }

        let settings = DeviceSettings(
            accentIndex: 2,
            backlight: .seconds60,
            shuffle: true,
            repeatMode: .one,
            volumeLimit: true,
            eqPreset: .classical,
            volume255: 142,
            albumViewList: true,
            showFormat: true,
            replayGain: .album,
            eqCustomActive: true,
            eqCustomDB: [-12, -5, 3, 7, 12],
            updatedUnixSeconds: 1_735_689_600,
            sleepTimerMinutes: 45,
            batteryIconVisibility: .always,
            playbackSpeed: .fast
        )

        let binURL = workDir.appendingPathComponent("settings.bin")
        try settings.encodeBinary().write(to: binURL)

        let harness = """
        #include <stdio.h>
        #include <stdlib.h>
        #include "den_prefs.h"

        int den_disk_open_state(struct den_disk_state *state, const struct den_ata *ata,
                                const struct den_ata_ident *ident, den_offset_t base,
                                den_offset_t length, void (*yield)(void *context),
                                void *yield_context)
        {
            (void)state; (void)ata; (void)ident; (void)base; (void)length;
            (void)yield; (void)yield_context;
            return -1;
        }

        int den_disk_open_state_protected(
            struct den_disk_state *state, const struct den_ata *ata,
            const struct den_ata_ident *ident, den_offset_t base,
            den_offset_t length, den_offset_t music_base,
            den_offset_t music_length, void (*yield)(void *context),
            void *yield_context)
        {
            (void)state; (void)ata; (void)ident; (void)base; (void)length;
            (void)music_base; (void)music_length; (void)yield; (void)yield_context;
            return -1;
        }

        int main(int argc, char **argv)
        {
            FILE *f;
            uint8_t buf[64];
            den_prefs_settings_bin out;
            if (argc != 2) return 2;
            f = fopen(argv[1], "rb");
            if (!f) return 3;
            if (fread(buf, 1, 64, f) != 64) { fclose(f); return 4; }
            fclose(f);
            if (den_prefs_decode_settings_bin(buf, 64, &out) != DEN_OK) return 5;
            printf("%u|%u|%u|%u|%u|%u|%u|%u|%u|%u|%u|%d,%d,%d,%d,%d|%llu|%u|%u|%u\\n",
                   (unsigned)out.accent,
                   (unsigned)out.backlight_index,
                   (unsigned)out.shuffle,
                   (unsigned)out.repeat,
                   (unsigned)out.volume_limit,
                   (unsigned)out.eq_preset,
                   (unsigned)out.volume_255,
                   (unsigned)out.album_view_list,
                   (unsigned)out.show_format,
                   (unsigned)out.replaygain_mode,
                   (unsigned)out.eq_custom_active,
                   (int)out.eq_custom_db[0],
                   (int)out.eq_custom_db[1],
                   (int)out.eq_custom_db[2],
                   (int)out.eq_custom_db[3],
                   (int)out.eq_custom_db[4],
                   (unsigned long long)out.updated_unix_s,
                   (unsigned)out.sleep_timer_minutes,
                   (unsigned)out.battery_always_visible,
                   (unsigned)out.playback_speed);
            return 0;
        }
        """

        let driverURL = workDir.appendingPathComponent("driver.c")
        let exeURL = workDir.appendingPathComponent("driver")
        try Data(harness.utf8).write(to: driverURL)

        let cc = Process()
        cc.executableURL = URL(fileURLWithPath: "/usr/bin/cc")
        cc.arguments = [
            "-std=c99", "-Wall", "-Wextra", "-O1",
            "-I", root.appendingPathComponent("firmware").path,
            "-I", root.appendingPathComponent("shared/core").path,
            "-I", root.appendingPathComponent("shared/services/state").path,
            "-I", root.appendingPathComponent("shared/services/storage").path,
            "-I", root.appendingPathComponent("shared/hal").path,
            "-o", exeURL.path,
            driverURL.path,
            prefsSource.path,
            prefsImportSource.path,
            crcSource.path,
            logSource.path,
        ]
        let ccPipe = Pipe()
        cc.standardOutput = ccPipe
        cc.standardError = ccPipe
        try cc.run()
        let ccOut = String(decoding: ccPipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
        cc.waitUntilExit()
        XCTAssertEqual(cc.terminationStatus, 0, "cc failed:\n\(ccOut)")
        guard cc.terminationStatus == 0 else { return }

        let run = Process()
        run.executableURL = exeURL
        run.arguments = [binURL.path]
        let runPipe = Pipe()
        run.standardOutput = runPipe
        run.standardError = runPipe
        try run.run()
        let runOut = String(decoding: runPipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
            .trimmingCharacters(in: .whitespacesAndNewlines)
        run.waitUntilExit()

        XCTAssertEqual(run.terminationStatus, 0, "driver failed: \(runOut)")
        XCTAssertEqual(runOut, "2|3|1|2|1|5|142|1|1|2|1|-12,-5,3,7,12|1735689600|40|1|3")
    }
}
