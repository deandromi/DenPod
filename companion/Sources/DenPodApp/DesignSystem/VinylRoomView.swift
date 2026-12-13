// DenPod companion — §5.3's Vinyl Corner Studio, drawn once for the Mac.
//
// The room is the one mark that lives on every screen: an isometric corner,
// open at the top, with a doorway on the front-left wall and the turntable in
// the corner. The geometry is the device's 24x24 mark enlarged, not a second
// drawing: the same six points — the open roof's ridge, the two upper corners,
// the two wall bases and the front corner of the floor — build every face.
//
// Only the room animates. Empty and error pulse their state colour on a
// four-second cycle; syncing and charging fill from the floor up; syncing also
// releases the music bubbles through the open roof. The space around the room
// is still, and the walls, shelves and turntable never move.
//
// The Mac has more pixels than the panel, so the line weights and the small
// furniture are redrawn for the display rather than scaled from the 24-pixel
// mark. The design box is 100x100; every coordinate below is in that box.

import Foundation
import SwiftUI

/// §5.3's four room states, plus the quiet and connected states the companion
/// shows when there is no failure to report.
public enum VinylRoomState: Equatable, Sendable {
    case idle
    case connected
    case empty
    case error
    case syncing(progress: Double)
    case charging(progress: Double)
}

private extension VinylRoomState {
    /// The fill level, clamped to the range the document promises.
    var progress: Double {
        switch self {
        case .syncing(let progress), .charging(let progress):
            return min(max(progress, 0), 1)
        case .idle, .connected, .empty, .error:
            return 0
        }
    }

    var isFilling: Bool {
        switch self {
        case .syncing, .charging:
            return true
        case .idle, .connected, .empty, .error:
            return false
        }
    }

    var isPulsing: Bool {
        switch self {
        case .empty, .error:
            return true
        case .idle, .connected, .syncing, .charging:
            return false
        }
    }

    var isSyncing: Bool {
        if case .syncing = self { return true }
        return false
    }

    /// A timeline is needed for the pulse and for the rising bubbles. The fill
    /// is a shape with its own `animatableData`, so charging stays static here.
    var hasContinuousAnimation: Bool {
        switch self {
        case .empty, .error, .syncing:
            return true
        case .idle, .connected, .charging:
            return false
        }
    }
}

/// §5.3's Vinyl Corner Studio at a Mac's size.
///
/// The default 72 pt is the empty-state size; the same view scales for a
/// sidebar badge or a hero panel. The room is square, and the space above the
/// open roof is reserved for the bubbles.
public struct VinylRoomView: View {
    public let state: VinylRoomState
    public let accent: DenPodAccent
    public let size: CGFloat

    /// The fill follows the state's progress, but through an animatable shape
    /// so a plan that advances in one step still rises smoothly.
    @State private var shownProgress: Double

    public init(state: VinylRoomState,
                accent: DenPodAccent = .terracotta,
                size: CGFloat = 72) {
        self.state = state
        self.accent = accent
        self.size = size
        _shownProgress = State(initialValue: state.progress)
    }

    public var body: some View {
        ZStack {
            RoomBaseLayer()
            fillLayer
            RoomLineLayer()
            RoomStateLayer(state: state, accent: accent)
        }
        .frame(width: max(size, 1), height: max(size, 1))
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(roomAccessibilityLabel)
        .onChange(of: state) { _, newState in
            shownProgress = newState.progress
        }
    }

    /// The green fill sits between the room's base colours and its line art,
    /// so the shelves and the turntable stay readable while the room fills.
    @ViewBuilder
    private var fillLayer: some View {
        if state.isFilling {
            ZStack {
                RoomFillShape(progress: shownProgress)
                    .fill(DenPodTheme.roomSync.opacity(0.30))
                RoomFillEdgeShape(progress: shownProgress)
                    .stroke(DenPodTheme.roomSync, lineWidth: 1.4)
            }
            .mask(RoomSilhouetteShape())
            .animation(.easeInOut(duration: 0.55), value: shownProgress)
            .allowsHitTesting(false)
        }
    }

    private var roomAccessibilityLabel: String {
        switch state {
        case .idle:
            return "Vinyl Corner Studio"
        case .connected:
            return "Connected"
        case .empty:
            return "Library empty"
        case .error:
            return "Error"
        case .syncing(let progress):
            return "Syncing, \(percent(progress)) percent"
        case .charging(let progress):
            return "Charging, \(percent(progress)) percent"
        }
    }

    private func percent(_ value: Double) -> Int {
        Int((min(max(value, 0), 1) * 100).rounded())
    }
}

// MARK: - The room's geometry

private enum RoomWallSide {
    case left
    case right
}

/// The design box is 100x100. The six shell points are §5.3's isometric corner:
/// the roof ridge at the top centre, the two upper corners, the two wall bases
/// and the floor's front corner. The open roof is the V between the upper
/// corners; the floor is the diamond below it.
private struct RoomGeometry {
    let box: CGRect

    init(rect: CGRect) {
        let side = min(rect.width, rect.height)
        self.box = CGRect(x: rect.midX - side / 2,
                          y: rect.midY - side / 2,
                          width: side,
                          height: side)
    }

    var scale: CGFloat { box.width / 100 }

    func point(_ x: CGFloat, _ y: CGFloat) -> CGPoint {
        CGPoint(x: box.minX + x * scale, y: box.minY + y * scale)
    }

    func rect(_ x: CGFloat, _ y: CGFloat,
              _ width: CGFloat, _ height: CGFloat) -> CGRect {
        CGRect(x: box.minX + x * scale,
               y: box.minY + y * scale,
               width: width * scale,
               height: height * scale)
    }

    /// The whole room: two walls and the floor, open at the roof.
    var silhouette: Path {
        var path = Path()
        path.move(to: point(50, 12))
        path.addLine(to: point(6, 34))
        path.addLine(to: point(6, 78))
        path.addLine(to: point(50, 100))
        path.addLine(to: point(94, 78))
        path.addLine(to: point(94, 34))
        path.closeSubpath()
        return path
    }

    /// The front-left wall, the one with the doorway.
    var leftWall: Path {
        var path = Path()
        path.move(to: point(50, 12))
        path.addLine(to: point(6, 34))
        path.addLine(to: point(6, 78))
        path.addLine(to: point(50, 56))
        path.closeSubpath()
        return path
    }

    /// The front-right wall, with the record shelf and the console.
    var rightWall: Path {
        var path = Path()
        path.move(to: point(50, 12))
        path.addLine(to: point(94, 34))
        path.addLine(to: point(94, 78))
        path.addLine(to: point(50, 56))
        path.closeSubpath()
        return path
    }

    /// The floor diamond, from the inner corner to the front.
    var floor: Path {
        var path = Path()
        path.move(to: point(50, 56))
        path.addLine(to: point(94, 78))
        path.addLine(to: point(50, 100))
        path.addLine(to: point(6, 78))
        path.closeSubpath()
        return path
    }

    /// A wall-local rectangle has x along the wall's top edge and y downward.
    /// The shear is what makes the shelves, the console and the doorway sit in
    /// the wall plane rather than float in front of it.
    func wallTransform(_ side: RoomWallSide) -> CGAffineTransform {
        let sign: CGFloat = side == .left ? -1 : 1
        let origin = point(50, 12)
        return CGAffineTransform(a: sign * scale,
                                 b: 0.5 * scale,
                                 c: 0,
                                 d: scale,
                                 tx: origin.x,
                                 ty: origin.y)
    }

    /// The arched doorway on the front-left wall. It is built in wall-local
    /// coordinates and sheared with the wall, so the arch leans with the room.
    var doorway: Path {
        let x0: CGFloat = 11
        let x1: CGFloat = 25
        let bottom: CGFloat = 44
        let spring: CGFloat = 21
        let radius = (x1 - x0) / 2

        var path = Path()
        path.move(to: CGPoint(x: x0, y: bottom))
        path.addLine(to: CGPoint(x: x0, y: spring))
        path.addArc(center: CGPoint(x: (x0 + x1) / 2, y: spring),
                    radius: radius,
                    startAngle: .degrees(180),
                    endAngle: .degrees(360),
                    clockwise: false)
        path.addLine(to: CGPoint(x: x1, y: bottom))
        path.closeSubpath()
        return path.applying(wallTransform(.left))
    }
}

private struct RoomSilhouetteShape: Shape {
    func path(in rect: CGRect) -> Path {
        RoomGeometry(rect: rect).silhouette
    }
}

private struct LeftWallShape: Shape {
    func path(in rect: CGRect) -> Path {
        RoomGeometry(rect: rect).leftWall
    }
}

private struct RightWallShape: Shape {
    func path(in rect: CGRect) -> Path {
        RoomGeometry(rect: rect).rightWall
    }
}

private struct FloorShape: Shape {
    func path(in rect: CGRect) -> Path {
        RoomGeometry(rect: rect).floor
    }
}

/// A horizontal band from the floor up to the state's progress. The band is
/// masked by the room silhouette in the view, so it fills the corner rather
/// than a rectangle around it.
private struct RoomFillShape: Shape {
    var progress: Double

    var animatableData: Double {
        get { progress }
        set { progress = newValue }
    }

    func path(in rect: CGRect) -> Path {
        let clamped = min(max(progress, 0), 1)
        let height = rect.height * CGFloat(clamped)
        return Path(CGRect(x: rect.minX,
                           y: rect.maxY - height,
                           width: rect.width,
                           height: height))
    }
}

/// The brighter line at the top of the fill, which is what makes the level
/// readable when the green is over the dark left wall.
private struct RoomFillEdgeShape: Shape {
    var progress: Double

    var animatableData: Double {
        get { progress }
        set { progress = newValue }
    }

    func path(in rect: CGRect) -> Path {
        let clamped = min(max(progress, 0), 1)
        let y = rect.maxY - rect.height * CGFloat(clamped)
        var path = Path()
        path.move(to: CGPoint(x: rect.minX, y: y))
        path.addLine(to: CGPoint(x: rect.maxX, y: y))
        return path
    }
}

// MARK: - The static room

private enum RoomPalette {
    /// The warm paper of the right wall, so the room is an object on the white
    /// ground rather than a line drawing floating on it.
    static let rightWall = Color(hex: 0xF6F3ED)
    static let floor = Color(hex: 0xFCFAF6)
    static let plinth = Color(hex: 0x2A251F)
    static let vinyl = Color(hex: 0x17140F)
}

/// The wall fills, before the line art and the moving fill.
private struct RoomBaseLayer: View {
    var body: some View {
        ZStack {
            LeftWallShape().fill(DenPodTheme.ink)
            RightWallShape().fill(RoomPalette.rightWall)
            FloorShape().fill(RoomPalette.floor)
        }
    }
}

/// The ink and hairlines: the open roof, the corner seam, the doorway's frame,
/// the record shelf and console, and the turntable. None of this moves.
private struct RoomLineLayer: View {
    var body: some View {
        Canvas { context, size in
            let geometry = RoomGeometry(rect: CGRect(origin: .zero, size: size))
            drawShell(in: &context, geometry: geometry)
            drawLeftWall(in: &context, geometry: geometry)
            drawRightWall(in: &context, geometry: geometry)
            drawTurntable(in: &context, geometry: geometry)
        }
    }

    private func drawShell(in context: inout GraphicsContext,
                           geometry: RoomGeometry) {
        context.stroke(geometry.silhouette,
                       with: .color(DenPodTheme.ink),
                       style: StrokeStyle(lineWidth: 1.2, lineJoin: .miter))

        var seam = Path()
        seam.move(to: geometry.point(50, 12))
        seam.addLine(to: geometry.point(50, 56))
        context.stroke(seam,
                       with: .color(DenPodTheme.hairline.opacity(0.65)),
                       lineWidth: 0.7)

        var floorBack = Path()
        floorBack.move(to: geometry.point(6, 78))
        floorBack.addLine(to: geometry.point(50, 56))
        floorBack.addLine(to: geometry.point(94, 78))
        context.stroke(floorBack,
                       with: .color(DenPodTheme.ink.opacity(0.28)),
                       lineWidth: 0.8)
    }

    private func drawLeftWall(in context: inout GraphicsContext,
                              geometry: RoomGeometry) {
        let wall = geometry.wallTransform(.left)

        // The small framed print the logo keeps beside the doorway. It is
        // built in wall-local coordinates; `geometry.rect` would apply the
        // screen scale and then the wall shear a second time.
        let frame = Path(CGRect(x: 33, y: 18, width: 6, height: 8)).applying(wall)
        context.fill(frame, with: .color(DenPodTheme.roomCutout.opacity(0.06)))
        context.stroke(frame,
                       with: .color(DenPodTheme.roomCutout.opacity(0.55)),
                       lineWidth: 0.7)

        var ledge = Path()
        ledge.move(to: CGPoint(x: 31, y: 28))
        ledge.addLine(to: CGPoint(x: 41, y: 28))
        context.stroke(ledge.applying(wall),
                       with: .color(DenPodTheme.roomCutout.opacity(0.30)),
                       lineWidth: 0.6)
    }

    private func drawRightWall(in context: inout GraphicsContext,
                               geometry: RoomGeometry) {
        let wall = geometry.wallTransform(.right)

        // The shelf, with four records standing on it.
        var shelf = Path()
        shelf.move(to: CGPoint(x: 6, y: 14))
        shelf.addLine(to: CGPoint(x: 38, y: 14))
        context.stroke(shelf.applying(wall),
                       with: .color(DenPodTheme.ink.opacity(0.80)),
                       lineWidth: 0.8)

        let spines: [CGFloat] = [8, 13, 18, 23]
        for (index, x) in spines.enumerated() {
            let spine = Path(CGRect(x: x, y: 5, width: 3.6, height: 9))
                .applying(wall)
            let color = index == 1
                ? DenPodTheme.muted.opacity(0.55)
                : DenPodTheme.ink.opacity(0.85)
            context.fill(spine, with: .color(color))
        }

        // The console below: two cabinets, a divider and two handles.
        let cabinet = Path(CGRect(x: 8, y: 22, width: 28, height: 14))
            .applying(wall)
        context.stroke(cabinet,
                       with: .color(DenPodTheme.ink.opacity(0.75)),
                       lineWidth: 0.8)

        var divider = Path()
        divider.move(to: CGPoint(x: 22, y: 22))
        divider.addLine(to: CGPoint(x: 22, y: 36))
        context.stroke(divider.applying(wall),
                       with: .color(DenPodTheme.ink.opacity(0.60)),
                       lineWidth: 0.6)

        for x in [CGFloat(12), CGFloat(26)] {
            var handle = Path()
            handle.move(to: CGPoint(x: x, y: 29))
            handle.addLine(to: CGPoint(x: x + 3, y: 29))
            context.stroke(handle.applying(wall),
                           with: .color(DenPodTheme.ink.opacity(0.55)),
                           lineWidth: 0.6)
        }
    }

    private func drawTurntable(in context: inout GraphicsContext,
                               geometry: RoomGeometry) {
        // The plinth's top face, in the floor's isometric axes.
        var plinth = Path()
        plinth.move(to: geometry.point(51, 70.5))
        plinth.addLine(to: geometry.point(69, 79.5))
        plinth.addLine(to: geometry.point(57, 85.5))
        plinth.addLine(to: geometry.point(39, 76.5))
        plinth.closeSubpath()

        // Two units of front edge give it thickness.
        var side = Path()
        side.move(to: geometry.point(69, 79.5))
        side.addLine(to: geometry.point(57, 85.5))
        side.addLine(to: geometry.point(57, 87.5))
        side.addLine(to: geometry.point(69, 81.5))
        side.closeSubpath()
        context.fill(side, with: .color(DenPodTheme.ink.opacity(0.85)))

        context.fill(plinth, with: .color(RoomPalette.plinth))
        context.stroke(plinth,
                       with: .color(DenPodTheme.hairline.opacity(0.55)),
                       lineWidth: 0.7)

        // The record, its grooves and the spindle.
        let record = Path(ellipseIn: geometry.rect(43, 72, 22, 11))
        context.fill(record, with: .color(RoomPalette.vinyl))
        context.stroke(record,
                       with: .color(DenPodTheme.muted.opacity(0.55)),
                       lineWidth: 0.6)

        let grooves: [(CGFloat, CGFloat)] = [(17, 8.5), (12, 6), (8, 4)]
        for (width, height) in grooves {
            let groove = Path(ellipseIn: geometry.rect(54 - width / 2,
                                                       77.5 - height / 2,
                                                       width, height))
            context.stroke(groove,
                           with: .color(DenPodTheme.muted.opacity(0.35)),
                           lineWidth: 0.45)
        }

        // The tonearm, its pivot and its counterweight.
        var arm = Path()
        arm.move(to: geometry.point(65, 70))
        arm.addLine(to: geometry.point(59, 76))
        context.stroke(arm,
                       with: .color(DenPodTheme.ink),
                       style: StrokeStyle(lineWidth: 1.2, lineCap: .round))

        var weight = Path()
        weight.move(to: geometry.point(65, 70))
        weight.addLine(to: geometry.point(68, 68.5))
        context.stroke(weight,
                       with: .color(DenPodTheme.ink),
                       style: StrokeStyle(lineWidth: 1.4, lineCap: .round))

        let pivot = Path(ellipseIn: geometry.rect(63.4, 68.4, 3.2, 3.2))
        context.fill(pivot, with: .color(DenPodTheme.ink))
        context.stroke(pivot,
                       with: .color(DenPodTheme.hairline.opacity(0.70)),
                       lineWidth: 0.5)

        // A small speed button on the plinth's near side.
        let button = Path(ellipseIn: geometry.rect(44.5, 80.5, 2.4, 1.4))
        context.fill(button, with: .color(DenPodTheme.muted.opacity(0.70)))
    }
}

// MARK: - The moving parts

/// The state-coloured parts of the room: the doorway, the record label, and,
/// when a sync is running, the bubbles. The walls and the line art are drawn
/// by the static layers underneath, so the pulse and the bubbles never move
/// the room itself.
private struct RoomStateLayer: View {
    let state: VinylRoomState
    let accent: DenPodAccent

    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    var body: some View {
        TimelineView(.animation(
            minimumInterval: state.isSyncing ? (1.0 / 30.0) : (1.0 / 15.0),
            paused: !state.hasContinuousAnimation || reduceMotion)) { timeline in
            Canvas { context, size in
                let geometry = RoomGeometry(rect: CGRect(origin: .zero, size: size))
                let time = timeline.date.timeIntervalSinceReferenceDate
                let pulse = state.isPulsing
                    ? 0.5 + 0.5 * cos(2 * .pi * time / 4)
                    : 1

                drawDoorway(in: &context, geometry: geometry, pulse: pulse)
                drawRecordLabel(in: &context, geometry: geometry, pulse: pulse)

                if state.isSyncing {
                    drawBubbles(in: &context, geometry: geometry, time: time)
                }
            }
        }
    }

    private var tint: Color {
        switch state {
        case .idle:
            return DenPodTheme.roomCutout
        case .connected:
            return accent.color
        case .empty:
            return DenPodTheme.roomEmpty
        case .error:
            return DenPodTheme.roomError
        case .syncing, .charging:
            return DenPodTheme.roomSync
        }
    }

    private var labelTint: Color {
        switch state {
        case .idle:
            return DenPodTheme.muted
        case .connected:
            return accent.color
        case .empty:
            return DenPodTheme.roomEmpty
        case .error:
            return DenPodTheme.roomError
        case .syncing, .charging:
            return DenPodTheme.roomSync
        }
    }

    /// A pulsing state fades its tint toward the white doorway and label
    /// underneath, which is §5.3's red-to-white-to-red and blue-to-white-to-blue
    /// cycle. The other states are steady.
    private func tintOpacity(pulse: Double) -> Double {
        state.isPulsing ? 0.18 + 0.82 * pulse : 1
    }

    private func drawDoorway(in context: inout GraphicsContext,
                             geometry: RoomGeometry,
                             pulse: Double) {
        let doorway = geometry.doorway
        context.fill(doorway, with: .color(DenPodTheme.roomCutout))
        context.fill(doorway,
                     with: .color(tint.opacity(tintOpacity(pulse: pulse))))
        context.stroke(doorway,
                       with: .color(DenPodTheme.ink.opacity(0.22)),
                       lineWidth: 0.6)
    }

    private func drawRecordLabel(in context: inout GraphicsContext,
                                 geometry: RoomGeometry,
                                 pulse: Double) {
        let label = Path(ellipseIn: geometry.rect(51, 76, 6, 3))
        context.fill(label, with: .color(DenPodTheme.roomCutout))
        context.fill(label,
                     with: .color(labelTint.opacity(tintOpacity(pulse: pulse))))
        context.stroke(label,
                       with: .color(DenPodTheme.ink.opacity(0.35)),
                       lineWidth: 0.4)

        let spindle = Path(ellipseIn: geometry.rect(53.4, 77.2, 1.2, 0.6))
        context.fill(spindle, with: .color(DenPodTheme.ink.opacity(0.70)))
    }

    /// Five bubbles, each on its own cycle, rising from the floor through the
    /// open roof. They fade as they leave, so the space above the room stays
    /// still even while a bubble is passing through it.
    private func drawBubbles(in context: inout GraphicsContext,
                             geometry: RoomGeometry,
                             time: Double) {
        for index in 0..<5 {
            let seed = Double(index) * 0.37
            let cycle = 2.3 + Double(index % 3) * 0.4
            var phase = (time / cycle + seed).truncatingRemainder(dividingBy: 1)
            if phase < 0 { phase += 1 }

            let t = CGFloat(phase)
            let y = 72 - 68 * t
            let sway = CGFloat(sin(phase * 2 * .pi + seed * 3)) * 4
            let x = 50 + CGFloat(index - 2) * 2.2 + sway
            let radius = 1.8 + CGFloat((index * 5) % 3) * 0.5
            // Fade in at the floor and out at the roof, so a new bubble does
            // not pop into existence where the turntable is.
            let opacity = 0.10 + 0.62 * sin(Double(t) * .pi)

            let bubble = Path(ellipseIn: geometry.rect(x - radius,
                                                       y - radius,
                                                       radius * 2,
                                                       radius * 2))
            context.fill(bubble,
                         with: .color(DenPodTheme.roomSync.opacity(0.10)))
            context.stroke(bubble,
                           with: .color(DenPodTheme.roomSync.opacity(opacity)),
                           lineWidth: 0.75)

            let highlight = Path(ellipseIn: geometry.rect(x - radius * 0.35,
                                                          y - radius * 0.55,
                                                          radius * 0.45,
                                                          radius * 0.45))
            context.fill(highlight,
                         with: .color(DenPodTheme.roomSync.opacity(opacity * 0.65)))
        }
    }
}
