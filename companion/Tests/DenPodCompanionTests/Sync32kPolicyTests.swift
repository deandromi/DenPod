// DenPod companion — §11.5's rate policy around 32 kHz.
//
// The firmware plays 32 kHz natively by running the codec at 48 kHz with an
// 8 MHz master clock. 44.1 and 48 kHz remain native; those three exact rates
// are the only native ones. Every other rate — below 32 kHz, above 48 kHz, or
// an unsupported rate in between such as 33, 37.8 or 40 kHz — normalises to
// 48 kHz.

import Foundation
import XCTest
@testable import DenPodCompanion

final class Sync32kPolicyTests: XCTestCase {

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func track(_ value: Int, format: AudioFormat = .flac,
                       rate: UInt32, depth: UInt16 = 16) -> Track {
        Track(contentHash: hash(value), path: "Music/track.flac", bytes: 1_000,
              format: format, sampleRate: rate, bitDepth: depth)
    }

    private func snapshot() -> DeviceSnapshot {
        DeviceSnapshot(entries: [], freeBytes: 10_000)
    }

    /// 32, 44.1 and 48 kHz play natively: a 16-bit file at any of them needs
    /// no transformation and is planned as an unchanged copy.
    func testNativeRatesCopyUnchanged() {
        for rate in [UInt32(32_000), 44_100, 48_000] {
            let t = track(1, rate: rate)
            XCTAssertEqual(t.transformation, .none, "\(rate) transformation")

            let plan = SyncPlanner.plan(library: [t], device: snapshot())
            XCTAssertEqual(plan.items.map(\.action), [.copy], "\(rate) plan")
            XCTAssertEqual(plan.items.first?.bytes, t.bytes, "\(rate) copy size")
            XCTAssertEqual(plan.items.first?.path, t.path, "\(rate) path")
        }
    }

    /// 32 kHz is native, but §11.6's 16-bit depth ceiling still applies: the
    /// rate stays 32 kHz and only the depth is reduced.
    func testThirtyTwoKilolhertzStillReducesDepthOnly() {
        let deep = track(1, rate: 32_000, depth: 24)
        XCTAssertEqual(deep.transformation, .reduce(rate: nil, depth: 16))
        let plan = SyncPlanner.plan(library: [deep], device: snapshot())
        XCTAssertEqual(plan.items.map(\.action),
                       [.reduce(rate: nil, depth: 16)])
    }

    /// The firmware has no clock mode for rates between the three native rates.
    /// A 33, 37.8 or 40 kHz source is not native and must normalise to 48 kHz
    /// in both the planner and every transcode target decision.
    func testUnsupportedInBandRatesAreNormalisedToFortyEight() {
        for rate in [UInt32(33_000), 37_800, 40_000] {
            let t = track(Int(rate), rate: rate)
            XCTAssertEqual(t.transformation,
                           .reduce(rate: 48_000, depth: nil),
                           "\(rate) transformation")

            let plan = SyncPlanner.plan(library: [t], device: snapshot())
            XCTAssertEqual(plan.items.map(\.action),
                           [.reduce(rate: 48_000, depth: nil)],
                           "\(rate) plan")

            let deep = track(Int(rate), rate: rate, depth: 24)
            XCTAssertEqual(deep.transformation,
                           .reduce(rate: 48_000, depth: 16),
                           "\(rate) depth + rate transformation")

            let source = TranscodeSource(
                file: URL(fileURLWithPath: "/unused"),
                format: .flac, sampleRate: rate, bitDepth: 16)
            let convertItem = PlanItem(action: .convert, sourceHash: t.contentHash,
                                       path: "Music/track.m4a", bytes: nil)
            XCTAssertEqual(
                TranscodePolicy.target(for: convertItem, from: source)?.sampleRate,
                48_000, "\(rate) convert target")

            let reduceItem = PlanItem(action: .reduce(rate: 48_000, depth: nil),
                                      sourceHash: t.contentHash,
                                      path: "Music/track.flac", bytes: nil)
            XCTAssertEqual(
                TranscodePolicy.target(for: reduceItem, from: source)?.sampleRate,
                48_000, "\(rate) reduce target")
        }
    }

    /// The supported-rate helper is an exact set, not a 32–48 kHz range.
    func testNativePlayableRateHelperAcceptsOnlyTheThreeFirmwareRates() {
        XCTAssertEqual(DeviceLimits.nativePlayableRates,
                       [32_000, 44_100, 48_000])
        for rate in [UInt32(32_000), 44_100, 48_000] {
            XCTAssertTrue(DeviceLimits.isNativePlayableRate(rate), "\(rate)")
        }
        for rate in [UInt32(0), 8_000, 16_000, 22_050, 31_999, 32_001,
                     33_000, 37_800, 40_000, 44_099, 44_101, 47_999,
                     48_001, 96_000, 192_000] {
            XCTAssertFalse(DeviceLimits.isNativePlayableRate(rate), "\(rate)")
        }
    }

    /// Rates below 32 kHz have no native path and continue to normalise up to
    /// 48 kHz, both in the planner and in the transcoder's target decision.
    func testRatesBelowThirtyTwoAreNormalisedToFortyEight() {
        for rate in [UInt32(22_050), 16_000] {
            let t = track(Int(rate), rate: rate)
            XCTAssertEqual(t.transformation,
                           .reduce(rate: 48_000, depth: nil), "\(rate) transform")

            let plan = SyncPlanner.plan(library: [t], device: snapshot())
            XCTAssertEqual(plan.items.map(\.action),
                           [.reduce(rate: 48_000, depth: nil)], "\(rate) plan")

            let source = TranscodeSource(
                file: URL(fileURLWithPath: "/unused"),
                format: .flac, sampleRate: rate, bitDepth: 16)
            let convertItem = PlanItem(action: .convert, sourceHash: t.contentHash,
                                       path: "Music/track.m4a", bytes: nil)
            XCTAssertEqual(
                TranscodePolicy.target(for: convertItem, from: source)?.sampleRate,
                48_000, "\(rate) convert target")

            let reduceItem = PlanItem(action: .reduce(rate: 48_000, depth: nil),
                                      sourceHash: t.contentHash,
                                      path: "Music/track.flac", bytes: nil)
            XCTAssertEqual(
                TranscodePolicy.target(for: reduceItem, from: source)?.sampleRate,
                48_000, "\(rate) reduce target")
        }
    }

    /// 32 kHz headers decoded into another container keep 32 kHz: upsampling
    /// would invent samples, and the device now plays the rate natively.
    func testThirtyTwoKilolhertzConversionTargetKeepsThirtyTwo() {
        let source = TranscodeSource(
            file: URL(fileURLWithPath: "/unused"),
            format: .vorbis, sampleRate: 32_000, bitDepth: 16)
        let convertItem = PlanItem(action: .convert, sourceHash: hash(1),
                                   path: "Music/track.m4a", bytes: nil)
        let target = TranscodePolicy.target(for: convertItem, from: source)
        XCTAssertEqual(target?.format, .aacLC)
        XCTAssertEqual(target?.sampleRate, 32_000)

        // A hand-built reduction never upsamples a native 32 kHz source.
        let flac = TranscodeSource(
            file: URL(fileURLWithPath: "/unused"),
            format: .flac, sampleRate: 32_000, bitDepth: 16)
        let reduceItem = PlanItem(action: .reduce(rate: 48_000, depth: nil),
                                  sourceHash: hash(1),
                                  path: "Music/track.flac", bytes: nil)
        XCTAssertEqual(
            TranscodePolicy.target(for: reduceItem, from: flac)?.sampleRate,
            32_000)
    }

    /// Above 48 kHz still reduces to 48 kHz, both as a plan line and as a
    /// transcode target.
    func testRatesAboveFortyEightStillReduceToFortyEight() {
        let t = track(1, rate: 96_000)
        XCTAssertEqual(t.transformation, .reduce(rate: 48_000, depth: nil))
        let plan = SyncPlanner.plan(library: [t], device: snapshot())
        XCTAssertEqual(plan.items.map(\.action),
                       [.reduce(rate: 48_000, depth: nil)])

        let source = TranscodeSource(
            file: URL(fileURLWithPath: "/unused"),
            format: .flac, sampleRate: 96_000, bitDepth: 16)
        let convertItem = PlanItem(action: .convert, sourceHash: hash(1),
                                   path: "Music/track.m4a", bytes: nil)
        XCTAssertEqual(
            TranscodePolicy.target(for: convertItem, from: source)?.sampleRate,
            48_000)
    }

    /// A 32 kHz copy line is not the transcoder's work: it answers `.absent`
    /// and the planner never asks it to rewrite the file.
    func testThirtyTwoKilolhertzCopyIsNotTranscodersWork() {
        let t = track(1, rate: 32_000)
        let plan = SyncPlanner.plan(library: [t], device: snapshot())
        guard let item = plan.items.first else {
            return XCTFail("the 32 kHz track must be planned")
        }
        XCTAssertEqual(item.action, .copy)

        let workspace = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-32k-\(UUID().uuidString)",
                                    isDirectory: true)
        let transcoder = SyncTranscoder(workspace: workspace)
        XCTAssertEqual(transcoder.preparation(for: item), .absent)
    }
}
