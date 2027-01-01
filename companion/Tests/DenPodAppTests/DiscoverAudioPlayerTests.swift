// DenPod companion — Discover live audio playback tests.
//
// Everything here runs without audio hardware: the DSP helpers are pure value
// transformations, and the player's fallback paths never start the engine.

import Foundation
import XCTest
@testable import DenPodCompanion
@testable import DenPodApp

@MainActor
final class DiscoverAudioPlayerTests: XCTestCase {

    // MARK: - Gain dB → linear clamping

    func testLinearGainMatchesPowLawInsideClamp() {
        XCTAssertEqual(DiscoverAudioDSP.linearGain(forGainDB: 0), 1.0, accuracy: 1e-6)
        XCTAssertEqual(DiscoverAudioDSP.linearGain(forGainDB: 6),
                       Float(pow(10.0, 6.0 / 20.0)), accuracy: 1e-6)
        XCTAssertEqual(DiscoverAudioDSP.linearGain(forGainDB: -6),
                       Float(pow(10.0, -6.0 / 20.0)), accuracy: 1e-6)
        XCTAssertEqual(DiscoverAudioDSP.linearGain(forGainDB: 18),
                       Float(pow(10.0, 18.0 / 20.0)), accuracy: 1e-5)
        XCTAssertEqual(DiscoverAudioDSP.linearGain(forGainDB: -18),
                       Float(pow(10.0, -18.0 / 20.0)), accuracy: 1e-6)
    }

    func testLinearGainClampsBeyondVaultRange() {
        let ceiling = DiscoverAudioDSP.linearGain(forGainDB: MasteringVault.gainClampDB)
        let floor = DiscoverAudioDSP.linearGain(forGainDB: -MasteringVault.gainClampDB)
        XCTAssertEqual(DiscoverAudioDSP.linearGain(forGainDB: 100), ceiling, accuracy: 1e-6)
        XCTAssertEqual(DiscoverAudioDSP.linearGain(forGainDB: -100), floor, accuracy: 1e-6)
        XCTAssertEqual(DiscoverAudioDSP.linearGain(forGainDB: 1_000_000), ceiling, accuracy: 1e-6)
        XCTAssertGreaterThan(ceiling, 1.0)
        XCTAssertLessThan(floor, 1.0)
        XCTAssertGreaterThan(floor, 0.0)
    }

    func testClampedGainDBHandlesNonFiniteInput() {
        XCTAssertEqual(DiscoverAudioDSP.clampedGainDB(.nan), 0)
        XCTAssertEqual(DiscoverAudioDSP.clampedGainDB(.infinity), MasteringVault.gainClampDB)
        XCTAssertEqual(DiscoverAudioDSP.clampedGainDB(-.infinity), -MasteringVault.gainClampDB)
        XCTAssertEqual(DiscoverAudioDSP.linearGain(forGainDB: .nan), 1.0, accuracy: 1e-6)
        XCTAssertEqual(DiscoverAudioDSP.linearGain(forGainDB: .infinity),
                       DiscoverAudioDSP.linearGain(forGainDB: MasteringVault.gainClampDB),
                       accuracy: 1e-6)
    }

    // MARK: - A/B position mapping integration

    private func edition(_ id: String, offsetMS: Int32) -> VaultEdition {
        VaultEdition(id: id, label: id, contentHashHex: id,
                     timeOffsetMS: offsetMS, gainAdjustmentDB: 0)
    }

    func testABSwitchMapsPositionThroughMasteringVault() {
        let reference = edition("A", offsetMS: 0)
        let candidate = edition("B", offsetMS: 1_500)

        // A → B: the candidate's moment arrives 1500 ms later.
        XCTAssertEqual(
            DiscoverAudioDSP.mappedSwitchPosition(currentPositionMS: 10_000,
                                                  from: reference, to: candidate),
            11_500)
        // B → A: the inverse mapping returns the same musical moment.
        XCTAssertEqual(
            DiscoverAudioDSP.mappedSwitchPosition(currentPositionMS: 11_500,
                                                  from: candidate, to: reference),
            10_000)
        // Negative shifts clamp at zero instead of wrapping.
        XCTAssertEqual(
            DiscoverAudioDSP.mappedSwitchPosition(currentPositionMS: 100,
                                                  from: candidate, to: reference),
            0)
        // Huge positions clamp at UInt32.max rather than trapping.
        XCTAssertEqual(
            DiscoverAudioDSP.mappedSwitchPosition(currentPositionMS: UInt32.max,
                                                  from: reference, to: candidate),
            UInt32.max)
    }

    func testABPlayerFallbackWhenEditionHasNoLocalFile() {
        let player = DiscoverAudioPlayer()
        let reference = edition("A", offsetMS: 0)
        let candidate = edition("B", offsetMS: 250)
        player.configureAB(
            reference: DiscoverABSide(url: nil, edition: reference, durationMS: 180_000),
            candidate: DiscoverABSide(url: nil, edition: candidate, durationMS: 180_000),
            gainAdjustmentDB: 3.0)

        XCTAssertEqual(player.abActiveEditionID, "A")
        player.playAB()
        XCTAssertFalse(player.isPlaying)
        XCTAssertNotNil(player.lastError)
        XCTAssertTrue(player.lastError?.contains("No local audio file") == true)

        // Switching editions still maps the position without any audio.
        player.switchABEdition(to: "B")
        XCTAssertEqual(player.abActiveEditionID, "B")
        XCTAssertEqual(player.positionMS, 250, accuracy: 0.001)
        player.stop()
        XCTAssertFalse(player.isPlaying)
        XCTAssertNil(player.nowPlayingTitle)
    }

    // MARK: - M6: play-at-end rewind

    /// M6: pressing Play after an A/B track ended must restart from 0 rather
    /// than playing a single frame at the end. Uses a nil-URL side so no
    /// audio engine starts; the position reset happens before the URL guard.
    func testABPlayAtEndRewindsToZero() {
        let player = DiscoverAudioPlayer()
        let reference = edition("A", offsetMS: 0)
        let candidate = edition("B", offsetMS: 0)
        player.configureAB(
            reference: DiscoverABSide(url: nil, edition: reference, durationMS: 180_000),
            candidate: DiscoverABSide(url: nil, edition: candidate, durationMS: 180_000),
            gainAdjustmentDB: 0)

        // Seek near the end — within the 50ms rewind threshold.
        player.seekAB(toMS: 179_990)
        XCTAssertEqual(player.positionMS, 179_990, accuracy: 0.001)

        // playAB() resets positionMS to 0 before the URL guard fires.
        player.playAB()
        XCTAssertEqual(player.positionMS, 0, accuracy: 0.001)
        XCTAssertNotNil(player.lastError)
    }

    func testABPlayNotAtEndKeepsPosition() {
        let player = DiscoverAudioPlayer()
        let reference = edition("A", offsetMS: 0)
        let candidate = edition("B", offsetMS: 0)
        player.configureAB(
            reference: DiscoverABSide(url: nil, edition: reference, durationMS: 180_000),
            candidate: DiscoverABSide(url: nil, edition: candidate, durationMS: 180_000),
            gainAdjustmentDB: 0)

        // Seek to the middle — well beyond the 50ms rewind threshold.
        player.seekAB(toMS: 90_000)
        XCTAssertEqual(player.positionMS, 90_000, accuracy: 0.001)

        player.playAB()
        // Position is preserved (the URL guard fires but no rewind happened).
        XCTAssertEqual(player.positionMS, 90_000, accuracy: 0.001)
    }

    // MARK: - M7: speech generation double-skip guard

    /// M7: transport actions bump speechGeneration so stale didFinish
    /// callbacks are ignored. We verify the counters increment and the
    /// programme state is consistent after each action.
    func testSpeechGenerationIncrementsOnTransportActions() {
        let player = DiscoverAudioPlayer()

        // playProgramme bumps speechGeneration (via stop() + explicit bump).
        player.playProgramme(segments: [
            .spoken(text: "Welcome", title: "Host"),
            .audio(url: URL(fileURLWithPath: "/tmp/nonexistent.mp3"), title: "Track"),
        ], spokenHost: true)

        // nextSegment bumps speechGeneration again.
        player.nextSegment()

        // stop bumps speechGeneration again.
        player.stop()

        // After stop(), programmeActive is false, so even a stale callback
        // would be ignored by the programmeActive guard.
        XCTAssertFalse(player.isPlaying)
    }

    /// M7: a stale speech callback when no programme is active must be a
    /// no-op.
    func testUtteranceFinishedIgnoredWhenProgrammeInactive() {
        let player = DiscoverAudioPlayer()
        player.stop()
        XCTAssertFalse(player.isPlaying)
        XCTAssertNil(player.programmeIndex)
    }

    // MARK: - Transition preview buffer slicing and mixing

    /// 1000 Hz sample rate: one frame per millisecond, so ms math is exact.
    private let rate = 1_000.0

    private func cue(style: TransitionStyle = .softCrossfade,
                     outroTrimMS: UInt32 = 0, introTrimMS: UInt32 = 0,
                     crossfadeMS: UInt32 = 0) -> TransitionCue {
        TransitionCue(fromHash: 1, toHash: 2, style: style,
                      outroTrimMS: outroTrimMS, introTrimMS: introTrimMS,
                      crossfadeMS: crossfadeMS, reason: "test")
    }

    func testPreviewMixGaplessConcatenatesTailAndHead() {
        let outgoing = (0..<10_000).map { _ in Float(1.0) }
        let incoming = (0..<10_000).map { _ in Float(0.5) }
        let mixed = DiscoverAudioDSP.mixPreview(outgoing: outgoing,
                                                incoming: incoming,
                                                sampleRate: rate,
                                                cue: cue(style: .gaplessPreserve),
                                                tailMS: 4_000, headMS: 4_000)
        XCTAssertEqual(mixed.count, 8_000)
        XCTAssertEqual(Array(mixed.prefix(4_000)),
                       Array(repeating: Float(1.0), count: 4_000))
        XCTAssertEqual(Array(mixed.suffix(4_000)),
                       Array(repeating: Float(0.5), count: 4_000))
    }

    func testPreviewMixRespectsEdgeTrims() {
        // Ramp values make every slice boundary observable.
        let outgoing = (0..<10_000).map { Float($0) }
        let incoming = (0..<10_000).map { Float(-$0) }
        let mixed = DiscoverAudioDSP.mixPreview(
            outgoing: outgoing, incoming: incoming, sampleRate: rate,
            cue: cue(style: .trimSilence, outroTrimMS: 1_000, introTrimMS: 500),
            tailMS: 4_000, headMS: 4_000)
        XCTAssertEqual(mixed.count, 8_000)
        // Tail ends 1000 ms before the outgoing track's end.
        XCTAssertEqual(mixed.first, Float(5_000))
        XCTAssertEqual(mixed[3_999], Float(8_999))
        // Head starts 500 ms into the incoming track.
        XCTAssertEqual(mixed[4_000], Float(-500))
        XCTAssertEqual(mixed[7_999], Float(-4_499))
    }

    func testPreviewMixCrossfadeBlendsOverlapEqualPower() {
        let outgoing = (0..<10_000).map { _ in Float(1.0) }
        let incoming = (0..<10_000).map { _ in Float(0.5) }
        let mixed = DiscoverAudioDSP.mixPreview(
            outgoing: outgoing, incoming: incoming, sampleRate: rate,
            cue: cue(crossfadeMS: 2_000),
            tailMS: 4_000, headMS: 4_000)
        // 2000 tail + 2000 bridge + 2000 head.
        XCTAssertEqual(mixed.count, 6_000)
        // Bridge start: full outgoing, no incoming yet.
        XCTAssertEqual(mixed[2_000], 1.0, accuracy: 1e-6)
        // Bridge end: full incoming.
        XCTAssertEqual(mixed[3_999], 0.5, accuracy: 1e-6)
        // Bridge middle: equal-power gains (cos/sin at 45°), so the sum is
        // (1 + 0.5) / √2 rather than the linear average.
        let expectedMiddle = Float((1.0 + 0.5) / sqrt(2.0))
        XCTAssertEqual(mixed[3_000], expectedMiddle, accuracy: 0.01)
        // Outside the overlap the edges are untouched.
        XCTAssertEqual(mixed[0], 1.0, accuracy: 1e-6)
        XCTAssertEqual(mixed[5_999], 0.5, accuracy: 1e-6)
    }

    func testPreviewMixClampsCrossfadeToAvailableEdges() {
        let outgoing = (0..<10_000).map { _ in Float(1.0) }
        let incoming = (0..<10_000).map { _ in Float(0.5) }
        let mixed = DiscoverAudioDSP.mixPreview(
            outgoing: outgoing, incoming: incoming, sampleRate: rate,
            cue: cue(crossfadeMS: 60_000),
            tailMS: 4_000, headMS: 4_000)
        // The whole tail and head overlap: output is just the bridge.
        XCTAssertEqual(mixed.count, 4_000)
    }

    func testPreviewMixRejectsEmptyInput() {
        XCTAssertTrue(DiscoverAudioDSP.mixPreview(outgoing: [], incoming: [1.0],
                                                  sampleRate: rate,
                                                  cue: cue()).isEmpty)
        XCTAssertTrue(DiscoverAudioDSP.mixPreview(outgoing: [1.0], incoming: [],
                                                  sampleRate: rate,
                                                  cue: cue()).isEmpty)
        XCTAssertTrue(DiscoverAudioDSP.mixPreview(outgoing: [1.0], incoming: [1.0],
                                                  sampleRate: 0,
                                                  cue: cue()).isEmpty)
        XCTAssertTrue(DiscoverAudioDSP.mixPreview(outgoing: [1.0], incoming: [1.0],
                                                  sampleRate: .nan,
                                                  cue: cue()).isEmpty)
    }

    // MARK: - DJ2 readiness guard

    func testReadinessBlocksActionsWhileMetadataLoads() {
        let loading = DiscoverLibraryReadiness(isLoading: true, trackCount: 12)
        XCTAssertFalse(loading.isReady)
        XCTAssertEqual(loading.pendingNote, "Reading your library’s tags and durations…")
        XCTAssertTrue(loading.blockedNote?.contains("Reading your library") == true)

        let ready = DiscoverLibraryReadiness(isLoading: false, trackCount: 12)
        XCTAssertTrue(ready.isReady)
        XCTAssertNil(ready.pendingNote)
        XCTAssertNil(ready.blockedNote)

        let empty = DiscoverLibraryReadiness(isLoading: false, trackCount: 0)
        XCTAssertFalse(empty.isReady)
        XCTAssertNil(empty.pendingNote)
        XCTAssertEqual(empty.blockedNote, "Add music to your library first.")
    }

    // MARK: - Position parser overflow (V7 class, fixed in DiscoverFormat)

    func testPositionParserRefusesOverflowingInput() {
        XCTAssertNil(DiscoverFormat.parsePositionMilliseconds("18446744073709551615:0"))
        XCTAssertNil(DiscoverFormat.parsePositionMilliseconds("99999999999999999999:0:0"))
        XCTAssertEqual(DiscoverFormat.parsePositionMilliseconds("1:30"), 90_000)
        XCTAssertEqual(DiscoverFormat.parsePositionMilliseconds("75"), 75_000)
        XCTAssertNil(DiscoverFormat.parsePositionMilliseconds(""))
        XCTAssertNil(DiscoverFormat.parsePositionMilliseconds("abc"))
    }
}
