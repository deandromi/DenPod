// DenPod companion — the interactive simulator window, drawn as a museum
// object rather than as a dashboard.
//
// The screen is the firmware's own 320x240 panel, scaled to 640x480 with
// nearest-neighbour interpolation: §5's pixels are meant to be counted, not
// smoothed. The wheel below it is a real click wheel — a circular drag turns
// it, each labelled contact presses and releases, a two-finger scroll spins it,
// and the keyboard has the same five contacts on its keys.
//
// The panel on the right is inspection, not decoration: it names the screen,
// the backlight, the rate, the volume, the track, the `0xDF` scrobbles and the
// watchdog. A footer says what §14.5 says: this is a host simulator over the
// fake HAL, `tested` and not `run` on a device.
//
// Nothing in this file invents a colour or a type size. The palette and the
// families are `DenPodTheme`'s (§5.6, §5.2), and the screen is drawn by the
// firmware, not here.

import AppKit
import SwiftUI
import DenPodCompanion

/// The simulator's window content.
///
/// The volume-source buttons are wired through `onLoadStagedLibrary` because
/// the staged files live in `CompanionStore`, which this view does not own.
/// The coordinator can pass a closure that calls
/// `controller.loadStagedLibrary(tracks:stagedFiles:playlists:settings:)`; when
/// no closure is supplied the button says so rather than pretending.
@MainActor
public struct DeviceSimulatorView: View {

    @State private var controller: DenPodSimulatorController
    private let onLoadStagedLibrary: (() async -> String)?

    @State private var panelNote: String?
    @FocusState private var keyboardFocused: Bool

    public init(controller: DenPodSimulatorController? = nil,
                onLoadStagedLibrary: (() async -> String)? = nil,
                onImportStateImage: ((URL) async -> String)? = nil) {
        let made = controller ?? DenPodSimulatorController()
        if let onImportStateImage {
            made.onImportStateImage = onImportStateImage
        }
        _controller = State(initialValue: made)
        self.onLoadStagedLibrary = onLoadStagedLibrary
    }

    /// The wiring form: the closure receives the view's own controller, so the
    /// caller does not have to retain a second reference to it.
    public init(controller: DenPodSimulatorController? = nil,
                onImportStateImage: ((URL) async -> String)? = nil,
                stagedLibraryLoader: @escaping (DenPodSimulatorController) async -> String) {
        let made = controller ?? DenPodSimulatorController()
        if let onImportStateImage {
            made.onImportStateImage = onImportStateImage
        }
        _controller = State(initialValue: made)
        self.onLoadStagedLibrary = { await stagedLibraryLoader(made) }
    }

    public var body: some View {
        ScrollView {
            HStack(alignment: .top, spacing: 30) {
                simulator
                Divider()
                    .overlay(DenPodTheme.hairline)
                controls
            }
            .padding(28)
            .frame(maxWidth: .infinity, alignment: .center)
        }
        .background(DenPodTheme.canvas)
        .focusable()
        .focused($keyboardFocused)
        .focusEffectDisabled()
        .onKeyPress(.upArrow) {
            controller.turnWheel(-1)
            return .handled
        }
        .onKeyPress(.downArrow) {
            controller.turnWheel(1)
            return .handled
        }
        .onKeyPress(.return) {
            controller.tapButton(.centre)
            return .handled
        }
        .onKeyPress(.escape) {
            controller.tapButton(.menu)
            return .handled
        }
        .onKeyPress(.leftArrow) {
            controller.tapButton(.menu)
            return .handled
        }
        .onKeyPress(.space) {
            controller.tapButton(.play)
            return .handled
        }
        .onKeyPress(.rightArrow) {
            controller.tapButton(.next)
            return .handled
        }
        .onKeyPress(KeyEquivalent("[")) {
            controller.tapButton(.prev)
            return .handled
        }
        .onKeyPress(KeyEquivalent("h")) {
            controller.toggleHold()
            return .handled
        }
        .onKeyPress(KeyEquivalent("H")) {
            controller.toggleHold()
            return .handled
        }
        .onAppear {
            controller.start()
            keyboardFocused = true
        }
        .onDisappear {
            controller.releaseAllButtons()
            controller.stop()
        }
    }

    // MARK: - the object

    private var simulator: some View {
        VStack(spacing: 24) {
            screen
            SimulatorClickWheel(
                onTurn: { detents in controller.turnWheel(detents) },
                onPress: { button, down in
                    controller.setButton(button, down: down)
                })
            .accessibilityLabel("Click wheel")
        }
        .frame(width: 640)
        .background(SimulatorScrollWheelCapture { detents in
            controller.turnWheel(detents)
        })
    }

    private var screen: some View {
        ZStack {
            RoundedRectangle(cornerRadius: 8)
                .fill(Color.black)

            if let image = controller.screenImage {
                Image(decorative: image, scale: 1)
                    .resizable()
                    .interpolation(.none)
                    .frame(width: 640, height: 480)
                    .accessibilityHidden(true)
            } else {
                VStack(spacing: 10) {
                    Text(controller.loadError == nil
                         ? "The simulator is starting."
                         : "The simulator could not start.")
                        .font(DenPodTheme.nameFont)
                        .foregroundStyle(.white)
                    if let error = controller.loadError {
                        Text(error)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(.white.opacity(0.7))
                            .multilineTextAlignment(.center)
                            .frame(maxWidth: 520)
                    }
                }
            }
        }
        .frame(width: 640, height: 480)
        .clipShape(RoundedRectangle(cornerRadius: 6))
        .padding(6)
        .background {
            RoundedRectangle(cornerRadius: 10)
                .fill(Color.black)
        }
        .overlay {
            RoundedRectangle(cornerRadius: 10)
                .stroke(DenPodTheme.hairline, lineWidth: 1)
        }
        .contentShape(Rectangle())
        .onTapGesture { keyboardFocused = true }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("DenPod screen, \(controller.status.screenName)")
    }

    // MARK: - the panel

    private var controls: some View {
        VStack(alignment: .leading, spacing: 22) {
            volumeSource
            sectionHairline
            switches
            sectionHairline
            scenarios
            sectionHairline
            telemetry
            sectionHairline
            footer
        }
        .frame(width: 340, alignment: .leading)
    }

    private var volumeSource: some View {
        VStack(alignment: .leading, spacing: 10) {
            sectionTitle("Volume Source")
            Text(controller.mountedVolumeLabel)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)

            Button("Load Staged Library") {
                loadStagedLibrary()
            }
            .buttonStyle(.borderedProminent)
            .disabled(!controller.isRunning)

            HStack(spacing: 8) {
                Button("Open Volume Folder…") {
                    chooseVolumeFolder()
                }
                .disabled(!controller.isRunning)

                Button("Reset to Demo") {
                    panelNote = nil
                    controller.reset()
                }
                .disabled(!controller.isRunning)
            }
            .buttonStyle(.bordered)
            .controlSize(.small)

            if let note = panelNote ?? controller.lastActionNote {
                Text(note)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private var switches: some View {
        VStack(alignment: .leading, spacing: 10) {
            sectionTitle("Audio & Switches")
            Toggle("Mute speaker", isOn: Binding(
                get: { controller.audioMuted },
                set: { value in
                    panelNote = nil
                    controller.audioMuted = value
                }))
                .font(DenPodTheme.infoFont)
            Toggle("Hold switch", isOn: Binding(
                get: { controller.holdActive },
                set: { _ in
                    panelNote = nil
                    controller.toggleHold()
                }))
                .font(DenPodTheme.infoFont)
        }
    }

    private var scenarios: some View {
        VStack(alignment: .leading, spacing: 10) {
            sectionTitle("Hardware Scenarios")
            scenarioButton("Normal (92%)") {
                panelNote = nil
                controller.setBattery(percent: 92,
                                      usbPresent: false,
                                      charging: false)
                controller.jumpToScreen(.root)
            }
            scenarioButton("Charging USB") {
                panelNote = nil
                controller.setBattery(percent: 50,
                                      usbPresent: true,
                                      charging: true)
                controller.jumpToScreen(.charging)
            }
            scenarioButton("Low Battery (5%)") {
                panelNote = nil
                controller.setBattery(percent: 5,
                                      usbPresent: false,
                                      charging: false)
            }
            scenarioButton("Safe Mode Test (Error Screen)") {
                panelNote = nil
                controller.jumpToScreen(.error)
            }
        }
    }

    private var telemetry: some View {
        VStack(alignment: .leading, spacing: 8) {
            sectionTitle("Live Telemetry")
            telemetryRow("Screen", controller.status.screenName)
            telemetryRow("Backlight", controller.status.backlightOn ? "on" : "off")
            telemetryRow("Sample rate", "\(controller.status.sampleRateHz) Hz")
            telemetryRow("Volume", "\(controller.status.volume255) / 255"
                + (controller.status.muted ? " (muted)" : ""))
            telemetryRow("Battery", "\(controller.status.batteryPercent)%")
            telemetryRow("Title", controller.status.title.isEmpty
                ? "—" : controller.status.title)
            telemetryRow("Artist", controller.status.artist.isEmpty
                ? "—" : controller.status.artist)
            telemetryRow("Album", controller.status.album.isEmpty
                ? "—" : controller.status.album)
            telemetryRow("Format", controller.status.format.isEmpty
                ? "—" : controller.status.format)

            HStack(alignment: .firstTextBaseline) {
                Text("0xDF scrobbles")
                    .font(DenPodTheme.infoFont)
                    .foregroundStyle(DenPodTheme.muted)
                Spacer(minLength: 8)
                Text("\(controller.status.scrobbleCount)")
                    .font(DenPodTheme.infoFont)
                    .monospacedDigit()
            }

            Button("Import 0xDF Scrobbles") {
                importScrobbles()
            }
            .buttonStyle(.bordered)
            .controlSize(.small)
            .disabled(!controller.isRunning)

            telemetryRow("Watchdog slips",
                         controller.status.watchdogSlips == 0
                         ? "0"
                         : "\(controller.status.watchdogSlips)")
        }
    }

    private var footer: some View {
        Text("Host simulator over fake HAL (tested, not run on device — DenPod.md §14.5).")
            .font(DenPodTheme.metaFont)
            .foregroundStyle(DenPodTheme.muted)
            .fixedSize(horizontal: false, vertical: true)
    }

    private var sectionHairline: some View {
        Rectangle()
            .fill(DenPodTheme.hairline)
            .frame(height: 1)
    }

    private func sectionTitle(_ text: String) -> some View {
        Text(text)
            .font(DenPodTheme.headingFont)
            .foregroundStyle(DenPodTheme.ink)
    }

    private func telemetryRow(_ label: String, _ value: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text(label)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.muted)
            Spacer(minLength: 8)
            Text(value)
                .font(DenPodTheme.infoFont)
                .foregroundStyle(DenPodTheme.ink)
                .multilineTextAlignment(.trailing)
                .lineLimit(2)
                .truncationMode(.tail)
        }
    }

    private func scenarioButton(_ title: String,
                                action: @escaping () -> Void) -> some View {
        Button(title, action: action)
            .buttonStyle(.bordered)
            .controlSize(.small)
            .frame(maxWidth: .infinity, alignment: .leading)
    }

    // MARK: - actions

    private func loadStagedLibrary() {
        guard let action = onLoadStagedLibrary else {
            panelNote = "The staged library is not wired yet. "
                + "Load a volume folder or reset to the demo."
            return
        }
        Task { @MainActor in
            let note = await action()
            panelNote = note.isEmpty ? controller.lastActionNote : note
        }
    }

    private func chooseVolumeFolder() {
        let panel = NSOpenPanel()
        panel.canChooseDirectories = true
        panel.canChooseFiles = false
        panel.allowsMultipleSelection = false
        panel.prompt = "Load Volume"
        panel.message = "Choose a DenPod volume folder; it must contain denpod-index."
        guard panel.runModal() == .OK, let url = panel.url else { return }
        panelNote = nil
        _ = controller.loadVolume(at: url)
        panelNote = controller.lastActionNote
    }

    private func importScrobbles() {
        guard let url = controller.exportStateImageToTemp() else {
            panelNote = controller.lastActionNote
            return
        }
        Task { @MainActor in
            defer { try? FileManager.default.removeItem(at: url) }
            if let reader = controller.onImportStateImage {
                let note = await reader(url)
                panelNote = note.isEmpty
                    ? "The 0xDF reader returned no note." : note
            } else {
                panelNote = "No 0xDF scrobble reader is wired to this simulator."
            }
        }
    }
}

// MARK: - the wheel

/// The click wheel, at the device's proportion but drawn in the Mac's palette.
///
/// The ring is a circular `DragGesture`: the angle between two drag positions
/// becomes detents, clockwise downward like the product's own list. The five
/// labelled contacts are press-and-release views, so the firmware's own
/// 750 ms Menu and 3 s Centre timers see a real down interval while the display
/// pump keeps the fake clock moving.
private struct SimulatorClickWheel: View {

    let onTurn: (Int32) -> Void
    let onPress: (SimButton, Bool) -> Void

    @State private var lastAngle: Double?
    @State private var accumulatedAngle: Double = 0

    private static let diameter: CGFloat = 224
    private static let centreDiameter: CGFloat = 88
    private static let detentAngle = 2 * Double.pi / 24

    var body: some View {
        ZStack {
            Circle()
                .fill(DenPodTheme.surface)
                .overlay {
                    Circle().stroke(DenPodTheme.hairline, lineWidth: 1)
                }
                .contentShape(Circle())
                .gesture(ringDrag)

            SimulatorPressButton(label: "MENU", width: 64, height: 24) { down in
                onPress(.menu, down)
            }
            .offset(y: -86)

            SimulatorPressButton(label: "PREV", width: 54, height: 24) { down in
                onPress(.prev, down)
            }
            .offset(x: -82)

            SimulatorPressButton(label: "NEXT", width: 54, height: 24) { down in
                onPress(.next, down)
            }
            .offset(x: 82)

            SimulatorPressButton(label: "PLAY", width: 58, height: 24) { down in
                onPress(.play, down)
            }
            .offset(y: 86)

            SimulatorPressButton(label: "SELECT",
                                 width: Self.centreDiameter,
                                 height: Self.centreDiameter,
                                 circular: true) { down in
                onPress(.centre, down)
            }
        }
        .frame(width: Self.diameter, height: Self.diameter)
    }

    private var ringDrag: some Gesture {
        DragGesture(minimumDistance: 2)
            .onChanged { value in
                let centre = CGPoint(x: Self.diameter / 2,
                                     y: Self.diameter / 2)
                let dx = value.location.x - centre.x
                let dy = value.location.y - centre.y
                guard (dx * dx + dy * dy).squareRoot() > 32 else { return }

                let angle = atan2(dy, dx)
                defer { lastAngle = angle }
                guard let last = lastAngle else { return }

                var delta = angle - last
                if delta > .pi { delta -= 2 * .pi }
                if delta < -.pi { delta += 2 * .pi }
                accumulatedAngle += delta

                while abs(accumulatedAngle) >= Self.detentAngle {
                    let direction: Int32 = accumulatedAngle > 0 ? 1 : -1
                    accumulatedAngle -= Double(direction) * Self.detentAngle
                    onTurn(direction)
                }
            }
            .onEnded { _ in
                lastAngle = nil
                accumulatedAngle = 0
            }
    }
}

/// One press-and-release contact. The action is called with `true` on mouse
/// down and `false` on the matching up, including when the view disappears
/// mid-press so no contact is left closed.
private struct SimulatorPressButton: View {

    let label: String
    let width: CGFloat
    let height: CGFloat
    var circular = false
    let action: (Bool) -> Void

    @State private var isDown = false

    var body: some View {
        Text(label)
            .font(DenPodTheme.metaFont)
            .foregroundStyle(DenPodTheme.ink)
            .frame(width: width, height: height)
            .background {
                if circular {
                    Circle().fill(DenPodTheme.canvas)
                } else {
                    Capsule().fill(DenPodTheme.canvas)
                }
            }
            .overlay {
                if circular {
                    Circle().stroke(DenPodTheme.hairline, lineWidth: 1)
                } else {
                    Capsule().stroke(DenPodTheme.hairline, lineWidth: 1)
                }
            }
            .scaleEffect(isDown ? 0.96 : 1)
            .contentShape(Rectangle())
            .gesture(
                DragGesture(minimumDistance: 0)
                    .onChanged { _ in
                        guard !isDown else { return }
                        isDown = true
                        action(true)
                    }
                    .onEnded { _ in
                        guard isDown else { return }
                        isDown = false
                        action(false)
                    })
            .onDisappear {
                if isDown {
                    isDown = false
                    action(false)
                }
            }
            .accessibilityLabel(label)
    }
}

// MARK: - scroll wheel capture

/// A transparent AppKit view whose reason for existing is `scrollWheel(with:)`.
///
/// The view itself is placed behind the simulator's content, so it must not
/// steal mouse clicks (`hitTest` returns nil for that); the coordinator also
/// watches the window's local scroll events and only forwards those whose
/// location is inside this view. The result is one Magic Mouse or trackpad
/// flick spinning the wheel without a click landing anywhere it should not.
private struct SimulatorScrollWheelCapture: NSViewRepresentable {

    let onDetents: (Int32) -> Void

    func makeCoordinator() -> Coordinator {
        Coordinator(onDetents: onDetents)
    }

    func makeNSView(context: Context) -> NSView {
        let view = CaptureView()
        context.coordinator.view = view
        view.onWindowChanged = { window in
            context.coordinator.attach(to: window)
        }
        view.onScroll = { event in
            context.coordinator.deliver(event)
        }
        return view
    }

    func updateNSView(_ nsView: NSView, context: Context) {
        context.coordinator.onDetents = onDetents
    }

    static func dismantleNSView(_ nsView: NSView, coordinator: Coordinator) {
        coordinator.stop()
    }

    final class CaptureView: NSView {
        var onWindowChanged: ((NSWindow?) -> Void)?
        var onScroll: ((NSEvent) -> Void)?

        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            onWindowChanged?(window)
        }

        override func scrollWheel(with event: NSEvent) {
            onScroll?(event)
        }

        /// Clicks belong to the SwiftUI content above this background view.
        override func hitTest(_ point: NSPoint) -> NSView? { nil }

        override var isOpaque: Bool { false }
    }

    @MainActor
    final class Coordinator {
        var onDetents: (Int32) -> Void
        weak var view: NSView?
        private var monitor: Any?
        private weak var window: NSWindow?
        private var preciseRemainder: CGFloat = 0

        init(onDetents: @escaping (Int32) -> Void) {
            self.onDetents = onDetents
        }

        func attach(to window: NSWindow?) {
            stop()
            self.window = window
            guard window != nil else { return }
            monitor = NSEvent.addLocalMonitorForEvents(matching: .scrollWheel) {
                [weak self] event in
                guard let self else { return event }
                let handled = MainActor.assumeIsolated { () -> Bool in
                    guard let view = self.view,
                          let window = self.window,
                          event.window === window else {
                        return false
                    }
                    let point = view.convert(event.locationInWindow, from: nil)
                    guard view.bounds.contains(point) else { return false }
                    self.deliver(event)
                    return true
                }
                return handled ? nil : event
            }
        }

        func deliver(_ event: NSEvent) {
            let raw = event.scrollingDeltaY
            guard event.hasPreciseScrollingDeltas else {
                let detents = Int32(raw.rounded(.towardZero))
                if detents != 0 { onDetents(detents) }
                return
            }

            // A trackpad reports points, not notches. Accumulate them so a
            // slow drag still crosses the 12-point detent instead of rounding
            // every one of its events to zero.
            preciseRemainder += raw
            let detents = Int(preciseRemainder / 12)
            guard detents != 0 else { return }
            preciseRemainder -= CGFloat(detents) * 12
            onDetents(Int32(detents))
        }

        func stop() {
            preciseRemainder = 0
            if let monitor {
                NSEvent.removeMonitor(monitor)
                self.monitor = nil
            }
        }
    }
}
