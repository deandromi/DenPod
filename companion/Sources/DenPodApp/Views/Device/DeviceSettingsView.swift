// DenPod companion — §4.7's settings, §5.6's five accents, and §7's boundaries.
//
// §7.10 says the device cannot change anything without the app, and §4.7 says
// which seven settings exist. This file is the window where they are edited. It
// is deliberately one column and no cards: §5's museum rules own the content, and
// §7.2's Liquid Glass owns the chrome around it. Nothing here imitates glass or
// draws a panel; a setting is a name, a sentence and a control on white.
//
// Three things are not settings and are written down anyway:
//
//   * **The accent is a set of five** (§5.6). The owner asked that every accent
//     already drawn stay available, so all five swatches are visible with their
//     exact hex values; the selected one is marked with a 3 px ink bar, not a
//     filled block.
//   * **Scrobbling lives here and nowhere else** (§4.7, §7.4). It is off until a
//     person turns it on, it sends listening history and nothing else, and the
//     device never runs it.
//   * **The refusals are part of the screen** (§7.4). No account, no telemetry,
//     no store, no second library, no drag-and-drop bypass. A settings page that
//     quietly omits them would make the app look like every other one.
//
// The type ladder is the macOS one, not the device's (§7.2): Playfair for names
// and headings, the system sans for information. No light weights and no
// uppercase letter-spaced micro-labels.

import Foundation
import SwiftUI
import DenPodCompanion

public struct DeviceSettingsView: View {
    @Environment(CompanionStore.self) private var store

    public init() {}

    public var body: some View {
        @Bindable var store = store

        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                header
                appearanceSection(accent: $store.accent,
                                  density: $store.density)
                playbackSection(showFormat: $store.showFormatAndBitrate,
                                equalizer: $store.equalizerPreset,
                                smartShuffling: $store.smartShuffling,
                                backlight: $store.backlightTimeoutSeconds,
                                volumeLimit: $store.volumeLimitEnabled)
                syncSection(convertAll: $store.convertAllToAAC320,
                            scrobbling: $store.scrobblingEnabled)
                boundariesSection
                aboutSection
                footer
            }
            .frame(maxWidth: 860, alignment: .leading)
            .padding(.horizontal, 36)
            .padding(.vertical, 32)
            .frame(maxWidth: .infinity, alignment: .center)
        }
        .background(DenPodTheme.ground)
        .task {
            store.monitor.startMonitoring()
        }
    }

    // MARK: - header

    private var header: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Device")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)

            Text("Settings")
                .font(DenPodTheme.displayFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("The device's settings, edited here. Nothing is written until the next sync, and the device has no way to change them by itself (§7.10).")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            if let status = store.statusMessage, !status.isEmpty {
                Text(status)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(.bottom, 20)
        .denPodBlockHairline()
    }

    // MARK: - appearance (§5.5, §5.6)

    private func appearanceSection(accent: Binding<DenPodAccent>,
                                   density: Binding<LibraryDensity>) -> some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Appearance")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            settingRow("Accent colour",
                       detail: "One accent per screen at most. These are the five values §5.6 settled, with the hex the panel receives.") {
                accentPicker(selection: accent)
            }

            settingRow("Album view",
                       detail: "Compact is the default and survives a large library. Standard adds a cover to each row. Covers is the 3 × 2 wall.") {
                Picker("Album view", selection: density) {
                    Text("Compact").tag(LibraryDensity.compact)
                    Text("Standard").tag(LibraryDensity.standard)
                    Text("Covers").tag(LibraryDensity.covers)
                }
                .labelsHidden()
                .pickerStyle(.segmented)
                .frame(width: 260)
            }
        }
        .padding(.bottom, 24)
        .denPodBlockHairline()
    }

    private func accentPicker(selection: Binding<DenPodAccent>) -> some View {
        HStack(alignment: .top, spacing: 18) {
            ForEach(DenPodAccent.allCases) { accent in
                let isSelected = selection.wrappedValue == accent
                Button {
                    selection.wrappedValue = accent
                } label: {
                    VStack(spacing: 6) {
                        Rectangle()
                            .fill(accent.color)
                            .frame(width: 24, height: 24)
                            .overlay {
                                Rectangle()
                                    .stroke(DenPodTheme.hairline, lineWidth: 1)
                            }

                        Rectangle()
                            .fill(isSelected ? DenPodTheme.ink : Color.clear)
                            .frame(width: 24, height: 3)

                        Text(accent.displayName)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(isSelected
                                             ? DenPodTheme.ink
                                             : DenPodTheme.muted)

                        Text(accent.hex)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(DenPodTheme.muted)
                    }
                    .frame(width: 74)
                }
                .buttonStyle(.plain)
                .accessibilityLabel("\(accent.displayName), \(accent.hex)")
            }
        }
    }

    // MARK: - playback (§4.7 rows 2–6)

    private func playbackSection(showFormat: Binding<Bool>,
                                 equalizer: Binding<String>,
                                 smartShuffling: Binding<Bool>,
                                 backlight: Binding<Int>,
                                 volumeLimit: Binding<Bool>) -> some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Playback")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            settingRow("Format & bitrate on Now Playing",
                       detail: "Shows the format and bitrate beside the playing track. Off keeps the screen to the music.") {
                toggle("Format & bitrate on Now Playing", isOn: showFormat)
            }

            settingRow("Equalizer",
                       detail: "The preset the device's equalizer opens with. The device's own screen can still move the five bands.") {
                Picker("Equalizer", selection: equalizer) {
                    ForEach(Self.equalizerPresets, id: \.self) { preset in
                        Text(preset).tag(preset)
                    }
                }
                .labelsHidden()
                .pickerStyle(.menu)
                .frame(width: 180)
            }

            settingRow("Smart shuffling",
                       detail: "Shuffles within the library's structure rather than uniformly across every track.") {
                toggle("Smart shuffling", isOn: smartShuffling)
            }

            settingRow("Backlight timeout",
                       detail: "How long the screen stays lit after the last turn.") {
                Picker("Backlight timeout", selection: backlight) {
                    ForEach(Self.backlightOptions, id: \.self) { seconds in
                        Text(seconds == 0 ? "Always on" : "\(seconds) s")
                            .tag(seconds)
                    }
                }
                .labelsHidden()
                .pickerStyle(.menu)
                .frame(width: 140)
            }

            settingRow("Volume limit",
                       detail: "Caps the maximum output volume. The wheel still works below the cap.") {
                toggle("Volume limit", isOn: volumeLimit)
            }
        }
        .padding(.bottom, 24)
        .denPodBlockHairline()
    }

    // MARK: - sync (§7.7)

    private func syncSection(convertAll: Binding<Bool>,
                             scrobbling: Binding<Bool>) -> some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Sync")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            settingRow("Convert everything to AAC 320",
                       detail: "Converts every file during a sync, including files the device could already play. It trades quality for space; leave it off to keep the original where the device can decode it.") {
                toggle("Convert everything to AAC 320", isOn: convertAll)
            }

            settingRow("Scrobbling",
                       detail: "Off until you turn it on. Sends listening history and nothing else, to a service you choose. It lives here, never on the device.") {
                toggle("Scrobbling", isOn: scrobbling)
            }
        }
        .padding(.bottom, 24)
        .denPodBlockHairline()
    }

    // MARK: - boundaries (§7.4)

    private var boundariesSection: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text("Boundaries")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            Text("No account. No telemetry, crash reporting or analytics. No store, catalogue, recommendation or “people also listened to”. No second library. No drag-and-drop path onto the device: music reaches it only through this app, so the app can answer whether a file will play before the sync.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)

            Text("Scrobbling is the one named exception. It is off until you turn it on, for a service you choose, and it sends listening history only. The device never sends anything.")
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.bottom, 24)
        .denPodBlockHairline()
    }

    // MARK: - about (§4.7 row 7)

    private var aboutSection: some View {
        VStack(alignment: .leading, spacing: 10) {
            Text("About")
                .font(DenPodTheme.headingFont)
                .foregroundStyle(DenPodTheme.ink)

            if let device = store.monitor.connectedDevice {
                infoRow("Device", device.name)
                infoRow("Board", String(format: "0x%08X", device.boardID))
                infoRow("Bootloader", device.bootloaderVersion.description)
                infoRow("Firmware", device.version.description)
                if let disk = device.bsdDisk {
                    infoRow("Disk", "/dev/\(disk)")
                }
            } else {
                Text("No device connected.")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
            }
        }
        .padding(.bottom, 24)
        .denPodBlockHairline()
    }

    private var footer: some View {
        Text("Settings are kept with the window's library and written to the device on the next sync. §7.10: the device can play without the companion, but it cannot reconfigure itself.")
            .font(DenPodTheme.metaFont)
            .foregroundStyle(DenPodTheme.muted)
            .fixedSize(horizontal: false, vertical: true)
    }

    // MARK: - rows

    private func settingRow<Control: View>(_ title: String,
                                           detail: String,
                                           @ViewBuilder control: () -> Control) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 24) {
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

    private func toggle(_ title: String, isOn: Binding<Bool>) -> some View {
        HStack(spacing: 8) {
            Text(isOn.wrappedValue ? "On" : "Off")
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
                .frame(width: 22, alignment: .trailing)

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

    // MARK: - values

    /// The presets the menu offers. "Off" and "Warm" are the two names §4.7 and
    /// the device's equalizer header already use; the rest are ordinary preset
    /// names, not a second preset format. The device's own screen can move the
    /// five bands after a preset is chosen.
    private static let equalizerPresets: [String] = [
        "Off", "Flat", "Warm", "Rock", "Jazz", "Classical", "Vocal"
    ]

    /// §4.7 row 5's five choices. Zero is the "Always on" sentinel; the store's
    /// default is 15 seconds.
    private static let backlightOptions: [Int] = [5, 15, 30, 60, 0]
}
