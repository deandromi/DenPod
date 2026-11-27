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
//     a lossy source becomes AAC-LC. The plan's `.convert(to:)` payload is the
//     planner's placeholder for "a different container" (see `Track`), not the
//     target: the target follows the source's losslessness.
//   * **§11.5, §11.6, §11.16 — the ceiling is 48 kHz and 16-bit**, and it is a
//     ceiling, not a destination: a 44.1 kHz file stays at 44.1, because
//     resampling upward would invent samples the source never had. A planner may
//     ask for a rate below the source's; nothing may ask for one above it.
//   * **§14.2 — a number carries its source.** The output format, rate, depth and
//     (for AAC) bitrate are values the caller can inspect before a byte is
//     written (`TranscodePolicy`), not something buried in a command line.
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
//     (§9.4). The workspace is temporary and `TranscodeBatch.discard()` removes
//     it, because §7.4 refuses an unbounded cache.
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

    public init(file: URL, format: AudioFormat, sampleRate: UInt32,
                bitDepth: UInt16) {
        self.file = file
        self.format = format
        self.sampleRate = sampleRate
        self.bitDepth = bitDepth
    }

    /// The same facts, taken from the track the scanner already built.
    public init(file: URL, track: Track) {
        self.init(file: file, format: track.format,
                  sampleRate: track.sampleRate, bitDepth: track.bitDepth)
    }
}

/// What the producer will write, decided before the engine runs.
///
/// The values are the §11.16 ceiling applied to the source: a 192 kHz file is
/// named at 48 kHz and a 24-bit file at 16, while a 44.1 kHz/16-bit file keeps the
/// numbers it already has because they already play. The format is the document's
/// target, not an engine string; the engine mapping lives in `SyncTranscoder.encode`
/// so that a test can state the claim without naming a codec four-character code.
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

    public init(format: AudioFormat, sampleRate: UInt32, bitDepth: UInt16,
                bitrate: Int? = nil) {
        self.format = format
        self.sampleRate = sampleRate
        self.bitDepth = bitDepth
        self.bitrate = bitrate
    }

    /// The extension the temporary artefact is written with. The device path is
    /// the plan's and is not derived here; this only keeps a file a person opens
    /// while debugging from lying about itself.
    public var fileExtension: String {
        switch format {
        case .alac, .aacLC: return "m4a"
        case .mp3: return "mp3"
        case .flac: return "flac"
        case .wav: return "wav"
        case .aiff: return "aiff"
        case .vorbis, .opus, .heAAC, .wma, .ape, .dsd, .unknown: return "m4a"
        }
    }
}

/// §7.7's targets, as a pure decision.
///
/// Kept apart from the engine so the policy can be read — and tested — without a
/// subprocess: every rule below is a sentence from the design, and a case the
/// design leaves undecided is reported to the integrator as an open question
/// rather than hidden in an `if`.
///
/// §7.7's blanket "convert everything to AAC 320" switch is deliberately not a
/// rule here. It is a decision the person makes, not a property of the file, and
/// §7.7 puts it in the plan; when it lands, the planner names the lossy target for
/// every line (and would have to say so in `Action`, because `.convert(to: .alac)`
/// is currently only the placeholder for "a different container") and the `.convert`
/// branch below is where it is honoured. Until then the producer must not turn a
/// playable FLAC into AAC on its own: "conversion happens only for files the device
/// cannot play" is the default that sentence protects.
public enum TranscodePolicy {

    /// The only AAC number §7.7 names ("convert everything to AAC 320"). The
    /// document does not set a bitrate for converting a lossy source, so this uses
    /// the one it does name, at CBR: a lossy-to-lossy conversion is the one place
    /// where spending the bits is the point. Reported as an open question.
    public static let aacBitrate = 320_000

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
                bitrate: format == .aacLC ? aacBitrate : nil)

        case .convert:
            // §7.7: lossless stays lossless; §11.16 names 48 kHz and 16-bit as
            // what the device accepts above the native families. A lossy source
            // becomes AAC-LC because re-encoding it losslessly would preserve the
            // artefacts of the first lossy encode and buy nothing.
            let format = conversionContainer(for: source.format)
            return TranscodeTarget(
                format: format,
                sampleRate: clamped(rate: source.sampleRate,
                                    to: source.sampleRate),
                bitDepth: DeviceLimits.deepestPlayableBits,
                bitrate: format == .aacLC ? aacBitrate : nil)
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

    /// A ceiling, not a destination: never above 48 kHz and never above the
    /// source's own rate, because resampling upward invents samples.
    private static func clamped(rate: UInt32, to sourceRate: UInt32) -> UInt32 {
        min(rate, sourceRate, DeviceLimits.highestPlayableHz)
    }

    /// §11.6: 16-bit is what the device plays, and a shallower source is not
    /// deepened. The encoder takes its depth from the PCM the first stage writes.
    private static func clamped(depth: UInt16, to sourceDepth: UInt16) -> UInt16 {
        min(depth, sourceDepth, DeviceLimits.deepestPlayableBits)
    }
}

/// One line the producer could not turn into an artefact.
///
/// This is a producer's report and not a `SyncFailure`: the executor still says
/// `.notPrepared` for the line, because from its side no artefact exists. The
/// reason here is what the app shows in §7.7's failure list, and it is the
/// engine's own sentence rather than a paraphrase.
public struct TranscodeFailure: Equatable, Sendable {
    public let item: PlanItem
    public let reason: String

    public init(item: PlanItem, reason: String) {
        self.item = item
        self.reason = reason
    }
}

/// The artefact batch: what was produced, and what was not.
public struct TranscodeBatch: Sendable {
    /// The artefacts, keyed by the source hash the plan names. `PreparedUploads`
    /// is the executor's seam, so this is what the executor is handed.
    public let uploads: PreparedUploads

    /// The lines that did not become artefacts, in plan order. A failed line is
    /// absent from `uploads`, which is why the executor reports it as
    /// `.notPrepared` — and the app reads the reason here rather than losing it.
    public let failures: [TranscodeFailure]

    /// One directory per produced artefact, inside the transcoder's workspace.
    private let directories: [URL]

    init(uploads: PreparedUploads, failures: [TranscodeFailure],
         directories: [URL]) {
        self.uploads = uploads
        self.failures = failures
        self.directories = directories
    }

    /// Remove every artefact this batch produced.
    ///
    /// §7.4 refuses an unbounded cache, and a converted album is a cache whether
    /// it is called one or not. The app calls this when the sync is over —
    /// including after a failure — and the next sync produces what it still needs.
    public func discard() {
        for directory in directories {
            try? FileManager.default.removeItem(at: directory)
        }
    }
}

/// Produces §7.7's artefacts from the Mac's own files.
public struct SyncTranscoder: Sendable {

    /// Where artefacts are written. Each line gets its own directory, so two
    /// conversions of the same track cannot overwrite each other and a failed one
    /// can be removed without touching a good one.
    public let workspace: URL

    /// The CoreAudio front end. Injected so a test can point at a different build,
    /// and so the dependency is a visible value rather than a path buried in the
    /// implementation.
    private let tool: String

    public init(workspace: URL,
                afconvert: String = "/usr/bin/afconvert") {
        self.workspace = workspace.standardizedFileURL
        self.tool = afconvert
    }

    // MARK: - a whole plan

    /// Produce every artefact the plan needs and the library can supply.
    ///
    /// One line's failure never stops another: §7.7's "one broken file never holds
    /// the library hostage" is about the sync, and the producer would break it
    /// before the queue got a chance if it threw. A line whose source the caller
    /// did not supply is a failure with a reason, not a crash.
    ///
    /// This is the sequential answer: it produces before the executor writes.
    /// §7.7's "playable files go first; the queue is then topped up as conversions
    /// finish" is a scheduling rule above this type — the app can run this batch
    /// alongside the copies, or call `transcode(_:from:)` one line at a time as the
    /// queue reaches it. The plan's order already puts every copy before every
    /// conversion, so a per-line caller gets that sentence for free.
    ///
    /// A source hash that appears twice in the plan is converted once and the one
    /// artefact serves both lines; the plan names content, and the bytes are the
    /// same bytes.
    public func produce(_ plan: SyncPlan,
                        from library: [ContentHash: TranscodeSource])
        -> TranscodeBatch
    {
        var uploads: [ContentHash: SyncUpload] = [:]
        var failures: [TranscodeFailure] = []
        var directories: [URL] = []

        for item in plan.items {
            switch item.action {
            case .copy, .rename, .remove:
                continue
            case .reduce, .convert:
                if uploads[item.sourceHash] != nil { continue }

                guard let source = library[item.sourceHash] else {
                    failures.append(TranscodeFailure(
                        item: item,
                        reason: "no Mac file was supplied for \(item.path)"))
                    continue
                }

                do {
                    let upload = try transcode(item, from: source)
                    uploads[item.sourceHash] = upload
                    directories.append(upload.file.deletingLastPathComponent())
                } catch let error as TranscodeError {
                    failures.append(TranscodeFailure(item: item,
                                                     reason: error.reason))
                } catch {
                    failures.append(TranscodeFailure(
                        item: item,
                        reason: error.localizedDescription))
                }
            }
        }

        return TranscodeBatch(uploads: PreparedUploads(uploads),
                              failures: failures,
                              directories: directories)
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
        guard let target = TranscodePolicy.target(for: item, from: source) else {
            throw TranscodeError(
                reason: "\(item.path) does not name a file to rewrite")
        }

        let actual = try ContentHash.of(fileAt: source.file)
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

            // Stage 1: the source, decoded once, to the PCM shape §11.6 names.
            // This is where the ceiling is applied, so neither encoder below has
            // to know about it.
            let pcm = directory.appendingPathComponent("canonical.wav")
            try run(["-f", "WAVE",
                     "-d", "LEI16@\(target.sampleRate)",
                     source.file.path, pcm.path])

            let stem = "\(item.sourceHash.hex.prefix(12))-\(UUID().uuidString)"
            let artefact = directory
                .appendingPathComponent(stem)
                .appendingPathExtension(target.fileExtension)

            if target.format == .wav {
                // The PCM stage already is the artefact; a second pass through
                // the same settings would only copy it.
                try FileManager.default.moveItem(at: pcm, to: artefact)
            } else {
                try encode(pcm, to: artefact, target: target)
                // The intermediate is album-sized; keeping it would make a
                // conversion cost twice the disk it needs to.
                try? FileManager.default.removeItem(at: pcm)
            }

            let hash = try ContentHash.of(fileAt: artefact)
            return SyncUpload(file: artefact, hash: hash)
        } catch {
            try? FileManager.default.removeItem(at: directory)
            throw error
        }
    }

    // MARK: - the engine

    /// Stage 2: encode the canonical PCM into the target container.
    ///
    /// Only containers the device decodes are encodable here. MP3 is listed
    /// because a `.reduce` always keeps its source's container, and MP3 cannot
    /// reach this branch through the planner (its format is already at the
    /// ceiling); if a hand-built plan asks, the engine refuses and the failure is
    /// reported rather than a file written with the wrong codec.
    private func encode(_ pcm: URL, to artefact: URL,
                        target: TranscodeTarget) throws
    {
        switch target.format {
        case .alac:
            try run(["-f", "m4af", "-d", "alac", pcm.path, artefact.path])
        case .aacLC:
            // `-s 0` is CBR: the document names a bitrate, so the artefact has
            // one rather than a VBR average the report cannot state.
            try run(["-f", "m4af", "-d", "aac",
                     "-b", String(target.bitrate ?? TranscodePolicy.aacBitrate),
                     "-s", "0", pcm.path, artefact.path])
        case .flac:
            try run(["-f", "flac", "-d", "flac", pcm.path, artefact.path])
        case .aiff:
            try run(["-f", "AIFF", "-d", "BEI16@\(target.sampleRate)",
                     pcm.path, artefact.path])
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
    /// stderr is read to EOF before `waitUntilExit()` so a child that writes more
    /// than a pipe buffer cannot deadlock; stdout goes nowhere because afconvert's
    /// only interesting output on failure is its error.
    private func run(_ arguments: [String]) throws {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: tool)
        process.arguments = arguments

        let errors = Pipe()
        process.standardError = errors
        process.standardOutput = FileHandle.nullDevice

        do {
            try process.run()
        } catch {
            throw TranscodeError(reason: "\(tool) could not be run: "
                + error.localizedDescription)
        }

        let data = errors.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()

        guard process.terminationStatus == 0 else {
            let message = String(decoding: data, as: UTF8.self)
                .trimmingCharacters(in: .whitespacesAndNewlines)
            throw TranscodeError(reason: message.isEmpty
                ? "\(tool) exited \(process.terminationStatus)"
                : message)
        }
    }
}

/// Why one line produced no artefact. `reason` is the engine's own sentence,
/// kept verbatim for §7.7's failure list (§8.5 records the reason, not a recital).
public struct TranscodeError: Error, Equatable, Sendable {
    public let reason: String

    public init(reason: String) {
        self.reason = reason
    }
}

extension TranscodeError: LocalizedError {
    public var errorDescription: String? { reason }
}
