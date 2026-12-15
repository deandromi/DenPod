// DenPod companion — §7.7's conversion: the part that produces the artefact.
//
// `SyncPlanner` decides *that* a file must be rewritten (`PlanItem.action` is
// `.reduce` or `.convert`), and `SyncExecutor` writes a file and holds it to the
// hash it was handed. Neither can decode a sample: the plan names the work and the
// executor names the destination, but the bytes in between do not exist until
// something produces them. This is that something.
//
// Three rules from the design decide everything here:
//
//   * **§7.7 — conversion happens only for files the device cannot play**, and it
//     "stays lossless where it claims to be: ALAC to ALAC may be downsampled …
//     but it is never lossy." So a lossless source becomes a lossless target, and
//     a lossy source becomes AAC-LC.
//   * **§11.5, §11.6, §11.16 — the ceiling is 48 kHz and 16-bit**, and it is a
//     ceiling, not a destination: exactly 32, 44.1 and 48 kHz play natively, so
//     a file at one of those three rates stays there, because resampling upward
//     would invent samples the source never had. A planner may ask for a rate
//     below the source's; nothing may ask for one above it — except any source
//     at another rate (below 32 kHz, above 48 kHz, or an unsupported rate inside
//     the band such as 33, 37.8 or 40 kHz), which the device cannot play
//     natively and which is normalised to 48 kHz (full bandwidth preserved).
//   * **§14.2 — a number carries its source.** The output format, rate, depth and
//     (for AAC) bitrate are values the caller can inspect before a byte is
//     written (`TranscodePolicy`), not something buried in a command line.
//
// ## The seam
//
// This type is a `SyncUploadSource` and answers per plan line. A `.reduce` or
// `.convert` line is asked for its own artefact; a `.copy` line is the app's file
// to locate, so this type says `.absent` and never speaks for it. The executor
// asks as it reaches the line, so an artefact is produced when the queue needs it
// rather than for the whole plan up front — §7.7's "the queue is then topped up as
// conversions finish". When a line cannot become an artefact, the answer is
// `.refused` with the engine's own sentence, and the executor reports it as
// `.notPrepared(reason:)`: §7.7's failure list is `SyncReport`, one list, and not a
// second record the app must join by content hash.
//
// ## The engine
//
// macOS is the companion's platform (§7.2), so CoreAudio is the honest engine, and
// this file drives `/usr/bin/afconvert` rather than linking a codec. It is the
// system's own AudioFile/AudioConverter front end: no third-party library, no new
// licence, and the same decoders the rest of the Mac uses. On this machine (macOS
// 27) `afconvert -hf` and the suite's fixtures show CoreAudio reads Ogg Vorbis, Ogg
// Opus and HE-AAC, which are three of §11.3's six refused formats. It reads none of
// WMA, APE or DSD — those conversions fail with the tool's own sentence and are
// reported as failures rather than silently skipped. That is an open question for
// the owner, not a policy this file may settle.
//
// A conversion is two invocations, deliberately:
//
//   1. decode to canonical PCM at the target rate and 16-bit (`-f WAVE -d
//      LEI16@<rate>`), which is exactly §11.6's "16-bit, left and right
//      interleaved" and enforces the ceiling in one place; then
//   2. encode that PCM into the target container.
//
// Two stages rather than one because afconvert's lossless encoders take their bit
// depth from the input: a 24-bit source encoded straight to ALAC stays 24-bit, and
// the device does not claim 24-bit (§11.6). The intermediate is also what makes the
// lossless claim checkable: the artefact must decode back to those exact samples,
// and the suite proves it byte for byte.
//
// ## What it deliberately does not do
//
//   * **It does not decide what should be on the device.** It rewrites the lines a
//     plan already produced and leaves every other line alone; a `.copy` is the
//     app's file to locate, not a conversion.
//   * **It does not touch the music volume.** The artefact lands in the
//     transcoder's own workspace; `SyncExecutor` is the only writer of the volume
//     (§9.4). The workspace is temporary and `discard()` empties it, because §7.4
//     refuses an unbounded cache.
//   * **It does not carry tags or cover art.** They are not what the device reads
//     from the file: §9.9's index is written from the library's metadata, and
//     §9.10's covers are files of their own. Re-encoding the audio does not
//     re-encode the truth about the track.
//   * **It does not promise gapless for converted files beyond what the container
//     carries.** AAC-LC is gapless only with the container's timing tables
//     (§11.3); the m4a the encoder writes has a packet table. Edge alignment of a
//     lossy source is the decoder's business and is not claimed here.
//   * **It does not downmix or change the channel count.** §11.6's "left and
//     right" describes the device's PCM path; the document says nothing about
//     multichannel sources, so the source's layout is passed through rather than
//     a fold-down being invented. Reported as an open question.

import Darwin
import Foundation

/// What the Mac file is, for the producer.
///
/// `Track` is the library's view of a song and does not know where on the Mac its
/// bytes live; the producer needs that URL plus the facts the library scan already
/// measured. This is that pair, and nothing derived from the device.
public struct TranscodeSource: Equatable, Sendable {
    /// The file to read on the Mac.
    public let file: URL

    /// The format the file actually is, as the scan determined it.
    public let format: AudioFormat

    public let sampleRate: UInt32
    public let bitDepth: UInt16

    /// Channel count, measured where the scan measured the rate. The policy
    /// needs it for one fact only: CoreAudio's AAC encoder refuses a 320 kbps
    /// mono stream (`Couldn't set audio converter property ('!dat')`,
    /// measured with afconvert on a mono 48 kHz PCM), so an automatic
    /// conversion's bitrate is capped per channel. Defaults to stereo —
    /// the value every caller that did not measure channels already meant.
    public let channels: UInt32

    public init(file: URL, format: AudioFormat, sampleRate: UInt32,
                bitDepth: UInt16, channels: UInt32 = 2) {
        self.file = file
        self.format = format
        self.sampleRate = sampleRate
        self.bitDepth = bitDepth
        self.channels = channels
    }

    /// The same facts, taken from the track the scanner already built.
    public init(file: URL, track: Track, channels: UInt32 = 2) {
        self.init(file: file, format: track.format,
                  sampleRate: track.sampleRate, bitDepth: track.bitDepth,
                  channels: channels)
    }
}

/// What the producer will write, decided before the engine runs.
///
/// The values are the §11.16 ceiling applied to the source: a 192 kHz (or any
/// unsupported-rate) file is named at 48 kHz and a 24-bit file at 16, while a
/// 32/44.1/48 kHz 16-bit file keeps the numbers it already has because those
/// three exact rates already play natively. The format is the document's
/// target, not an engine string; the engine mapping lives in
/// `SyncTranscoder.encode` so that a test can state the claim without naming a
/// codec four-character code.
///
/// Only `TranscodePolicy` builds one. The plan does not carry a target any more, so
/// there is no second constructor to agree with and no caller that can name a
/// container the policy would not have chosen.
public struct TranscodeTarget: Equatable, Sendable {
    /// `.alac` or `.aacLC` for a conversion; the source's own container for a
    /// reduction, which is what §7.7 means by "ALAC to ALAC".
    public let format: AudioFormat

    public let sampleRate: UInt32
    public let bitDepth: UInt16

    /// AAC-LC only, in bits per second. Every lossless target is `nil`: its size
    /// is a property of the material and the encoder, and §14.2 forbids inventing
    /// one.
    public let bitrate: Int?

    init(format: AudioFormat, sampleRate: UInt32, bitDepth: UInt16,
         bitrate: Int? = nil) {
        self.format = format
        self.sampleRate = sampleRate
        self.bitDepth = bitDepth
        self.bitrate = bitrate
    }

    /// The extension the temporary artefact is written with, or nil when this
    /// build has no encoder for the target.
    ///
    /// The device path is the plan's and is not derived here; this only keeps a
    /// file a person opens while debugging from lying about itself. A refused
    /// target must not borrow `.m4a`: the policy never builds one, and naming an
    /// unwritable container after another one is the lie this property exists to
    /// prevent.
    public var fileExtension: String? {
        switch format {
        case .alac, .aacLC: return "m4a"
        case .mp3: return "mp3"
        case .flac: return "flac"
        case .wav: return "wav"
        case .aiff: return "aiff"
        case .vorbis, .opus, .heAAC, .wma, .ape, .dsd, .unknown: return nil
        }
    }
}

/// §7.7's targets, as a pure decision.
///
/// Kept apart from the engine so the policy can be read — and tested — without a
/// subprocess: every rule below is a sentence from the design, and a case the
/// design leaves undecided is reported to the integrator as an open question
/// rather than hidden in an `if`.
public enum TranscodePolicy {

    /// The only AAC number §7.7 names ("convert everything to AAC 320"). The
    /// document does not set a bitrate for converting a lossy source, so this uses
    /// the one it does name, at CBR: a lossy-to-lossy conversion is the one place
    /// where spending the bits is the point. The blanket switch is a planner input
    /// when it lands, not a per-item field, so this number is the only trace of it
    /// here. Reported as an open question.
    public static let aacBitrate = 320_000

    /// The bitrate an *automatic* conversion writes: §7.7's 320 kbps split
    /// across the channels the source actually has. Measured with afconvert
    /// on this machine: a mono stream at 320 kbps CBR (and at 288 kbps) is
    /// refused (`!dat`), 160 kbps mono encodes, and 320 kbps stereo encodes —
    /// the encoder's ceiling is per channel, at 160 kbps. Without this cap
    /// every mono lossy source that reaches an automatic conversion (a
    /// low-rate MP3 podcast above all) fails the sync it was converted by.
    /// The blanket switch is not automatic: it keeps `aacBitrate` whole,
    /// at whatever channel count, because the person asked for AAC 320 by
    /// name and a silent halving would not be that switch.
    public static func automaticAACBitrate(channels: UInt32) -> Int {
        channels <= 1 ? 160_000 : aacBitrate
    }

    /// What `item` will produce, or nil when the line does not rewrite the file
    /// (a copy, a rename, a removal).
    public static func target(for item: PlanItem,
                              from source: TranscodeSource) -> TranscodeTarget?
    {
        switch item.action {
        case .copy, .rename, .remove:
            return nil

        case let .reduce(rate, depth):
            // §7.7: the same container, fewer bits or a lower rate. A source that
            // turns out to have no decoder anyway is treated as a conversion, so a
            // broken plan still gets bytes the device can play rather than an
            // artefact that is merely smaller.
            let format = source.format.deviceDecodable
                ? source.format
                : conversionContainer(for: source.format)
            return TranscodeTarget(
                format: format,
                sampleRate: clamped(rate: rate ?? source.sampleRate,
                                    to: source.sampleRate),
                bitDepth: clamped(depth: depth ?? source.bitDepth,
                                  to: source.bitDepth),
                bitrate: format == .aacLC
                    ? automaticAACBitrate(channels: source.channels) : nil)

        case .convert, .convertToAAC320:
            // §7.7: lossless stays lossless; §11.16 names 48 kHz and 16-bit as
            // what the device accepts above the native families. A lossy source
            // becomes AAC-LC because re-encoding it losslessly would preserve the
            // artefacts of the first lossy encode and buy nothing. The source's
            // own losslessness is the whole input: the plan says "a different
            // container" and does not name which.
            //
            // The blanket line is the exception, and it is named on the line:
            // whatever the source (FLAC, WAV, AIFF, MP3, ALAC), the target is
            // AAC-LC at 320 kbps in `.m4a` — never the lossless ALAC the plain
            // `.convert` rule above would pick for a lossless source.
            var isBlanketAAC320 = false
            if case .convertToAAC320 = item.action { isBlanketAAC320 = true }
            let format = isBlanketAAC320
                ? AudioFormat.aacLC
                : conversionContainer(for: source.format)
            return TranscodeTarget(
                format: format,
                sampleRate: clamped(rate: source.sampleRate,
                                    to: source.sampleRate),
                bitDepth: DeviceLimits.deepestPlayableBits,
                bitrate: format == .aacLC
                    ? (isBlanketAAC320
                        ? aacBitrate
                        : automaticAACBitrate(channels: source.channels))
                    : nil)
        }
    }

    /// The container a conversion writes. `source.format.isLossless` is the
    /// distinction §7.7 draws, and the document names ALAC as the lossless target:
    /// an APE or DSD source gets ALAC, while FLAC, WAV and AIFF never reach here
    /// because they are already playable. A lossy source — including `.unknown`,
    /// which this vocabulary cannot claim is lossless — gets AAC-LC.
    public static func conversionContainer(for source: AudioFormat) -> AudioFormat {
        source.isLossless ? .alac : .aacLC
    }

    /// The rate the artefact is written at. Only the three exact rates
    /// §11.5 names — 32, 44.1 and 48 kHz — play natively; every other source
    /// rate, including an unsupported rate between 32 and 48 kHz such as 33,
    /// 37.8 or 40 kHz, has no native path on the device and is normalised to
    /// 48 kHz, which preserves its full bandwidth. A native-rate source is
    /// never resampled upward (32 kHz keeps 32 kHz), because resampling
    /// upward invents samples. Everything is capped at 48 kHz.
    private static func clamped(rate: UInt32, to sourceRate: UInt32) -> UInt32 {
        guard DeviceLimits.isNativePlayableRate(sourceRate) else {
            return DeviceLimits.highestPlayableHz
        }
        return min(rate, sourceRate, DeviceLimits.highestPlayableHz)
    }

    /// §11.6: 16-bit is what the device plays, and a shallower source is not
    /// deepened. The encoder takes its depth from the PCM the first stage writes.
    private static func clamped(depth: UInt16, to sourceDepth: UInt16) -> UInt16 {
        min(depth, sourceDepth, DeviceLimits.deepestPlayableBits)
    }
}

/// Produces §7.7's artefacts from the Mac's own files, one plan line at a time.
///
/// The library map is the scan's own answer: a line names content, and the scan
/// knows which Mac file holds that content. It is keyed by content because two
/// lines may name the same bytes; the producer is keyed by line, so each line gets
/// its own artefact and its own answer.
///
/// ## Bounded concurrent preparation
///
/// This value is immutable and `Sendable`: `preparation(for:)` and `transcode`
/// may be called concurrently for distinct lines, and each call creates its own
/// UUID-named directory and artefact inside `workspace`, so two conversions of
/// even the same content cannot collide. The async APIs `prepare(_:)` and
/// `transcodeAsync(_:from:)` are the ones to call from a bounded
/// `withTaskGroup` / `TaskGroup`:
///
/// ```swift
/// await withTaskGroup(of: (PlanItem, SyncPreparation).self) { group in
///     for item in rewriteItems {
///         group.addTask { (item, await transcoder.prepare(item)) }
///     }
///     for await (item, preparation) in group { ... }
/// }
/// ```
///
/// Cancelling the task (or the group's parent) terminates the running
/// `afconvert` child, removes the in-progress directory, and answers
/// `.refused(TranscodeError.cancelledReason)` (or throws
/// `TranscodeError.cancelled`). Every failed or cancelled conversion removes its
/// own directory; `discard()` empties the workspace once all conversions have
/// finished. Do not call `discard()` while a preparation is in flight.
public struct SyncTranscoder: SyncUploadSource, Sendable {

    /// Where artefacts are written. Each line gets its own directory, so two
    /// conversions of the same track cannot overwrite each other and a failed one
    /// can be removed without touching a good one. The directory belongs to this
    /// type: `discard()` empties it and nothing else may live there.
    public let workspace: URL

    /// The CoreAudio front end. Injected so a test can point at a different build,
    /// and so the dependency is a visible value rather than a path buried in the
    /// implementation.
    private let tool: String

    /// The scan's file for each content hash. A line whose content is not here is
    /// refused with a sentence, not skipped.
    private let library: [ContentHash: TranscodeSource]

    /// Optional caller predicate in addition to Swift task cancellation, so a
    /// sync-level stop flag can terminate a conversion as well.
    private let cancellationPredicate: (@Sendable () -> Bool)?

    public init(workspace: URL,
                library: [ContentHash: TranscodeSource] = [:],
                afconvert: String = "/usr/bin/afconvert",
                isCancelled: (@Sendable () -> Bool)? = nil) {
        self.workspace = workspace.standardizedFileURL
        self.library = library
        self.tool = afconvert
        self.cancellationPredicate = isCancelled
    }

    private func cancelledNow() -> Bool {
        Task.isCancelled || (cancellationPredicate?() ?? false)
    }

    private func checkCancellation() throws {
        if cancelledNow() { throw TranscodeError.cancelled }
    }

    // MARK: - the source

    /// Produce this line's artefact, or say why it did not.
    ///
    /// One line's failure never stops another: §7.7's "one broken file never holds
    /// the library hostage" is about the sync, and the producer would break it
    /// before the queue got a chance if it threw. A line whose source the caller
    /// did not supply is a refusal with a reason, not a crash.
    ///
    /// A `.copy` is the app's file and a rename or removal writes nothing, so those
    /// lines are `.absent`: this source has no opinion about them and must not be
    /// asked twice. A `.reduce` or `.convert` line is this source's work, and its
    /// answer is either the artefact or the engine's own sentence. Two lines that
    /// name the same content are asked separately and get two artefacts: the
    /// content key belongs to the scan's library, not to this seam.
    public func preparation(for item: PlanItem) -> SyncPreparation {
        switch item.action {
        case .copy, .rename, .remove:
            return .absent
        case .reduce, .convert, .convertToAAC320:
            if cancelledNow() {
                return .refused(TranscodeError.cancelled.reason)
            }
            guard let source = library[item.sourceHash] else {
                return .refused("no Mac file was supplied for \(item.path)")
            }
            do {
                return .prepared(try transcode(item, from: source))
            } catch let error as TranscodeError {
                return .refused(error.reason)
            } catch {
                return .refused(error.localizedDescription)
            }
        }
    }

    /// Async preparation for a bounded `TaskGroup`: the transcode runs off the
    /// cooperative executor and cancellation of the calling task cancels the
    /// child task, terminating `afconvert` and removing its temporary directory.
    public func prepare(_ item: PlanItem) async -> SyncPreparation {
        switch item.action {
        case .copy, .rename, .remove:
            return .absent
        case .reduce, .convert, .convertToAAC320:
            break
        }
        if cancelledNow() {
            return .refused(TranscodeError.cancelled.reason)
        }
        let task = Task.detached(priority: .utility) { [self] in
            self.preparation(for: item)
        }
        return await withTaskCancellationHandler(operation: {
            await task.value
        }, onCancel: {
            task.cancel()
        })
    }

    /// Async form of `transcode(_:from:)` for a bounded `TaskGroup`. Throws
    /// `TranscodeError.cancelled` when the calling task is cancelled and removes
    /// every temporary file the interrupted attempt created.
    public func transcodeAsync(_ item: PlanItem,
                               from source: TranscodeSource) async throws
        -> SyncUpload
    {
        if cancelledNow() { throw TranscodeError.cancelled }
        let task = Task.detached(priority: .utility) { [self] in
            try self.transcode(item, from: source)
        }
        return try await withTaskCancellationHandler(operation: {
            try await task.value
        }, onCancel: {
            task.cancel()
        })
    }

    // MARK: - one line

    /// Produce the artefact for one plan line.
    ///
    /// The result is a `SyncUpload` whose hash is the artefact's own SHA-256,
    /// measured after the encoder closed the file — the executor will hold the
    /// bytes on the volume to exactly that value. The artefact is removed again
    /// when anything fails, so a partial conversion cannot be mistaken for one.
    ///
    /// The source is hashed before it is decoded. The plan names content, and a
    /// conversion's output is held to the artefact's hash and not to the source's,
    /// so this is the only place that can notice the Mac file is no longer what the
    /// plan was made from — a file edited between the scan and the sync would
    /// otherwise arrive on the device under another track's identity.
    public func transcode(_ item: PlanItem,
                          from source: TranscodeSource) throws -> SyncUpload
    {
        try checkCancellation()
        guard let target = TranscodePolicy.target(for: item, from: source) else {
            throw TranscodeError(
                reason: "\(item.path) does not name a file to rewrite")
        }
        guard let fileExtension = target.fileExtension else {
            throw TranscodeError(
                reason: "afconvert cannot encode \(target.format.name)")
        }

        try checkCancellation()
        let actual = try ContentHash.of(fileAt: source.file)
        try checkCancellation()
        guard actual == item.sourceHash else {
            throw TranscodeError(
                reason: "\(source.file.lastPathComponent) is not the content the"
                    + " plan named (expected \(item.sourceHash.hex),"
                    + " got \(actual.hex))")
        }

        let directory = workspace.appendingPathComponent(UUID().uuidString,
                                                         isDirectory: true)
        do {
            try FileManager.default.createDirectory(at: directory,
                                                    withIntermediateDirectories: true)
            try checkCancellation()

            // Stage 1: the source, decoded once, to the PCM shape §11.6 names.
            // This is where the ceiling is applied, so neither encoder below has
            // to know about it.
            let pcm = directory.appendingPathComponent("canonical.wav")
            try run(["-f", "WAVE",
                     "-d", "LEI16@\(target.sampleRate)",
                     source.file.path, pcm.path],
                    in: directory)
            try checkCancellation()

            let stem = "\(item.sourceHash.hex.prefix(12))-\(UUID().uuidString)"
            let artefact = directory
                .appendingPathComponent(stem)
                .appendingPathExtension(fileExtension)

            if target.format == .wav {
                // The PCM stage already is the artefact; a second pass through
                // the same settings would only copy it.
                try FileManager.default.moveItem(at: pcm, to: artefact)
            } else {
                try encode(pcm, to: artefact, target: target, in: directory)
                try checkCancellation()
                // The intermediate is album-sized; keeping it would make a
                // conversion cost twice the disk it needs to.
                try? FileManager.default.removeItem(at: pcm)
            }

            let hash = try ContentHash.of(fileAt: artefact)
            try checkCancellation()
            return SyncUpload(file: artefact, hash: hash)
        } catch {
            try? FileManager.default.removeItem(at: directory)
            throw error
        }
    }

    // MARK: - the workspace

    /// Remove every artefact this transcoder produced.
    ///
    /// §7.4 refuses an unbounded cache, and a converted album is a cache whether
    /// it is called one or not. The app calls this when the sync is over —
    /// including after a failure — and the next sync produces what it still needs.
    /// The workspace is this type's own, so emptying it cannot touch a file some
    /// other owner put there.
    public func discard() {
        guard let contents = try? FileManager.default.contentsOfDirectory(
            at: workspace, includingPropertiesForKeys: nil)
        else { return }
        for url in contents {
            try? FileManager.default.removeItem(at: url)
        }
    }

    /// Remove one produced artefact's directory after the executor has finished
    /// with it, provided it still lies inside this transcoder's workspace. This
    /// keeps a long concurrent sync's workspace bounded without waiting for the
    /// final `discard()`.
    public func discard(_ upload: SyncUpload) {
        let root = workspace.standardizedFileURL
        let directory = upload.file.standardizedFileURL
            .deletingLastPathComponent()
        guard directory.path != root.path,
              directory.path.hasPrefix(root.path + "/") else { return }
        try? FileManager.default.removeItem(at: directory)
    }

    // MARK: - the engine

    /// Stage 2: encode the canonical PCM into the target container.
    ///
    /// Only containers the device decodes are encodable here. MP3 is listed
    /// because a `.reduce` always keeps its source's container: the planner
    /// never reduces an MP3 (a non-native-rate MP3 is a `.convert` to AAC-LC,
    /// because afconvert has no MP3 encoder — it lists MPG3 as readable only),
    /// but a hand-built `.reduce` line for one would land here, and the engine
    /// refuses it and the failure is reported rather than a file written with
    /// the wrong codec.
    private func encode(_ pcm: URL, to artefact: URL,
                        target: TranscodeTarget, in directory: URL) throws
    {
        switch target.format {
        case .alac:
            try run(["-f", "m4af", "-d", "alac", pcm.path, artefact.path],
                    in: directory)
        case .aacLC:
            // `-s 0` is CBR: the document names a bitrate, so the artefact has
            // one rather than a VBR average the report cannot state.
            try run(["-f", "m4af", "-d", "aac",
                     "-b", String(target.bitrate ?? TranscodePolicy.aacBitrate),
                     "-s", "0", pcm.path, artefact.path],
                    in: directory)
        case .flac:
            try run(["-f", "flac", "-d", "flac", pcm.path, artefact.path],
                    in: directory)
        case .aiff:
            try run(["-f", "AIFF", "-d", "BEI16@\(target.sampleRate)",
                     pcm.path, artefact.path],
                    in: directory)
        case .wav:
            // Handled by the move in `transcode`; reaching here is a bug.
            throw TranscodeError(reason: "WAV needs no encoder")
        case .mp3, .vorbis, .opus, .heAAC, .wma, .ape, .dsd, .unknown:
            throw TranscodeError(
                reason: "afconvert cannot encode \(target.format.name)")
        }
    }

    /// Run one engine invocation and turn a refusal into a sentence.
    ///
    /// stderr goes to a unique file in the conversion's own directory rather
    /// than a pipe, so a child that writes more than a pipe buffer cannot
    /// deadlock and the wait loop stays free to observe cancellation. On cancel
    /// the child is terminated (SIGTERM, then SIGKILL after a short grace), the
    /// outer `transcode` catch removes the directory, and
    /// `TranscodeError.cancelled` is thrown.
    private func run(_ arguments: [String], in directory: URL) throws {
        try checkCancellation()
        let errorURL = directory.appendingPathComponent(
            "stderr-\(UUID().uuidString).log")
        let fm = FileManager.default
        guard fm.createFile(atPath: errorURL.path, contents: nil) else {
            throw TranscodeError(
                reason: "\(tool) could not be run: error log could not be created")
        }
        defer { try? fm.removeItem(at: errorURL) }
        let errorHandle: FileHandle
        do {
            errorHandle = try FileHandle(forWritingTo: errorURL)
        } catch {
            throw TranscodeError(reason: "\(tool) could not be run: "
                + error.localizedDescription)
        }
        defer { try? errorHandle.close() }

        let process = Process()
        process.executableURL = URL(fileURLWithPath: tool)
        process.arguments = arguments
        process.standardError = errorHandle
        process.standardOutput = FileHandle.nullDevice

        do {
            try process.run()
        } catch {
            throw TranscodeError(reason: "\(tool) could not be run: "
                + error.localizedDescription)
        }

        while process.isRunning {
            if cancelledNow() {
                terminate(process)
                throw TranscodeError.cancelled
            }
            Thread.sleep(forTimeInterval: 0.01)
        }
        process.waitUntilExit()
        try? errorHandle.close()

        let data = (try? Data(contentsOf: errorURL)) ?? Data()
        try checkCancellation()
        guard process.terminationStatus == 0 else {
            let message = String(decoding: data, as: UTF8.self)
                .trimmingCharacters(in: .whitespacesAndNewlines)
            throw TranscodeError(reason: message.isEmpty
                ? "\(tool) exited \(process.terminationStatus)"
                : message)
        }
    }

    /// Stop a child that outlived cancellation: SIGTERM, a short grace, then
    /// SIGKILL, and reap it so no converter survives its cancelled sync.
    private func terminate(_ process: Process) {
        guard process.isRunning else { return }
        process.terminate()
        let deadline = Date().addingTimeInterval(0.5)
        while process.isRunning && Date() < deadline {
            Thread.sleep(forTimeInterval: 0.01)
        }
        if process.isRunning {
            _ = kill(process.processIdentifier, SIGKILL)
        }
        process.waitUntilExit()
    }
}

/// Why one line produced no artefact. `reason` is the engine's own sentence,
/// kept verbatim for §7.7's failure list (§8.5 records the reason, not a recital).
public struct TranscodeError: Error, Equatable, Sendable {
    public let reason: String

    /// The sentence a cancelled conversion carries, both as a thrown
    /// `TranscodeError.cancelled` and as `SyncPreparation.refused`'s reason.
    public static let cancelledReason = "conversion was cancelled"

    /// The cancellation error value.
    public static let cancelled = TranscodeError(reason: cancelledReason)

    /// Did cancellation end this conversion (rather than the engine failing)?
    public var isCancellation: Bool { self == .cancelled }

    public init(reason: String) {
        self.reason = reason
    }
}

extension TranscodeError: LocalizedError {
    public var errorDescription: String? { reason }
}
