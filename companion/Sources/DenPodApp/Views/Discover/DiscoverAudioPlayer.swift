// DenPod companion — Discover live audio playback.
//
// One small AVAudioEngine shared by the Discover rooms: the Mastering Vault's
// loudness-matched A/B audition, the Intelligent Transitions join preview and
// the DenPod Radio live player. Nothing plays until a person presses a button
// (§7.4); every view stops its player on disappear so audio never leaks.
// Graph: playerNode → AVAudioUnitEQ (flat bands, `globalGain` gain stage) →
// mixer, rewired to each file's float32 format so channels are never dropped.

import AVFoundation
import Foundation
import DenPodCompanion

/// Owns the non-Sendable AVAudioEngine graph so `DiscoverAudioPlayer` (which is
/// `@MainActor`) never touches non-Sendable properties from its own nonisolated
/// `deinit` on Swift 6.2 (`macos-26` CI runner).
private final class DiscoverAudioGraphBox: @unchecked Sendable {
    let engine = AVAudioEngine()
    let playerNode = AVAudioPlayerNode()
    let gainStage = AVAudioUnitEQ(numberOfBands: 1)

    init() {
        engine.attach(playerNode)
        engine.attach(gainStage)
    }

    deinit {
        playerNode.stop()
        engine.stop()
    }
}

@MainActor @Observable
final class DiscoverAudioPlayer {
    // MARK: Observable state

    private(set) var isPlaying = false
    private(set) var isPaused = false
    private(set) var positionMS: Double = 0
    private(set) var durationMS: Double = 0
    private(set) var nowPlayingTitle: String?
    private(set) var activeGainDB: Double = 0
    private(set) var abActiveEditionID: String?
    private(set) var programmeIndex: Int?
    private(set) var programmeSegmentCount = 0
    private(set) var lastError: String?

    // MARK: Engine

    private let audioGraph = DiscoverAudioGraphBox()
    private var engine: AVAudioEngine { audioGraph.engine }
    private var playerNode: AVAudioPlayerNode { audioGraph.playerNode }
    private var gainStage: AVAudioUnitEQ { audioGraph.gainStage }
    private let synthesizer = AVSpeechSynthesizer()
    private var speechDelegate: DiscoverSpeechDelegate?
    private var positionTask: Task<Void, Never>?
    private var generation = 0
    /// M7: bumped whenever speech is interrupted so a stale
    /// `didFinish` callback from a cancelled utterance cannot advance the
    /// programme twice (the Radio Next double-skip).
    private var speechGeneration = 0
    /// The `speechGeneration` captured when the current utterance started.
    private var activeSpeechGeneration = 0
    private var connectedFormat: AVAudioFormat?
    private var currentSampleRate = 44_100.0
    private var currentStartMS = 0.0

    private var abReference: DiscoverABSide?
    private var abCandidate: DiscoverABSide?
    private var abGainDB = 0.0

    private var segments: [DiscoverAudioSegment] = []
    private var segmentCursor = 0
    private var spokenHost = true
    private var programmeActive = false

    private enum ResumeTarget {
        case file(url: URL, title: String)
        case abSide
        case programmeSegment(index: Int)
    }
    private var resumeTarget: ResumeTarget?

    init() {
        let delegate = DiscoverSpeechDelegate()
        delegate.onFinish = { [weak self] in
            Task { @MainActor in self?.handleUtteranceFinished() }
        }
        synthesizer.delegate = delegate
        speechDelegate = delegate
    }

    // MARK: Transport core

    /// Wire playerNode → gain stage → mixer at `format`. Runs only when the
    /// format changed, so same-file seeks never restart the engine.
    private func rewire(to format: AVAudioFormat) {
        guard connectedFormat != format else { return }
        engine.stop()
        engine.disconnectNodeOutput(playerNode)
        engine.disconnectNodeInput(gainStage)
        engine.disconnectNodeOutput(gainStage)
        engine.connect(playerNode, to: gainStage, format: format)
        engine.connect(gainStage, to: engine.mainMixerNode, format: nil)
        connectedFormat = format
    }

    /// Start `url` at `startMS` with `gainDB` through the flat EQ stage
    /// (`globalGain` is dB, so the `pow(10, dB/20)` law the tests assert is
    /// exactly what the node applies).
    private func start(url: URL, startMS: Double, gainDB: Double,
                       title: String) {
        do {
            let file = try AVAudioFile(forReading: url,
                                       commonFormat: .pcmFormatFloat32,
                                       interleaved: false)
            let format = file.processingFormat
            let sampleRate = format.sampleRate
            let totalFrames = file.length
            guard totalFrames > 0, sampleRate > 0 else {
                throw CocoaError(.fileReadCorruptFile)
            }
            rewire(to: format)
            let startFrame = min(max(0, Int64((max(0, startMS) * sampleRate / 1000.0).rounded())),
                                 totalFrames - 1)
            playerNode.stop()
            generation += 1
            let myGeneration = generation
            currentSampleRate = sampleRate
            currentStartMS = Double(startFrame) / sampleRate * 1000.0
            durationMS = Double(totalFrames) / sampleRate * 1000.0
            positionMS = currentStartMS
            nowPlayingTitle = title
            activeGainDB = DiscoverAudioDSP.clampedGainDB(gainDB)
            gainStage.globalGain = Float(activeGainDB)
            resumeTarget = .file(url: url, title: title)
            playerNode.scheduleSegment(file, startingFrame: startFrame,
                                       frameCount: AVAudioFrameCount(totalFrames - startFrame),
                                       at: nil,
                                       completionCallbackType: .dataPlayedBack) { [weak self] _ in
                Task { @MainActor in
                    self?.handlePlaybackCompleted(generation: myGeneration)
                }
            }
            if !engine.isRunning { try engine.start() }
            playerNode.play()
            isPlaying = true
            isPaused = false
            lastError = nil
            startPositionUpdates()
        } catch {
            isPlaying = false
            lastError = "Couldn’t play the audio file: \(error.localizedDescription)"
        }
    }

    private func handlePlaybackCompleted(generation: Int) {
        guard generation == self.generation, isPlaying else { return }
        if programmeActive {
            advanceProgramme()
        } else {
            playerNode.stop()
            stopPositionUpdates()
            isPlaying = false
            isPaused = false
            positionMS = durationMS
        }
    }

    private func startPositionUpdates() {
        stopPositionUpdates()
        positionTask = Task { @MainActor [weak self] in
            while !Task.isCancelled {
                do { try await Task.sleep(for: .milliseconds(200)) } catch { break }
                guard !Task.isCancelled else { break }
                self?.refreshPosition()
            }
        }
    }

    private func stopPositionUpdates() {
        positionTask?.cancel()
        positionTask = nil
    }

    /// Sample-accurate position from the player timeline, not the wall clock.
    private func refreshPosition() {
        guard isPlaying, !isPaused, currentSampleRate > 0,
              let nodeTime = playerNode.lastRenderTime,
              let playerTime = playerNode.playerTime(forNodeTime: nodeTime) else { return }
        let elapsedMS = max(0, Double(playerTime.sampleTime) / currentSampleRate * 1000.0)
        positionMS = min(durationMS, currentStartMS + elapsedMS)
    }

    func pause() {
        guard isPlaying else { return }
        if synthesizer.isSpeaking {
            synthesizer.pauseSpeaking(at: .immediate)
            isPlaying = false
            isPaused = true
            return
        }
        guard resumeTarget != nil else { stop(); return }
        refreshPosition()
        generation += 1
        playerNode.stop()
        stopPositionUpdates()
        isPlaying = false
        isPaused = true
    }

    func resume() {
        guard isPaused else { return }
        isPaused = false
        if synthesizer.isPaused {
            synthesizer.continueSpeaking()
            isPlaying = true
            return
        }
        switch resumeTarget {
        case .file(let url, let title):
            // M6: restart cleanly when resuming at the very end.
            if durationMS > 0 && positionMS >= durationMS - 50 {
                positionMS = 0
            }
            start(url: url, startMS: positionMS, gainDB: activeGainDB, title: title)
        case .abSide:
            playAB()
        case .programmeSegment(let index):
            guard segments.indices.contains(index),
                  case .audio(let url, let title) = segments[index] else { return }
            if durationMS > 0 && positionMS >= durationMS - 50 {
                positionMS = 0
            }
            start(url: url, startMS: positionMS, gainDB: 0, title: title)
            resumeTarget = .programmeSegment(index: index)
        case nil:
            break
        }
    }

    /// Full transport stop. Keeps the A/B configuration so Play resumes the
    /// same session; clears the programme walk.
    func stop() {
        generation += 1
        speechGeneration += 1
        playerNode.stop()
        stopPositionUpdates()
        programmeActive = false
        synthesizer.stopSpeaking(at: .immediate)
        isPlaying = false
        isPaused = false
        positionMS = 0
        nowPlayingTitle = nil
        programmeIndex = nil
        programmeSegmentCount = 0
        segments = []
        resumeTarget = nil
    }

    // MARK: Mastering Vault A/B

    func configureAB(reference: DiscoverABSide, candidate: DiscoverABSide,
                     gainAdjustmentDB: Double) {
        stop()
        abReference = reference
        abCandidate = candidate
        abGainDB = DiscoverAudioDSP.clampedGainDB(gainAdjustmentDB)
        abActiveEditionID = reference.edition.id
        positionMS = 0
        durationMS = Double(reference.durationMS)
        lastError = nil
    }

    private func abSide(for id: String) -> DiscoverABSide? {
        if abReference?.edition.id == id { return abReference }
        if abCandidate?.edition.id == id { return abCandidate }
        return nil
    }

    /// The candidate (B) carries the loudness-match gain; the reference is 0 dB.
    private func abGain(for id: String) -> Double {
        abCandidate?.edition.id == id ? abGainDB : 0
    }

    func playAB() {
        guard let id = abActiveEditionID, let side = abSide(for: id) else { return }
        // M6: pressing Play after the track ended restarts from the
        // beginning instead of playing a single frame at the end. This
        // happens before the URL guard so the position is always reset.
        let sideDuration = Double(side.durationMS)
        if sideDuration > 0 && positionMS >= sideDuration - 50 {
            positionMS = 0
        }
        guard let url = side.url else {
            lastError = "No local audio file on disk for “\(side.edition.label)”, so it can’t be played."
            return
        }
        start(url: url, startMS: positionMS, gainDB: abGain(for: id),
              title: side.edition.label)
        resumeTarget = .abSide
        durationMS = sideDuration
    }

    /// Switch editions mid-playback, keeping the same musical moment via
    /// `MasteringVault.mappedPositionMS`, scheduled at an exact file frame.
    func switchABEdition(to id: String) {
        guard let currentID = abActiveEditionID, currentID != id,
              let from = abSide(for: currentID), let to = abSide(for: id) else { return }
        let mapped = DiscoverAudioDSP.mappedSwitchPosition(
            currentPositionMS: UInt32(max(0, positionMS.rounded())),
            from: from.edition, to: to.edition)
        let clamped = min(mapped, to.durationMS)
        abActiveEditionID = id
        positionMS = Double(clamped)
        durationMS = Double(to.durationMS)
        resumeTarget = .abSide
        guard isPlaying, let url = to.url else { return }
        start(url: url, startMS: Double(clamped), gainDB: abGain(for: id),
              title: to.edition.label)
        resumeTarget = .abSide
    }

    func seekAB(toMS: Double) {
        guard let id = abActiveEditionID, let side = abSide(for: id) else { return }
        let clamped = min(max(0, toMS), Double(side.durationMS))
        positionMS = clamped
        resumeTarget = .abSide
        guard isPlaying, let url = side.url else { return }
        start(url: url, startMS: clamped, gainDB: abGain(for: id),
              title: side.edition.label)
        resumeTarget = .abSide
    }

    // MARK: Transition join preview

    func playTransitionPreview(outgoingURL: URL, incomingURL: URL,
                               cue: TransitionCue,
                               fromTitle: String, toTitle: String) {
        stop()
        lastError = nil
        Task { @MainActor [weak self] in
            guard let self else { return }
            do {
                let mix = try await DiscoverPreviewRenderer.render(
                    outgoingURL: outgoingURL, incomingURL: incomingURL, cue: cue)
                guard !Task.isCancelled else { return }
                self.playPreviewMix(mix, title: "\(fromTitle) → \(toTitle)")
            } catch {
                self.lastError = "Couldn’t render the join preview: \(error.localizedDescription)"
            }
        }
    }

    private func playPreviewMix(_ mix: DiscoverPreviewMix, title: String) {
        let channels = mix.channels.count
        let frameCount = mix.channels.first?.count ?? 0
        guard channels > 0, frameCount > 0, mix.sampleRate > 0,
              let format = AVAudioFormat(standardFormatWithSampleRate: mix.sampleRate,
                                         channels: AVAudioChannelCount(channels)),
              let buffer = AVAudioPCMBuffer(pcmFormat: format,
                                            frameCapacity: AVAudioFrameCount(frameCount)) else {
            lastError = "The join preview came back empty."
            return
        }
        buffer.frameLength = AVAudioFrameCount(frameCount)
        guard let data = buffer.floatChannelData else {
            lastError = "The join preview could not be prepared."
            return
        }
        for channel in 0..<channels {
            let samples = mix.channels[channel]
            for frame in 0..<min(frameCount, samples.count) {
                data[channel][frame] = samples[frame]
            }
        }
        rewire(to: format)
        playerNode.stop()
        generation += 1
        let myGeneration = generation
        currentSampleRate = mix.sampleRate
        currentStartMS = 0
        durationMS = Double(frameCount) / mix.sampleRate * 1000.0
        positionMS = 0
        nowPlayingTitle = title
        activeGainDB = 0
        gainStage.globalGain = 0
        resumeTarget = nil
        playerNode.scheduleBuffer(buffer, at: nil, options: .interrupts,
                                  completionCallbackType: .dataPlayedBack) { [weak self] _ in
            Task { @MainActor in
                self?.handlePlaybackCompleted(generation: myGeneration)
            }
        }
        do {
            if !engine.isRunning { try engine.start() }
            playerNode.play()
            isPlaying = true
            isPaused = false
            lastError = nil
            startPositionUpdates()
        } catch {
            isPlaying = false
            lastError = "Couldn’t start audio: \(error.localizedDescription)"
        }
    }

    // MARK: DenPod Radio programme

    func playProgramme(segments newSegments: [DiscoverAudioSegment],
                       spokenHost: Bool) {
        stop()
        speechGeneration += 1
        segments = newSegments
        self.spokenHost = spokenHost
        segmentCursor = 0
        programmeSegmentCount = newSegments.count
        programmeActive = !newSegments.isEmpty
        lastError = nil
        playCurrentSegment()
    }

    private func playCurrentSegment() {
        while programmeActive, segments.indices.contains(segmentCursor) {
            let segment = segments[segmentCursor]
            programmeIndex = segmentCursor
            switch segment {
            case .audio(let url, let title):
                start(url: url, startMS: 0, gainDB: 0, title: title)
                resumeTarget = .programmeSegment(index: segmentCursor)
                return
            case .spoken(let text, let title):
                let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
                guard spokenHost, !trimmed.isEmpty else {
                    segmentCursor += 1
                    continue
                }
                nowPlayingTitle = title
                isPlaying = true
                isPaused = false
                positionMS = 0
                durationMS = 0
                resumeTarget = nil
                activeSpeechGeneration = speechGeneration
                synthesizer.speak(AVSpeechUtterance(string: trimmed))
                return
            }
        }
        finishProgramme()
    }

    private func advanceProgramme() {
        guard programmeActive else { return }
        segmentCursor += 1
        playCurrentSegment()
    }

    func nextSegment() {
        guard programmeActive else { return }
        generation += 1
        speechGeneration += 1
        playerNode.stop()
        stopPositionUpdates()
        synthesizer.stopSpeaking(at: .immediate)
        isPlaying = false
        isPaused = false
        advanceProgramme()
    }

    private func finishProgramme() {
        programmeActive = false
        programmeIndex = nil
        isPlaying = false
        isPaused = false
        nowPlayingTitle = nil
        positionMS = 0
        stopPositionUpdates()
    }

    private func handleUtteranceFinished() {
        guard programmeActive, isPlaying, !isPaused else { return }
        // M7: ignore a stale didFinish from an utterance that was cancelled
        // by stop()/nextSegment()/playProgramme() — its generation no longer
        // matches, so advancing now would double-skip.
        guard activeSpeechGeneration == speechGeneration else { return }
        advanceProgramme()
    }
}
