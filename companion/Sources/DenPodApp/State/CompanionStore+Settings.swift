// DenPod companion — CompanionStore extension.

import Foundation
import SwiftUI
import DenPodCompanion

extension CompanionStore {
    /// Write the companion-only preferences whenever one changes after the
    /// initial load. The initial hydration happens with `preferencesLoaded`
    /// false so it cannot persist what it just read. An edit of
    /// `updateFeedURL` itself is the person's explicit feed choice and
    /// persists with that provenance; every other edit carries the URL along
    /// without claiming a choice.
    func persistPreferences(explicitUpdateFeedURLChoice: Bool = false) {
        guard preferencesLoaded else { return }
        let preferences = CompanionPreferences(
            density: CompanionPreferences.Density(rawValue: density.rawValue)
                ?? .compact,
            convertAllToAAC320: convertAllToAAC320,
            metadataLookupEnabled: metadataLookupEnabled,
            scrobblingEnabled: scrobblingEnabled,
            scrobbleProvider: scrobbleProvider.rawValue,
            updateFeedURL: updateFeedURL,
            lyricsLookupEnabled: lyricsLookupEnabled,
            recentFolders: recentFolders)
        preferencesStore.save(
            preferences,
            explicitUpdateFeedURLChoice: explicitUpdateFeedURLChoice)
    }
    func noteSettingsFieldEdited(_ field: SettingsFields) {
        guard !isApplyingDeviceSettings else { return }
        dirtySettingsFields.insert(field)
        settingsEditGeneration &+= 1
        settingsAndPlaylistsDirty = true
    }
    public var deviceSettings: DeviceSettings {
        let accentIdx = UInt8(DenPodAccent.allCases.firstIndex(of: accent) ?? 0)
        return DeviceSettings(
            accentIndex: accentIdx,
            backlight: DeviceSettings.BacklightTimeout(seconds: backlightTimeoutSeconds),
            brightness: backlightBrightness,
            shuffle: smartShuffling,
            repeatMode: repeatMode,
            volumeLimitLevel: volumeLimitLevel,
            eqPreset: DeviceSettings.EQPreset(displayName: equalizerPreset),
            volume255: volume255,
            albumViewList: albumViewList,
            showFormat: showFormatAndBitrate,
            replayGain: replayGainMode,
            eqCustomActive: eqCustomActive,
            eqCustomDB: eqCustomBands,
            updatedUnixSeconds: settingsUpdatedUnixSeconds,
            sleepTimerMinutes: sleepTimerMinutes,
            batteryIconVisibility: batteryIconVisibility,
            playerLayout: playerLayout,
            progressStyle: progressStyle,
            playbackSpeed: playbackSpeed
        )
    }

    /// Advance the settings timestamp past anything written before:
    /// `max(now, last + 1)`, so it is never 0 and never goes backwards or
    /// repeats within one second. `last` is seeded from the device's own
    /// `updatedUnixSeconds` when its settings are applied, so a pushed
    /// settings file is always strictly newer than the one it replaces.
    func advanceSettingsTimestamp() {
        let now = UInt64(Date().timeIntervalSince1970)
        let next = settingsUpdatedUnixSeconds == UInt64.max
            ? now : settingsUpdatedUnixSeconds + 1
        settingsUpdatedUnixSeconds = max(now, next)
        if settingsUpdatedUnixSeconds == 0 {
            settingsUpdatedUnixSeconds = 1
        }
    }

    public func markSettingsChanged() {
        advanceSettingsTimestamp()
        settingsEditGeneration &+= 1
        settingsAndPlaylistsDirty = true
    }

    public func applyDeviceSettings(_ settings: DeviceSettings) {
        isApplyingDeviceSettings = true
        defer { isApplyingDeviceSettings = false }
        let index = Int(settings.accentIndex)
        if DenPodAccent.allCases.indices.contains(index) {
            accent = DenPodAccent.allCases[index]
        }
        backlightTimeoutSeconds = settings.backlight.seconds
        backlightBrightness = settings.brightness
        smartShuffling = settings.shuffle
        repeatMode = settings.repeatMode
        volumeLimitLevel = settings.volumeLimitLevel
        equalizerPreset = settings.eqPreset.displayName
        albumViewList = settings.albumViewList
        playerLayout = settings.playerLayout
        progressStyle = settings.progressStyle
        showFormatAndBitrate = settings.showFormat
        replayGainMode = settings.replayGain
        eqCustomActive = settings.eqCustomActive
        eqCustomBands = DeviceSettings.clampedEQBands(settings.eqCustomDB)
        sleepTimerMinutes = settings.sleepTimerMinutes
        batteryIconVisibility = settings.batteryIconVisibility
        playbackSpeed = settings.playbackSpeed
        volume255 = settings.volume255
        settingsUpdatedUnixSeconds = settings.updatedUnixSeconds
        dirtySettingsFields = []
        playlistsDirty = false
        playlistDirtyDeviceID = nil
        settingsAndPlaylistsDirty = false
    }

    /// Hydrate from the device's settings, field by field: every field the
    /// person has NOT edited takes the device's value (and its dirty flag
    /// clears with the assignment), every edited field keeps the person's
    /// value and stays dirty — including edits made while the read that
    /// produced `settings` was still in flight, which `dirtySettingsFields`
    /// has already recorded by the time this runs. The timestamp baseline
    /// only ever moves forwards.
    func hydrateDeviceSettings(_ settings: DeviceSettings) {
        let dirty = dirtySettingsFields
        isApplyingDeviceSettings = true
        defer { isApplyingDeviceSettings = false }
        if !dirty.contains(.accent) {
            let index = Int(settings.accentIndex)
            if DenPodAccent.allCases.indices.contains(index) {
                accent = DenPodAccent.allCases[index]
            }
        }
        if !dirty.contains(.backlightTimeout) {
            backlightTimeoutSeconds = settings.backlight.seconds
        }
        if !dirty.contains(.brightness) {
            backlightBrightness = settings.brightness
        }
        if !dirty.contains(.shuffle) { smartShuffling = settings.shuffle }
        if !dirty.contains(.repeatMode) { repeatMode = settings.repeatMode }
        if !dirty.contains(.volumeLimit) {
            volumeLimitLevel = settings.volumeLimitLevel
        }
        if !dirty.contains(.eqPreset) {
            equalizerPreset = settings.eqPreset.displayName
        }
        if !dirty.contains(.albumViewList) {
            albumViewList = settings.albumViewList
        }
        if !dirty.contains(.playerLayout) { playerLayout = settings.playerLayout }
        if !dirty.contains(.progressStyle) { progressStyle = settings.progressStyle }
        if !dirty.contains(.showFormat) {
            showFormatAndBitrate = settings.showFormat
        }
        if !dirty.contains(.replayGain) {
            replayGainMode = settings.replayGain
        }
        if !dirty.contains(.eqCustom) {
            eqCustomActive = settings.eqCustomActive
            eqCustomBands = DeviceSettings.clampedEQBands(settings.eqCustomDB)
        }
        if !dirty.contains(.sleepTimer) {
            sleepTimerMinutes = settings.sleepTimerMinutes
        }
        if !dirty.contains(.batteryIcon) {
            batteryIconVisibility = settings.batteryIconVisibility
        }
        if !dirty.contains(.playbackSpeed) {
            playbackSpeed = settings.playbackSpeed
        }
        if !dirty.contains(.volume) { volume255 = settings.volume255 }
        settingsUpdatedUnixSeconds = max(settingsUpdatedUnixSeconds,
                                         settings.updatedUnixSeconds)
        settingsAndPlaylistsDirty = !dirtySettingsFields.isEmpty
            || playlistsDirty
    }

    public func setEQBand(_ index: Int, decibels: Int8) {
        guard (0..<DeviceSettings.eqBandCount).contains(index) else { return }
        var updated = DeviceSettings.clampedEQBands(eqCustomBands)
        updated[index] = min(max(decibels, DeviceSettings.eqMinDB), DeviceSettings.eqMaxDB)
        eqCustomBands = updated
        eqCustomActive = true
        markSettingsChanged()
    }

    public func resetCustomEQ() {
        eqCustomBands = [0, 0, 0, 0, 0]
        eqCustomActive = false
        markSettingsChanged()
    }
}
