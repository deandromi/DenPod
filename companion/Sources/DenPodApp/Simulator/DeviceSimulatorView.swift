// DenPod companion — the interactive simulator window, kept down to the
// iPod Classic itself.
//
// The 6th/7th-generation anodized aluminum enclosure houses the firmware's own
// 320x240 LCD with nearest-neighbour pixel rendering and a unified Click Wheel
// that accepts circular drags, direct quadrant taps/holds, two-finger scroll
// gestures and keyboard shortcuts. Hardware scenarios, volume loading, audio
// mute and live telemetry tuck cleanly into compact toolbar popovers so the
// window stays minimal.
//
// Everything drawn inside the glass bezel comes straight from the firmware over
// the fake HAL (`tested` and never `run` on hardware — DenPod.md §14.5).

import AppKit
import SwiftUI
import DenPodCompanion

/// The anodized front finish for the iPod Classic enclosure.
public enum IPodClassicFinish: String, CaseIterable, Identifiable, Sendable {
    case silver
    case black

    public var id: String { rawValue }

    public var displayName: String {
        switch self {
        case .silver: return "Silver"
        case .black: return "Black"
        }
    }
}

/// Pure geometric and input conversions for the Click Wheel and scroll trackpad.
///
/// Kept side-effect-free so wheel quadrants, circular scrubbing across the +/-pi
/// seam, and scroll direction stay straightforward to verify in unit tests.
internal enum IPodWheelMath {

    /// Map a point relative to the wheel center (SwiftUI coords: +x right,
    /// +y down) to the closest outer-ring button contact.
    static func quadrant(dx: CGFloat, dy: CGFloat) -> SimButton {
        if abs(dy) >= abs(dx) {
            return dy <= 0 ? .menu : .play
        }
        return dx >= 0 ? .next : .prev
    }

    /// Convert consecutive angles (radians) into signed detents (+1 clockwise,
    /// -1 counter-clockwise), accumulating fractional motion in `remainder`.
    static func angularDetents(from lastAngle: Double,
                               to angle: Double,
                               remainder: inout Double,
                               detentsPerRevolution: Double = 24) -> Int32 {
        let stepAngle = 2 * Double.pi / detentsPerRevolution
        var delta = angle - lastAngle
        while delta > .pi { delta -= 2 * .pi }
        while delta < -.pi { delta += 2 * .pi }
        remainder += delta

        let steps = Int((remainder / stepAngle).rounded(.towardZero))
        guard steps != 0 else { return 0 }
        remainder -= Double(steps) * stepAngle
        return Int32(clamping: steps)
    }

    /// Convert macOS `NSEvent.scrollingDeltaY` into list detents (+1 down, -1 up),
    /// negating `deltaY` so scrolling downward moves down the iPod's menu.
    static func scrollDetents(deltaY: CGFloat,
                              hasPreciseDeltas: Bool,
                              remainder: inout CGFloat,
                              pointsPerDetent: CGFloat = 10) -> Int32 {
        let raw = -deltaY
        guard hasPreciseDeltas else {
            return Int32(raw.rounded(.towardZero))
        }
        remainder += raw
        let steps = Int((remainder / pointsPerDetent).rounded(.towardZero))
        guard steps != 0 else { return 0 }
        remainder -= CGFloat(steps) * pointsPerDetent
        return Int32(clamping: steps)
    }
}

/// The simulator's window content.
///
/// The volume-source actions are wired through `onLoadStagedLibrary` /
/// `stagedLibraryLoader` because staged tracks live in `CompanionStore`.
@MainActor
public struct DeviceSimulatorView: View {

    @State private var controller: DenPodSimulatorController
    private let onLoadStagedLibrary: (() async -> String)?

    @State private var finish: IPodClassicFinish = .silver
    @State private var showingOptions = false
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var toastMessage: String?
    @State private var toastTask: Task<Void, Never>?
    @State private var didAutoLoadStagedLibrary = false
    @State private var isAutoLoadingStagedLibrary = false
    @FocusState private var keyboardFocused: Bool

    private static let bodyWidth: CGFloat = 388
    private static let bodyHeight: CGFloat = 646
    private static let wheelDiameter: CGFloat = 246
    private static let centreDiameter: CGFloat = 86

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
        ZStack(alignment: .bottom) {
            ipodClassic
                .padding(.horizontal, 22)
                .padding(.top, 8)
                .padding(.bottom, 22)

            if let toastMessage {
                Text(toastMessage)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.ink)
                    .lineLimit(2)
                    .multilineTextAlignment(.center)
                    .padding(.horizontal, 12)
                    .padding(.vertical, 6)
                    .background(.regularMaterial, in: Capsule())
                    .overlay {
                        Capsule()
                            .stroke(DenPodTheme.hairline.opacity(0.6), lineWidth: 1)
                    }
                    .shadow(color: .black.opacity(0.14), radius: 8, y: 3)
                    .padding(.horizontal, 24)
                    .padding(.bottom, 10)
                    .transition(.opacity.combined(with: .move(edge: .bottom)))
                    .allowsHitTesting(false)
            }
        }
        .background(DenPodTheme.ground.ignoresSafeArea())
        .background(SimulatorScrollWheelCapture { detents in
            handleWheelTurn(detents)
        })
        .toolbar(removing: .title)
        .toolbarBackgroundVisibility(.hidden, for: .windowToolbar)
        .toolbar {
            ToolbarItem(placement: .principal) {
                Text(simulatorStatusText)
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .lineLimit(1)
                    .help(controller.loadedLibraryPath ?? simulatorStatusText)
            }

            ToolbarItemGroup(placement: .primaryAction) {
                Button {
                    controller.audioMuted.toggle()
                    showToast(controller.audioMuted ? "Audio muted." : "Audio unmuted.")
                } label: {
                    Label(controller.audioMuted ? "Unmute" : "Mute",
                          systemImage: controller.audioMuted
                          ? "speaker.slash" : "speaker.wave.2")
                }
                .help(controller.audioMuted ? "Unmute simulator audio" : "Mute simulator audio")

                Menu {
                    Section(controller.mountedVolumeLabel) {
                        Button("Load Staged Library") {
                            loadStagedLibrary()
                        }
                        .disabled(!controller.isRunning || onLoadStagedLibrary == nil)

                        Button("Open Volume Folder…") {
                            chooseVolumeFolder()
                        }
                        .disabled(!controller.isRunning)

                        Button("Reset to Demo Library") {
                            controller.reset()
                            showToast("Demo library loaded.")
                        }
                        .disabled(!controller.isRunning)
                    }

                    Divider()

                    Button(scrobbleMenuLabel) {
                        importScrobbles()
                    }
                    .disabled(!controller.isRunning)
                } label: {
                    Label("Library", systemImage: "music.note.list")
                }
                .help("Load a volume or import 0xDF scrobbles")

                Button {
                    showingOptions.toggle()
                } label: {
                    Label("Options", systemImage: "slider.horizontal.3")
                }
                .help("Shell finish, scenarios, and live telemetry")
                .popover(isPresented: $showingOptions, arrowEdge: .top) {
                    optionsPopover
                }
            }
        }
        .focusable()
        .focused($keyboardFocused)
        .focusEffectDisabled()
        .onKeyPress(.upArrow) {
            handleWheelTurn(-1)
            return .handled
        }
        .onKeyPress(.downArrow) {
            handleWheelTurn(1)
            return .handled
        }
        .onKeyPress(.return) {
            handleButtonTap(.centre)
            return .handled
        }
        .onKeyPress(.escape) {
            handleButtonTap(.menu)
            return .handled
        }
        .onKeyPress(.delete) {
            handleButtonTap(.menu)
            return .handled
        }
        .onKeyPress(KeyEquivalent("m")) {
            handleButtonTap(.menu)
            return .handled
        }
        .onKeyPress(KeyEquivalent("M")) {
            handleButtonTap(.menu)
            return .handled
        }
        .onKeyPress(.space) {
            handleButtonTap(.play)
            return .handled
        }
        .onKeyPress(.leftArrow) {
            handleButtonTap(.prev)
            return .handled
        }
        .onKeyPress(KeyEquivalent("[")) {
            handleButtonTap(.prev)
            return .handled
        }
        .onKeyPress(.rightArrow) {
            handleButtonTap(.next)
            return .handled
        }
        .onKeyPress(KeyEquivalent("]")) {
            handleButtonTap(.next)
            return .handled
        }
        .onKeyPress(KeyEquivalent("h")) {
            toggleHoldFromUser()
            return .handled
        }
        .onKeyPress(KeyEquivalent("H")) {
            toggleHoldFromUser()
            return .handled
        }
        .onAppear {
            controller.start()
            keyboardFocused = true
            autoLoadStagedLibraryIfNeeded()
        }
        .onDisappear {
            toastTask?.cancel()
            toastTask = nil
            didAutoLoadStagedLibrary = false
            controller.releaseAllButtons()
            controller.stop()
        }
    }

    /// The clear one-line status of the simulator library: loaded (with the
    /// mounted volume), unavailable (the panel shows the reason), or starting.
    private var simulatorStatusText: String {
        if controller.isRunning {
            return "libdenpod_sim.dylib loaded — \(controller.mountedVolumeLabel)"
        }
        if controller.loadError != nil {
            return "Simulator unavailable"
        }
        return "Starting DenPod…"
    }

    /// Load the window's staged library once per appearance, so opening the
    /// simulator from the main window shows the person's own tracks without
    /// another click. The once-per-appearance latch is set only inside the
    /// task, and only when the staged library actually mounted: a failed load
    /// (a missing file, a refused volume) leaves it clear, so closing and
    /// reopening the window — or fixing the file — retries cleanly instead of
    /// latching a failure. The separate in-flight guard keeps a slow load from
    /// starting twice; the task clears it when it finishes, whenever that is.
    /// When nothing is staged the controller keeps the demo library and says
    /// so in its note; the toast only appears when the staged library actually
    /// replaced it.
    private func autoLoadStagedLibraryIfNeeded() {
        guard !didAutoLoadStagedLibrary,
              !isAutoLoadingStagedLibrary,
              controller.isRunning,
              let action = onLoadStagedLibrary
        else { return }
        isAutoLoadingStagedLibrary = true
        Task { @MainActor in
            defer { isAutoLoadingStagedLibrary = false }
            _ = await action()
            if controller.mountedVolumeLabel == "Staged Library" {
                didAutoLoadStagedLibrary = true
                showToast(controller.lastActionNote ?? "Staged library loaded.")
            }
        }
    }

    private var scrobbleMenuLabel: String {
        let count = controller.status.scrobbleCount
        return count > 0
            ? "Import 0xDF Scrobbles (\(count))"
            : "Import 0xDF Scrobbles"
    }

    // MARK: - iPod Classic 6G/7G shell

    private var ipodClassic: some View {
        ZStack(alignment: .top) {
            IPodHoldSwitch(isLocked: controller.holdActive, finish: finish)
                .offset(x: -112, y: -5.5)

            anodizedEnclosure
                .frame(width: Self.bodyWidth, height: Self.bodyHeight)
                .shadow(color: .black.opacity(0.20), radius: 22, y: 12)
                .shadow(color: .black.opacity(0.12), radius: 5, y: 2)

            Color.clear
                .frame(width: 52, height: 22)
                .contentShape(Rectangle())
                .offset(x: -112, y: -7)
                .onTapGesture {
                    keyboardFocused = true
                    toggleHoldFromUser()
                }
                .help(controller.holdActive ? "Unlock Hold switch (H)" : "Lock Hold switch (H)")
                .accessibilityElement(children: .ignore)
                .accessibilityLabel("Hold switch")
                .accessibilityValue(controller.holdActive ? "Locked" : "Unlocked")
                .accessibilityAddTraits(.isButton)
                .accessibilityAction { toggleHoldFromUser() }
        }
        .padding(.top, 7)
    }

    private var anodizedEnclosure: some View {
        ZStack {
            // Polished chamfered aluminum perimeter rim.
            RoundedRectangle(cornerRadius: 45, style: .continuous)
                .fill(LinearGradient(
                    colors: finish.chamferGradient,
                    startPoint: .top,
                    endPoint: .bottom))

            // Main anodized aluminum faceplate with curved 6G edge shading.
            RoundedRectangle(cornerRadius: 43.5, style: .continuous)
                .fill(LinearGradient(
                    colors: finish.bodyGradient,
                    startPoint: .top,
                    endPoint: .bottom))
                .overlay {
                    RoundedRectangle(cornerRadius: 43.5, style: .continuous)
                        .fill(LinearGradient(
                            stops: [
                                .init(color: finish.edgeShade, location: 0.0),
                                .init(color: .clear, location: 0.055),
                                .init(color: .clear, location: 0.945),
                                .init(color: finish.edgeShade, location: 1.0),
                            ],
                            startPoint: .leading,
                            endPoint: .trailing))
                }
                .overlay {
                    RoundedRectangle(cornerRadius: 43.5, style: .continuous)
                        .strokeBorder(LinearGradient(
                            colors: [
                                finish.topSpecular,
                                .clear,
                                finish.bottomShade,
                            ],
                            startPoint: .top,
                            endPoint: .bottom),
                            lineWidth: 1)
                }
                .padding(2)

            VStack(spacing: 0) {
                glassScreenAssembly
                    .padding(.top, 28)

                Spacer()
                    .frame(height: 48)

                IPodClickWheel(
                    diameter: Self.wheelDiameter,
                    centreDiameter: Self.centreDiameter,
                    finish: finish,
                    onTurn: { detents in
                        keyboardFocused = true
                        handleWheelTurn(detents)
                    },
                    onTap: { button in
                        keyboardFocused = true
                        handleButtonTap(button)
                    },
                    onPress: { button, down in
                        keyboardFocused = true
                        handleButtonPress(button, down: down)
                    })
                    .accessibilityLabel("Click wheel")

                Spacer(minLength: 0)
            }
            .frame(width: Self.bodyWidth, height: Self.bodyHeight)
        }
    }

    private var glassScreenAssembly: some View {
        ZStack {
            // Subtle recessed pocket in the aluminum face.
            RoundedRectangle(cornerRadius: 10, style: .continuous)
                .fill(finish.bezelPocketColor)

            // Flush obsidian glass surround (332 x 252).
            RoundedRectangle(cornerRadius: 8, style: .continuous)
                .fill(Color(hex: 0x0B0C0F))
                .frame(width: 332, height: 252)
                .overlay {
                    lcdPanel
                        .frame(width: 320, height: 240)
                        .clipShape(RoundedRectangle(cornerRadius: 2.5, style: .continuous))
                }
                .overlay {
                    // Subtle optical glass sheen along the upper edge.
                    RoundedRectangle(cornerRadius: 8, style: .continuous)
                        .fill(LinearGradient(
                            colors: [.white.opacity(0.065), .clear],
                            startPoint: .topLeading,
                            endPoint: .center))
                        .allowsHitTesting(false)
                }
                .overlay {
                    RoundedRectangle(cornerRadius: 8, style: .continuous)
                        .strokeBorder(Color.white.opacity(finish == .silver ? 0.16 : 0.08),
                                      lineWidth: 0.75)
                }
        }
        .frame(width: 334, height: 254)
        .contentShape(Rectangle())
        .onTapGesture { keyboardFocused = true }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("DenPod screen, \(controller.status.screenName)")
    }

    @ViewBuilder
    private var lcdPanel: some View {
        ZStack {
            Color.black

            if let image = controller.screenImage {
                Image(decorative: image, scale: 1)
                    .resizable()
                    .interpolation(.none)
                    .frame(width: 320, height: 240)
                    .accessibilityHidden(true)

                if controller.isRunning && !controller.status.backlightOn {
                    Color.black.opacity(0.65)
                        .transition(.opacity)
                        .animation(.easeInOut(duration: 0.25),
                                   value: controller.status.backlightOn)
                        .allowsHitTesting(false)
                }
            } else {
                VStack(spacing: 8) {
                    Text(controller.loadError == nil
                         ? "Starting DenPod…"
                         : "Simulator unavailable")
                        .font(DenPodTheme.infoFont)
                        .foregroundStyle(.white.opacity(0.9))

                    if let error = controller.loadError {
                        Text(error)
                            .font(DenPodTheme.metaFont)
                            .foregroundStyle(.white.opacity(0.62))
                            .multilineTextAlignment(.center)
                            .frame(maxWidth: 276)
                    }
                }
                .padding(16)
            }
        }
    }

    // MARK: - Compact Options Popover

    private var optionsPopover: some View {
        VStack(alignment: .leading, spacing: 14) {
            VStack(alignment: .leading, spacing: 6) {
                Text("Shell Finish")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                Picker("Finish", selection: $finish) {
                    ForEach(IPodClassicFinish.allCases) { choice in
                        Text(choice.displayName).tag(choice)
                    }
                }
                .pickerStyle(.segmented)
                .labelsHidden()
            }

            Divider()

            VStack(alignment: .leading, spacing: 6) {
                Text("Hardware Scenarios")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                LazyVGrid(columns: [GridItem(.flexible(), spacing: 6),
                                    GridItem(.flexible(), spacing: 6)],
                          spacing: 6) {
                    scenarioButton("Normal 92%") {
                        controller.setBattery(percent: 92,
                                              usbPresent: false,
                                              charging: false)
                        controller.jumpToScreen(.root)
                        showToast("Battery 92%, normal.")
                    }
                    scenarioButton("Charging") {
                        controller.setBattery(percent: 50,
                                              usbPresent: true,
                                              charging: true)
                        controller.jumpToScreen(.charging)
                        showToast("USB charging connected.")
                    }
                    scenarioButton("Low 5%") {
                        controller.setBattery(percent: 5,
                                              usbPresent: false,
                                              charging: false)
                        showToast("Battery set to 5%.")
                    }
                    scenarioButton("Error Screen") {
                        controller.jumpToScreen(.error)
                        showToast("Error screen shown.")
                    }
                }
            }

            Divider()

            VStack(alignment: .leading, spacing: 5) {
                Text("Live Telemetry")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)

                infoRow("Screen", controller.status.screenName
                        + (controller.holdActive ? " (Hold)" : ""))
                infoRow("Track", controller.status.title.isEmpty
                        ? "—"
                        : (controller.status.artist.isEmpty
                           ? controller.status.title
                           : "\(controller.status.title) · \(controller.status.artist)"))
                infoRow("Audio", controller.status.format.isEmpty
                        ? "\(controller.status.sampleRateHz) Hz"
                        : "\(controller.status.format) · \(controller.status.sampleRateHz) Hz")
                infoRow("Volume", "\(controller.status.volume255) / 255"
                        + (controller.status.muted || controller.audioMuted ? " (muted)" : ""))
                infoRow("Battery", "\(controller.status.batteryPercent)%")
                infoRow("0xDF scrobbles", "\(controller.status.scrobbleCount)")
                infoRow("Watchdog slips", "\(controller.status.watchdogSlips)")
            }

            Divider()

            VStack(alignment: .leading, spacing: 4) {
                Text("↑↓ Scroll · ↩ Select · Esc/M Menu · Space Play · ←→ Skip · H Hold")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted)
                    .fixedSize(horizontal: false, vertical: true)

                Text("Host simulator over fake HAL — tested, not run on device (§14.5).")
                    .font(DenPodTheme.metaFont)
                    .foregroundStyle(DenPodTheme.muted.opacity(0.85))
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .padding(16)
        .frame(width: 288, alignment: .leading)
    }

    private func scenarioButton(_ title: String,
                                action: @escaping () -> Void) -> some View {
        Button(title, action: action)
            .buttonStyle(.bordered)
            .controlSize(.small)
            .frame(maxWidth: .infinity)
            .disabled(!controller.isRunning)
    }

    private func infoRow(_ label: String, _ value: String) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 10) {
            Text(label)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.muted)
            Spacer(minLength: 8)
            Text(value)
                .font(DenPodTheme.metaFont)
                .foregroundStyle(DenPodTheme.ink)
                .monospacedDigit()
                .lineLimit(1)
                .truncationMode(.tail)
        }
    }

    // MARK: - Input & Feedback Actions

    private func handleWheelTurn(_ detents: Int32) {
        guard detents != 0 else { return }
        if controller.holdActive {
            showHoldLockedToast()
        }
        controller.turnWheel(detents)
    }

    private func handleButtonTap(_ button: SimButton) {
        if controller.holdActive && button != .hold {
            showHoldLockedToast()
        }
        controller.tapButton(button)
    }

    private func handleButtonPress(_ button: SimButton, down: Bool) {
        if down && controller.holdActive && button != .hold {
            showHoldLockedToast()
        }
        controller.setButton(button, down: down)
    }

    private func toggleHoldFromUser() {
        controller.toggleHold()
        showToast(controller.holdActive ? "Hold is locked." : "Hold unlocked.")
    }

    private func showHoldLockedToast() {
        showToast("Hold is on — click the top-left switch or press H.")
    }

    private func showToast(_ message: String) {
        toastTask?.cancel()
        withAnimation(reduceMotion ? nil : .easeOut(duration: 0.16)) {
            toastMessage = message
        }
        toastTask = Task { @MainActor in
            try? await Task.sleep(for: .seconds(2.4))
            guard !Task.isCancelled else { return }
            withAnimation(reduceMotion ? nil : .easeIn(duration: 0.18)) {
                toastMessage = nil
            }
        }
    }

    private func loadStagedLibrary() {
        guard let action = onLoadStagedLibrary else {
            showToast("Open from the main app to load staged tracks.")
            return
        }
        Task { @MainActor in
            let note = await action()
            let text = note.isEmpty ? (controller.lastActionNote ?? "Staged library loaded.") : note
            showToast(text)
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
        _ = controller.loadVolume(at: url)
        if let note = controller.lastActionNote {
            showToast(note)
        }
    }

    private func importScrobbles() {
        guard let url = controller.exportStateImageToTemp() else {
            if let note = controller.lastActionNote {
                showToast(note)
            }
            return
        }
        Task { @MainActor in
            defer { try? FileManager.default.removeItem(at: url) }
            if let reader = controller.onImportStateImage {
                let note = await reader(url)
                showToast(note.isEmpty ? "0xDF reader returned no note." : note)
            } else {
                showToast("No 0xDF scrobble reader is wired.")
            }
        }
    }
}

// MARK: - Finish Palette

private extension IPodClassicFinish {

    var chamferGradient: [Color] {
        switch self {
        case .silver:
            return [Color(hex: 0xF7F8FA), Color(hex: 0xC8CCD3), Color(hex: 0x9FA4AD)]
        case .black:
            return [Color(hex: 0x4A4E56), Color(hex: 0x26292E), Color(hex: 0x121417)]
        }
    }

    var bodyGradient: [Color] {
        switch self {
        case .silver:
            return [Color(hex: 0xECEEF1), Color(hex: 0xDFE2E7), Color(hex: 0xD2D6DC)]
        case .black:
            return [Color(hex: 0x33363C), Color(hex: 0x25272C), Color(hex: 0x1C1E22)]
        }
    }

    var edgeShade: Color {
        switch self {
        case .silver: return Color.black.opacity(0.085)
        case .black:  return Color.black.opacity(0.28)
        }
    }

    var topSpecular: Color {
        switch self {
        case .silver: return Color.white.opacity(0.85)
        case .black:  return Color.white.opacity(0.22)
        }
    }

    var bottomShade: Color {
        switch self {
        case .silver: return Color.black.opacity(0.18)
        case .black:  return Color.black.opacity(0.55)
        }
    }

    var bezelPocketColor: Color {
        switch self {
        case .silver: return Color.black.opacity(0.14)
        case .black:  return Color.black.opacity(0.45)
        }
    }

    var wheelWellColor: Color {
        switch self {
        case .silver: return Color(hex: 0xBFC4CC)
        case .black:  return Color(hex: 0x101215)
        }
    }

    var wheelSurfaceGradient: [Color] {
        switch self {
        case .silver:
            return [Color(hex: 0xFAFAFC), Color(hex: 0xF0F1F4)]
        case .black:
            return [Color(hex: 0x1D1F24), Color(hex: 0x15171B)]
        }
    }

    var wheelGlyphColor: Color {
        switch self {
        case .silver: return Color(hex: 0x7A7F87)
        case .black:  return Color(hex: 0xB4BAC2)
        }
    }

    var centreButtonGradient: [Color] {
        switch self {
        case .silver:
            return [Color(hex: 0xE5E7EB), Color(hex: 0xCFD3D9)]
        case .black:
            return [Color(hex: 0x2D3036), Color(hex: 0x1C1E22)]
        }
    }

    var centreRingColor: Color {
        switch self {
        case .silver: return Color(hex: 0xB8BDC6)
        case .black:  return Color(hex: 0x0C0D10)
        }
    }

    var activeWedgeTint: Color {
        switch self {
        case .silver: return Color.black.opacity(0.065)
        case .black:  return Color.white.opacity(0.07)
        }
    }
}

// MARK: - Top-Left Hold Switch

private struct IPodHoldSwitch: View {
    let isLocked: Bool
    let finish: IPodClassicFinish

    var body: some View {
        ZStack(alignment: .top) {
            // Orange indicator revealed when the slider moves into Hold.
            Capsule()
                .fill(isLocked ? Color(hex: 0xEB6B1E) : Color(hex: 0x3E4147))
                .frame(width: 34, height: 4)
                .offset(y: 2.5)

            // Brushed slider cap protruding above the top-left aluminum rim.
            RoundedRectangle(cornerRadius: 2.5, style: .continuous)
                .fill(LinearGradient(
                    colors: finish == .silver
                        ? [Color(hex: 0xD8DCE2), Color(hex: 0x9CA2AB)]
                        : [Color(hex: 0x676C75), Color(hex: 0x3B3F46)],
                    startPoint: .top,
                    endPoint: .bottom))
                .frame(width: 22, height: 7)
                .overlay {
                    HStack(spacing: 2.5) {
                        ForEach(0..<3, id: \.self) { _ in
                            Rectangle()
                                .fill(Color.black.opacity(0.28))
                                .frame(width: 1, height: 3.5)
                        }
                    }
                }
                .overlay {
                    RoundedRectangle(cornerRadius: 2.5, style: .continuous)
                        .strokeBorder(Color.white.opacity(0.28), lineWidth: 0.5)
                }
                .offset(x: isLocked ? 6.5 : -6.5)
        }
        .frame(width: 48, height: 18, alignment: .top)
        .denPodChange(on: isLocked)
        .allowsHitTesting(false)
    }
}

// MARK: - Unified Click Wheel

/// One seamless circular gesture recognizer covering both the Select button
/// and the outer ring so scrubbing can start anywhere on the wheel — even right
/// over MENU or Play/Pause — without accidentally clicking a button.
private struct IPodClickWheel: View {
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    private var isTurning: Bool {
        if case .scrubbing = touchMode { return true }
        return false
    }

    let diameter: CGFloat
    let centreDiameter: CGFloat
    let finish: IPodClassicFinish
    let onTurn: (Int32) -> Void
    let onTap: (SimButton) -> Void
    let onPress: (SimButton, Bool) -> Void

    private enum TouchMode {
        case centre
        case ringCandidate(start: CGPoint, button: SimButton)
        case scrubbing(lastAngle: Double, remainder: Double)
        case ringButton(SimButton)
    }

    @State private var touchMode: TouchMode?
    @State private var holdTask: Task<Void, Never>?
    @State private var pressedQuadrant: SimButton?
    @State private var centreDown = false

    private var centreRadius: CGFloat { centreDiameter / 2 }
    private var wheelRadius: CGFloat { diameter / 2 }

    var body: some View {
        ZStack {
            // Fine recessed groove around the click wheel.
            Circle()
                .fill(finish.wheelWellColor)
                .frame(width: diameter + 2.5, height: diameter + 2.5)

            // Matte Click Wheel surface.
            Circle()
                .fill(LinearGradient(
                    colors: finish.wheelSurfaceGradient,
                    startPoint: .top,
                    endPoint: .bottom))
                .frame(width: diameter, height: diameter)
                .overlay {
                    if let quadrant = pressedQuadrant {
                        QuadrantWedgeHighlight(button: quadrant, diameter: diameter)
                            .fill(finish.activeWedgeTint)
                            .allowsHitTesting(false)
                    }
                }
                .overlay {
                    Circle()
                        .strokeBorder(Color.black.opacity(finish == .silver ? 0.08 : 0.45),
                                      lineWidth: 0.75)
                }

            // The reflection follows the finger one to one, including
            // across the angle seam. Only contact and release are eased.
            if case let .scrubbing(angle, _) = touchMode, !reduceMotion {
                Circle()
                    .trim(from: 0, to: 0.10)
                    .stroke(.white.opacity(finish == .silver ? 0.86 : 0.34),
                            style: StrokeStyle(lineWidth: 2, lineCap: .round))
                    .frame(width: diameter - 11, height: diameter - 11)
                    .rotationEffect(.radians(angle - .pi / 10))
                    .allowsHitTesting(false)
                    .accessibilityHidden(true)
                    .transition(.opacity)
            }

            // Authentic borderless wheel labels & transport glyphs.
            Text("MENU")
                .font(.system(size: 11.5, weight: .semibold, design: .default))
                .tracking(0.8)
                .foregroundStyle(finish.wheelGlyphColor)
                .scaleEffect(pressedQuadrant == .menu ? 0.94 : 1.0)
                .offset(y: -wheelRadius + 24)
                .allowsHitTesting(false)

            Image(systemName: "forward.end.fill")
                .font(.system(size: 13.5, weight: .semibold))
                .foregroundStyle(finish.wheelGlyphColor)
                .scaleEffect(pressedQuadrant == .next ? 0.92 : 1.0)
                .offset(x: wheelRadius - 24)
                .allowsHitTesting(false)

            Image(systemName: "backward.end.fill")
                .font(.system(size: 13.5, weight: .semibold))
                .foregroundStyle(finish.wheelGlyphColor)
                .scaleEffect(pressedQuadrant == .prev ? 0.92 : 1.0)
                .offset(x: -wheelRadius + 24)
                .allowsHitTesting(false)

            Image(systemName: "playpause.fill")
                .font(.system(size: 13, weight: .semibold))
                .foregroundStyle(finish.wheelGlyphColor)
                .scaleEffect(pressedQuadrant == .play ? 0.92 : 1.0)
                .offset(y: wheelRadius - 24)
                .allowsHitTesting(false)

            // Match-anodized Center Select button.
            ZStack {
                Circle()
                    .fill(finish.centreRingColor)
                    .frame(width: centreDiameter + 2, height: centreDiameter + 2)

                Circle()
                    .fill(LinearGradient(
                        colors: finish.centreButtonGradient,
                        startPoint: .top,
                        endPoint: .bottom))
                    .frame(width: centreDiameter, height: centreDiameter)
                    .overlay {
                        Circle()
                            .strokeBorder(
                                Color.white.opacity(finish == .silver ? 0.55 : 0.14),
                                lineWidth: 0.75)
                    }
                    .overlay {
                        if centreDown {
                            Circle()
                                .fill(Color.black.opacity(0.08))
                        }
                    }
                    .scaleEffect(centreDown ? 0.96 : 1.0)
            }
            .allowsHitTesting(false)
        }
        .animation(reduceMotion ? nil : .easeOut(duration: centreDown ? 0.07 : 0.15), value: centreDown)
        .animation(reduceMotion ? nil : .easeOut(duration: 0.12), value: pressedQuadrant)
        .animation(reduceMotion ? nil : .easeOut(duration: 0.12), value: isTurning)
        .frame(width: diameter + 4, height: diameter + 4)
        .contentShape(Circle())
        .gesture(wheelGesture)
        .onDisappear {
            releaseAnyActiveContact()
        }
    }

    private var wheelGesture: some Gesture {
        DragGesture(minimumDistance: 0, coordinateSpace: .local)
            .onChanged { value in
                let center = CGPoint(x: (diameter + 4) / 2, y: (diameter + 4) / 2)
                let dx = value.location.x - center.x
                let dy = value.location.y - center.y
                let radius = hypot(dx, dy)

                if touchMode == nil {
                    if radius <= centreRadius {
                        touchMode = .centre
                        centreDown = true
                        onPress(.centre, true)
                    } else if radius <= wheelRadius + 2 {
                        let button = IPodWheelMath.quadrant(dx: dx, dy: dy)
                        touchMode = .ringCandidate(start: value.location, button: button)
                        pressedQuadrant = button
                        scheduleHoldTimer()
                    }
                    return
                }

                guard case let .ringCandidate(start, _) = touchMode else {
                    if case .scrubbing(let lastAngle, var remainder) = touchMode,
                       radius > 12 {
                        let angle = atan2(Double(dy), Double(dx))
                        let detents = IPodWheelMath.angularDetents(
                            from: lastAngle,
                            to: angle,
                            remainder: &remainder)
                        touchMode = .scrubbing(lastAngle: angle, remainder: remainder)
                        if detents != 0 {
                            onTurn(detents)
                        }
                    }
                    return
                }

                let travel = hypot(value.location.x - start.x, value.location.y - start.y)
                if travel > 8 {
                    holdTask?.cancel()
                    holdTask = nil
                    pressedQuadrant = nil

                    let startAngle = atan2(Double(start.y - center.y),
                                           Double(start.x - center.x))
                    let currentAngle = atan2(Double(dy), Double(dx))
                    var remainder: Double = 0
                    let detents = IPodWheelMath.angularDetents(
                        from: startAngle,
                        to: currentAngle,
                        remainder: &remainder)
                    touchMode = .scrubbing(lastAngle: currentAngle, remainder: remainder)
                    if detents != 0 {
                        onTurn(detents)
                    }
                }
            }
            .onEnded { _ in
                holdTask?.cancel()
                holdTask = nil

                switch touchMode {
                case .centre:
                    centreDown = false
                    onPress(.centre, false)
                case let .ringCandidate(_, button):
                    pressedQuadrant = nil
                    onTap(button)
                case let .ringButton(button):
                    pressedQuadrant = nil
                    onPress(button, false)
                case .scrubbing, .none:
                    pressedQuadrant = nil
                }
                touchMode = nil
            }
    }

    private func scheduleHoldTimer() {
        holdTask?.cancel()
        holdTask = Task { @MainActor in
            try? await Task.sleep(for: .milliseconds(130))
            guard !Task.isCancelled else { return }
            if case let .ringCandidate(_, button) = touchMode {
                touchMode = .ringButton(button)
                pressedQuadrant = button
                onPress(button, true)
            }
        }
    }

    private func releaseAnyActiveContact() {
        holdTask?.cancel()
        holdTask = nil
        switch touchMode {
        case .centre:
            centreDown = false
            onPress(.centre, false)
        case let .ringButton(button):
            pressedQuadrant = nil
            onPress(button, false)
        default:
            pressedQuadrant = nil
            centreDown = false
        }
        touchMode = nil
    }
}

private struct QuadrantWedgeHighlight: Shape {
    let button: SimButton
    let diameter: CGFloat

    func path(in rect: CGRect) -> Path {
        let center = CGPoint(x: rect.midX, y: rect.midY)
        let outerR = diameter / 2
        let innerR: CGFloat = 44

        let startDeg: Double
        switch button {
        case .menu: startDeg = -135
        case .next: startDeg = -45
        case .play: startDeg = 45
        case .prev: startDeg = 135
        default:    startDeg = -135
        }
        let endDeg = startDeg + 90

        var p = Path()
        p.addArc(center: center,
                 radius: outerR,
                 startAngle: .degrees(startDeg),
                 endAngle: .degrees(endDeg),
                 clockwise: false)
        p.addArc(center: center,
                 radius: innerR,
                 startAngle: .degrees(endDeg),
                 endAngle: .degrees(startDeg),
                 clockwise: true)
        p.closeSubpath()
        return p
    }
}

// MARK: - Scroll Wheel Capture

/// Transparent AppKit view capturing trackpad & mouse wheel scroll events
/// inside the simulator window without intercepting clicks (`hitTest` == nil).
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
            let detents = IPodWheelMath.scrollDetents(
                deltaY: event.scrollingDeltaY,
                hasPreciseDeltas: event.hasPreciseScrollingDeltas,
                remainder: &preciseRemainder)
            if detents != 0 {
                onDetents(detents)
            }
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
