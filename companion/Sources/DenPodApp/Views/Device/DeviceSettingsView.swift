// DenPod companion — macOS 26 adaptive settings view with 5 accents, custom 5-band EQ,
// playback, display/sync controls, and opt-in online services.

import Foundation
import SwiftUI
import DenPodCompanion

public struct DeviceSettingsView: View {
    @Environment(CompanionStore.self) private var store

    public init() {}

    public var body: some View {
        @Bindable var store = store

        ScrollView {
            VStack(alignment: .leading, spacing: 28) {
                header

                settingsGroup("Appearance",
                              disabled: store.settingsEditingDisabled) {
                    settingRow("Accent colour",
                               detail: "Applies across the companion window and synced to the DenPod display.") {
                        accentPicker(selection: accentBinding(for: store))
                    }

                    settingRow("Mac library density",
                               detail: "Compact lists rows only; Standard adds artwork; Covers displays an artwork grid.") {
                        Picker("Mac library density", selection: $store.density) {
                            Text("Compact").tag(LibraryDensity.compact)
                            Text("Standard").tag(LibraryDensity.standard)
                            Text("Covers").tag(LibraryDensity.covers)
                        }
                        .labelsHidden()
                        .pickerStyle(.segmented)
                        .frame(width: 260)
                    }

                    settingRow("Device album view",
                               detail: "Choose whether Albums open as a cover grid or list rows on the iPod.") {
                        Picker("Device album view", selection: albumViewBinding(for: store)) {
                            Text("Covers").tag(false)
                            Text("List").tag(true)
                        }
                        .labelsHidden()
                        .pickerStyle(.segmented)
                        .frame(width: 180)
                    }

                    settingRow("Now Playing layout",
                               detail: "Sleeve groups the album and artist below the artwork.") {
                        Picker("Now Playing layout", selection: Binding(
                            get: { store.playerLayout },
                            set: { value in
                                store.playerLayout = value
                                store.markSettingsChanged()
                            }
                        )) {
                            Text("Beside cover").tag(DeviceSettings.PlayerLayout.besideCover)
                            Text("Sleeve").tag(DeviceSettings.PlayerLayout.sleeve)
                        }
                        .labelsHidden()
                        .pickerStyle(.segmented)
                        .frame(width: 210)
                    }

                    settingRow("Progress bar",
                               detail: "Waveform shows audio levels measured by Sonic DNA during sync.") {
                        Picker("Progress bar", selection: Binding(
                            get: { store.progressStyle },
                            set: { value in
                                store.progressStyle = value
                                store.markSettingsChanged()
                            }
                        )) {
                            Text("Studio").tag(DeviceSettings.ProgressStyle.studio)
                            Text("Playhead").tag(DeviceSettings.ProgressStyle.playhead)
                            Text("Waveform").tag(DeviceSettings.ProgressStyle.waveform)
                        }
                        .labelsHidden()
                        .pickerStyle(.segmented)
                        .frame(width: 260)
                    }

                    settingRow("Format & bitrate badge",
                               detail: "Displays codec and bitrate details on the Now Playing screen.") {
                        toggle("Format & bitrate", isOn: showFormatBinding(for: store))
                    }
                }

                settingsGroup("Playback & Equalizer",
                              disabled: store.settingsEditingDisabled) {
                    settingRow("Shuffle",
                               detail: "Shuffles playback order within the current collection.") {
                        toggle("Shuffle", isOn: shuffleBinding(for: store))
                    }

                    settingRow("Repeat",
                               detail: "Cycles between Off, Repeat All, and Repeat One track.") {
                        Picker("Repeat", selection: repeatBinding(for: store)) {
                            ForEach(DeviceSettings.RepeatMode.allCases) { mode in
                                Text(mode.displayName).tag(mode)
                            }
                        }
                        .labelsHidden()
                        .pickerStyle(.segmented)
                        .frame(width: 210)
                    }

                    settingRow("ReplayGain",
                               detail: "Normalizes playback loudness using embedded track or album gain tags.") {
                        Picker("ReplayGain", selection: replayGainBinding(for: store)) {
                            ForEach(DeviceSettings.ReplayGainMode.allCases) { mode in
                                Text(mode.displayName).tag(mode)
                            }
                        }
                        .labelsHidden()
                        .pickerStyle(.segmented)
                        .frame(width: 210)
                    }

                    settingRow("Volume limit",
                               detail: "Caps maximum headphone output at Off, 60%, 70%, 80%, 85% or 90%. Written to settings.bin byte 12 as one of the firmware's six levels, and read back from the iPod's own settings log.") {
                        Picker("Volume limit", selection: volumeLimitLevelBinding(for: store)) {
                            ForEach(DeviceSettings.VolumeLimitLevel.orderedCases, id: \.self) { level in
                                Text(level.displayName).tag(level)
                            }
                        }
                        .labelsHidden()
                        .pickerStyle(.menu)
                        .frame(width: 150)
                    }

                    settingRow("Playback speed",
                               detail: "The playback rate the iPod uses, from 0.85x to 1.5x. Written to settings.bin byte 36 as one of the firmware's five levels.") {
                        Picker("Playback speed", selection: playbackSpeedBinding(for: store)) {
                            ForEach(DeviceSettings.DevicePlaybackSpeed.allCases) { speed in
                                Text(speed.displayName).tag(speed)
                            }
                        }
                        .labelsHidden()
                        .pickerStyle(.segmented)
                        .frame(width: 300)
                    }

                    settingRow("Sleep timer",
                               detail: "Stops playback when the timer runs out.") {
                        Picker("Sleep timer", selection: sleepTimerBinding(for: store)) {
                            ForEach(Self.sleepTimerOptions, id: \.self) { minutes in
                                Text(minutes == 0 ? "Off" : "\(minutes) min").tag(minutes)
                            }
                        }
                        .labelsHidden()
                        .pickerStyle(.menu)
                        .frame(width: 150)
                    }

                    settingRow("Equalizer preset",
                               detail: "Select a built-in tone curve or enable Custom 5-band tuning below.") {
                        Picker("Equalizer preset", selection: eqPresetBinding(for: store)) {
                            ForEach(Self.equalizerPresets, id: \.self) { preset in
                                Text(preset).tag(preset)
                            }
                        }
                        .labelsHidden()
                        .pickerStyle(.menu)
                        .frame(width: 180)
                    }

                    customEQSection(store: store)
                }

                settingsGroup("Display & Sync",
                              disabled: store.settingsEditingDisabled) {
                    settingRow("Backlight timeout",
                               detail: "How long the screen stays lit after the last wheel turn.") {
                        Picker("Backlight timeout", selection: backlightBinding(for: store)) {
                            ForEach(Self.backlightOptions, id: \.self) { seconds in
                                Text(seconds == 0 ? "Always on" : "\(seconds) s")
                                    .tag(seconds)
                            }
                        }
                        .labelsHidden()
                        .pickerStyle(.menu)
                        .frame(width: 150)
                    }

                    settingRow("Brightness",
                               detail: "Screen backlight intensity.") {
                        Picker("Brightness", selection: brightnessBinding(for: store)) {
                            ForEach(DeviceSettings.BacklightBrightness.allCases) { brightness in
                                Text(brightness.displayName).tag(brightness)
                            }
                        }
                        .labelsHidden()
                        .pickerStyle(.menu)
                        .frame(width: 150)
                    }

                    settingRow("Battery icon",
                               detail: "When the battery icon is shown in the DenPod status bar.") {
                        Picker("Battery icon", selection: batteryIconBinding(for: store)) {
                            ForEach(DeviceSettings.BatteryIconVisibility.allCases) { visibility in
                                Text(visibility.displayName).tag(visibility)
                            }
                        }
                        .labelsHidden()
                        .pickerStyle(.menu)
                        .frame(width: 150)
                    }

                    settingRow("Convert everything to AAC 320",
                               detail: "Transcodes all synced files to AAC 320 kbps to maximize storage capacity.") {
                        toggle("Convert to AAC 320", isOn: $store.convertAllToAAC320)
                    }

                    if store.monitor.connectedDevice != nil {
                        HStack {
                            VStack(alignment: .leading, spacing: 2) {
                                Text("Device configuration")
                                    .font(DenPodTheme.infoFont)
                                    .foregroundStyle(DenPodTheme.ink)
                                Text(store.settingsAndPlaylistsDirty
                                     ? "Pending changes will be written to .denpod/settings.bin."
                                     : "In sync with the attached device.")
                                    .font(DenPodTheme.metaFont)
                                    .foregroundStyle(DenPodTheme.muted)
                            }
                            Spacer()
                            Button(store.isSnapshotLoaded
                                   ? "Sync Settings Now" : "Reading device…") {
                                Task { @MainActor in
                                    await store.startSync()
                                }
                            }
                            .buttonStyle(.glassProminent)
                            .tint(store.accent.color)
                            .disabled(store.isSyncing || !store.isSnapshotLoaded
                                      || (store.isServiceMode && store.serviceModeReadOnly))
                        }
                    }
                }

                settingsGroup("Online Services") {
                    settingRow("Metadata & artwork lookup",
                               detail: "Off by default. Lets you request MusicBrainz release info and Wikipedia liner notes on demand.") {
                        toggle("Metadata lookup", isOn: $store.metadataLookupEnabled)
                    }

                    settingRow("Lyrics lookup",
                               detail: "Disabled by default. Opt-in LRCLIB synced lyrics lookup for staged tracks. No account or credentials are stored; only a track's title, artist, album and duration are sent, and only when you request lyrics.") {
                        toggle("Lyrics lookup", isOn: $store.lyricsLookupEnabled)
                    }

                    settingRow("Scrobbling",
                               detail: "Off by default. Sends playback history only to your chosen ListenBrainz or Last.fm service.") {
                        toggle("Scrobbling", isOn: $store.scrobblingEnabled)
                    }

                    if store.scrobblingEnabled {
                        settingRow("Scrobble service",
                                   detail: "Credentials are stored securely in macOS Keychain.") {
                            Picker("Scrobble service", selection: $store.scrobbleProvider) {
                                ForEach(ScrobbleProviderKind.allCases) { provider in
                                    Text(provider.displayName).tag(provider)
                                }
                            }
                            .labelsHidden()
                            .pickerStyle(.segmented)
                            .frame(width: 220)
                        }

                        if store.scrobbleProvider == .listenBrainz {
                            settingRow("ListenBrainz token",
                                       detail: "User token from your ListenBrainz profile.") {
                                flatSecureField("Token", text: $store.listenBrainzToken)
                            }
                        } else {
                            settingRow("Last.fm API key",
                                       detail: "Application API key.") {
                                flatSecureField("API key", text: $store.lastFMAPIKey)
                            }
                            settingRow("Last.fm session key",
                                       detail: "Authorized session token.") {
                                flatSecureField("Session key", text: $store.lastFMSessionKey)
                            }
                            settingRow("Last.fm API secret",
                                       detail: "Shared secret for request signing.") {
                                flatSecureField("API secret", text: $store.lastFMAPISecret)
                            }
                        }

                        HStack(spacing: 12) {
                            Text(store.pendingScrobbleCount > 0
                                 ? "\(store.pendingScrobbleCount) pending play(s) on device"
                                 : "No pending plays on device")
                                .font(DenPodTheme.metaFont)
                                .foregroundStyle(DenPodTheme.muted)

                            Spacer()

                            Button("Save to Keychain") {
                                store.saveScrobbleCredentials()
                            }
                            .buttonStyle(.glass)

                            Button("Flush Scrobbles") {
                                Task { @MainActor in
                                    await store.flushPendingScrobbles()
                                }
                            }
                            .buttonStyle(.glassProminent)
                            .tint(store.accent.color)
                            .disabled(store.pendingScrobbleCount == 0 || store.monitor.connectedDevice == nil)
                        }
                    }
                }

                settingsGroup("About Device") {
                    aboutContent
                }
            }
            .frame(maxWidth: 860, alignment: .leading)
            .padding(.horizontal, 32)
            .padding(.vertical, 28)
            .frame(maxWidth: .infinity, alignment: .center)
        }
        .background(DenPodTheme.canvas)
        .task {
            store.monitor.startMonitoring()
        }
    }

    // MARK: - Header & Group Chrome

    private var header: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text("Device")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            Text("Settings")
                .font(DenPodTheme.displayFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("Changes are stored with your synced settings and written to the DenPod on the next sync.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            if let status = store.statusMessage, !status.isEmpty {
                Text(status)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(store.accent.color)
                    .fixedSize(horizontal: false, vertical: true)
                    .padding(.top, 2)
            }
        }
        .padding(.bottom, 4)
    }

    private func settingsGroup<Content: View>(
        _ title: String,
        disabled: Bool = false,
        @ViewBuilder content: () -> Content
    ) -> some View {
        VStack(alignment: .leading, spacing: 16) {
            Text(title)
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            VStack(alignment: .leading, spacing: 20) {
                content()
            }
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .padding(.bottom, 18)
        .frame(maxWidth: .infinity, alignment: .leading)
        .denPodBlockHairline()
        // While a connected device is still being read, its settings
        // pickers are disabled (`settingsEditingDisabled`); with nothing
        // connected they stay enabled.
        .disabled(disabled)
    }

    // MARK: - Accent Swatches & 5-Band EQ

    private func accentPicker(selection: Binding<DenPodAccent>) -> some View {
        HStack(alignment: .top, spacing: 14) {
            ForEach(DenPodAccent.allCases) { accent in
                let isSelected = selection.wrappedValue == accent
                Button {
                    selection.wrappedValue = accent
                } label: {
                    VStack(spacing: 6) {
                        Circle()
                            .fill(accent.color)
                            .frame(width: 28, height: 28)
                            .scaleEffect(isSelected ? 1 : 0.92)
                            .denPodChange(on: isSelected)
                            .overlay {
                                Circle()
                                    .stroke(isSelected ? DenPodTheme.ink : DenPodTheme.hairline,
                                            lineWidth: isSelected ? 2.5 : 1)
                                    .padding(-3)
                            }

                        Text(accent.displayName)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(isSelected ? DenPodTheme.ink : DenPodTheme.muted)

                        Text(accent.hex)
                            .font(DenPodTheme.metaFont.monospacedDigit())
                            .foregroundStyle(DenPodTheme.muted)
                    }
                    .frame(width: 68)
                    .padding(.vertical, 4)
                }
                .buttonStyle(DenPodPress(cover: true))
                .accessibilityLabel("\(accent.displayName), \(accent.hex)")
            }
        }
    }

    private func customEQSection(store: CompanionStore) -> some View {
        @Bindable var bindableStore = store

        return VStack(alignment: .leading, spacing: 12) {
            HStack {
                VStack(alignment: .leading, spacing: 2) {
                    Text("Custom 5-band equalizer")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(DenPodTheme.ink)
                    Text("Adjust -12 to +12 dB per frequency band.")
                        .font(DenPodTheme.metaFont)
                        .foregroundStyle(DenPodTheme.muted)
                }
                Spacer()
                toggle("Custom EQ", isOn: Binding(
                    get: { bindableStore.eqCustomActive },
                    set: {
                        bindableStore.eqCustomActive = $0
                        bindableStore.markSettingsChanged()
                    }
                ))
                Button("Reset Flat") {
                    bindableStore.resetCustomEQ()
                }
                .buttonStyle(.glass)
            }

            VStack(spacing: 8) {
                ForEach(0..<Self.eqBandLabels.count, id: \.self) { index in
                    let value = store.eqCustomBands.indices.contains(index)
                        ? store.eqCustomBands[index] : 0
                    HStack(spacing: 12) {
                        Text(Self.eqBandLabels[index])
                            .font(DenPodTheme.metaFont.monospacedDigit())
                            .foregroundStyle(DenPodTheme.muted)
                            .frame(width: 56, alignment: .leading)

                        Slider(
                            value: Binding(
                                get: { Double(value) },
                                set: { store.setEQBand(index, decibels: Int8($0.rounded())) }
                            ),
                            in: -12...12,
                            step: 1
                        )
                        .tint(store.accent.color)

                        Text(String(format: "%+d dB", value))
                            .font(DenPodTheme.metaFont.monospacedDigit())
                            .foregroundStyle(DenPodTheme.ink)
                            .frame(width: 52, alignment: .trailing)
                    }
                }
            }
        }
    }

    @ViewBuilder
    private var aboutContent: some View {
        if let device = store.monitor.connectedDevice {
            infoRow("Device", device.name)
            infoRow("Board", String(format: "0x%08X", device.boardID))
            infoRow("Bootloader", device.bootloaderVersion.description)
            infoRow("Firmware", device.version.description)
            if let disk = device.bsdDisk {
                infoRow("Disk", "/dev/\(disk)")
            }
            if store.isServiceMode {
                infoRow("Mode", store.serviceModeReadOnly
                        ? "Service Mode (Read-Only)"
                        : "Service Mode (Write Unlocked)")
            }
        } else if let attached = store.monitor.attachedDevice {
            infoRow("Device", attached.name)
            infoRow("Connection", attached.isDFU
                    ? "USB — DFU/Recovery (no volume mounts)"
                    : "USB connected (volume not mounted)")
            if let guidance = store.attachedDeviceGuidance {
                Text(guidance)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        } else {
            Text("No DenPod connected.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
        }
    }

    // MARK: - Bindings marking dirty settings

    private func accentBinding(for store: CompanionStore) -> Binding<DenPodAccent> {
        Binding(
            get: { store.accent },
            set: {
                store.accent = $0
                store.markSettingsChanged()
            }
        )
    }

    private func albumViewBinding(for store: CompanionStore) -> Binding<Bool> {
        Binding(
            get: { store.albumViewList },
            set: {
                store.albumViewList = $0
                store.markSettingsChanged()
            }
        )
    }

    private func showFormatBinding(for store: CompanionStore) -> Binding<Bool> {
        Binding(
            get: { store.showFormatAndBitrate },
            set: {
                store.showFormatAndBitrate = $0
                store.markSettingsChanged()
            }
        )
    }

    private func shuffleBinding(for store: CompanionStore) -> Binding<Bool> {
        Binding(
            get: { store.smartShuffling },
            set: {
                store.smartShuffling = $0
                store.markSettingsChanged()
            }
        )
    }

    private func repeatBinding(for store: CompanionStore) -> Binding<DeviceSettings.RepeatMode> {
        Binding(
            get: { store.repeatMode },
            set: {
                store.repeatMode = $0
                store.markSettingsChanged()
            }
        )
    }

    private func replayGainBinding(for store: CompanionStore) -> Binding<DeviceSettings.ReplayGainMode> {
        Binding(
            get: { store.replayGainMode },
            set: {
                store.replayGainMode = $0
                store.markSettingsChanged()
            }
        )
    }

    private func volumeLimitLevelBinding(for store: CompanionStore)
        -> Binding<DeviceSettings.VolumeLimitLevel> {
        Binding(
            get: { store.volumeLimitLevel },
            set: {
                store.volumeLimitLevel = $0
                store.markSettingsChanged()
            }
        )
    }

    private func playbackSpeedBinding(for store: CompanionStore)
        -> Binding<DeviceSettings.DevicePlaybackSpeed> {
        Binding(
            get: { store.playbackSpeed },
            set: {
                store.playbackSpeed = $0
                store.markSettingsChanged()
            }
        )
    }

    private func eqPresetBinding(for store: CompanionStore) -> Binding<String> {
        Binding(
            get: { store.equalizerPreset },
            set: {
                store.equalizerPreset = $0
                store.eqCustomActive = false
                store.markSettingsChanged()
            }
        )
    }

    private func backlightBinding(for store: CompanionStore) -> Binding<Int> {
        Binding(
            get: { store.backlightTimeoutSeconds },
            set: {
                store.backlightTimeoutSeconds = $0
                store.markSettingsChanged()
            }
        )
    }

    private func sleepTimerBinding(for store: CompanionStore) -> Binding<Int> {
        Binding(
            get: { store.sleepTimerMinutes },
            set: {
                store.sleepTimerMinutes = $0
                store.markSettingsChanged()
            }
        )
    }

    private func brightnessBinding(for store: CompanionStore)
        -> Binding<DeviceSettings.BacklightBrightness> {
        Binding(
            get: { store.backlightBrightness },
            set: {
                store.backlightBrightness = $0
                store.markSettingsChanged()
            }
        )
    }

    private func batteryIconBinding(for store: CompanionStore)
        -> Binding<DeviceSettings.BatteryIconVisibility> {
        Binding(
            get: { store.batteryIconVisibility },
            set: {
                store.batteryIconVisibility = $0
                store.markSettingsChanged()
            }
        )
    }

    // MARK: - Helpers

    private func settingRow<Control: View>(
        _ title: String,
        detail: String,
        @ViewBuilder control: () -> Control
    ) -> some View {
        HStack(alignment: .center, spacing: 24) {
            VStack(alignment: .leading, spacing: 3) {
                Text(title)
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.ink)
                Text(detail)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }

            Spacer(minLength: 24)

            control()
        }
    }

    /// A clean flat inline field: plain text over a single bottom hairline,
    /// never a rounded text-field box.
    private func flatSecureField(_ placeholder: String, text: Binding<String>) -> some View {
        SecureField(placeholder, text: text)
            .textFieldStyle(.plain)
            .font(DenPodTheme.infoFont)
            .foregroundStyle(DenPodTheme.ink)
            .padding(.vertical, 6)
            .frame(width: 240, alignment: .leading)
            .denPodBlockHairline()
    }

    private func toggle(_ title: String, isOn: Binding<Bool>) -> some View {
        HStack(spacing: 8) {
            Text(isOn.wrappedValue ? "On" : "Off")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 24, alignment: .trailing)

            Toggle(title, isOn: isOn)
                .labelsHidden()
                .toggleStyle(.switch)
                .controlSize(.small)
        }
    }

    private func infoRow(_ label: String, _ value: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 16) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 96, alignment: .leading)
            Text(value)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .textSelection(.enabled)
        }
    }

    private static let equalizerPresets: [String] = [
        "Off", "Flat", "Warm", "Rock", "Jazz", "Classical", "Vocal"
    ]

    private static let backlightOptions: [Int] = [5, 15, 30, 60, 0]

    private static let sleepTimerOptions: [Int] = DeviceSettings.sleepTimerMinutesOptions

    private static let eqBandLabels: [String] = [
        "60 Hz", "250 Hz", "1 kHz", "4 kHz", "12 kHz"
    ]
}
