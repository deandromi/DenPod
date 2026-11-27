// DenPod companion — the producer, against §7.7's sentences and a real engine.
//
// Every fixture below is a real file made by a real tool and converted by the real
// CoreAudio front end. Nothing is mocked, so a passing case is evidence that the
// bytes on the volume are a file the device's formats (§11.3) and limits (§11.5,
// §11.6) accept — which is what §14.5's "tested" means.
//
// Five kinds of case:
//
//   * a lossy refused source (Vorbis, Opus, HE-AAC) becomes AAC-LC at its own
//     rate, because §7.7 converts what the device cannot play and §11.16's ceiling
//     is not a destination;
//   * a lossless source stays in a lossless container, and the artefact decodes to
//     exactly the PCM the first stage wrote — the "byte-comparable PCM after
//     decode" proof, run on the `.reduce` path because no lossless format on
//     §11.3's refused list is decodable by CoreAudio (reported as an open
//     question);
//   * the policy's targets are §7.7's rule and not the plan's placeholder: the
//     plan says `.convert(to: .alac)` for every refused format, and a lossy source
//     still comes out AAC-LC;
//   * the seam is `SyncUploadSource`: a `.convert` line with a prepared artefact
//     executes and is held to the artefact's own hash; one without stays
//     `.notPrepared`; a failed conversion is a reported failure and the plan's
//     other lines still run;
//   * the workspace is temporary, so a batch can be discarded (§7.4's "no
//     unbounded cache").
//
// The fixtures need `ffmpeg` on PATH (for the Vorbis, Opus, WMA, FLAC, ALAC, WAV
// and AIFF sources) and `afconvert` (for the HE-AAC fixture and for the reference
// PCM decodes). Both are named in the test report with the exact command lines, so
// the corpus is reproducible on a Mac.

import XCTest
@testable import DenPodCompanion

final class TranscoderTests: XCTestCase {

    private var sandbox: URL!
    private var volume: URL!
    private var library: URL!
    private var workspace: URL!
    private var transcoder: SyncTranscoder!

    override func setUpWithError() throws {
        try super.setUpWithError()
        sandbox = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-transcoder-\(UUID().uuidString)",
                                    isDirectory: true)
        volume = sandbox.appendingPathComponent("music", isDirectory: true)
        library = sandbox.appendingPathComponent("library", isDirectory: true)
        workspace = sandbox.appendingPathComponent("artefacts", isDirectory: true)
        for directory in [volume!, library!] {
            try FileManager.default.createDirectory(at: directory,
                                                    withIntermediateDirectories: true)
        }
        transcoder = SyncTranscoder(workspace: workspace)
    }

    override func tearDownWithError() throws {
        if let sandbox { try? FileManager.default.removeItem(at: sandbox) }
        try super.tearDownWithError()
    }

    // MARK: - the fixtures

    /// A 0.5-second stereo sine. Short enough that the suite stays a test and not
    /// an encode, long enough that a decoder has frames to work with.
    private func wavTone(rate: UInt32, named name: String) throws -> URL {
        let url = library.appendingPathComponent(name)
        try ffmpeg(["-f", "lavfi",
                    "-i", "sine=frequency=440:duration=0.5:sample_rate=\(rate)",
                    "-ac", "2", "-c:a", "pcm_s16le", url.path])
        return url
    }

    private func makeOpus(rate: UInt32 = 48_000) throws -> URL {
        let url = library.appendingPathComponent("tone.opus")
        try ffmpeg(["-f", "lavfi",
                    "-i", "sine=frequency=440:duration=0.5:sample_rate=\(rate)",
                    "-ac", "2", "-c:a", "libopus", "-b:a", "96k", url.path])
        return url
    }

    private func makeVorbis(rate: UInt32 = 44_100) throws -> URL {
        let url = library.appendingPathComponent("tone.ogg")
        try ffmpeg(["-f", "lavfi",
                    "-i", "sine=frequency=440:duration=0.5:sample_rate=\(rate)",
                    "-ac", "2", "-c:a", "vorbis", "-strict", "-2",
                    "-q:a", "3", url.path])
        return url
    }

    /// HE-AAC from CoreAudio's own encoder. ffmpeg's native AAC encoder refuses
    /// the HE profile ("Profile not supported!"), and the point of the fixture is
    /// that the source is genuinely HE, so the system encoder is the honest one.
    private func makeHEAAC() throws -> URL {
        let wav = try wavTone(rate: 44_100, named: "he-source.wav")
        let url = library.appendingPathComponent("tone_he.m4a")
        try run("/usr/bin/afconvert",
                ["-f", "m4af", "-d", "aach", "-b", "64000",
                 wav.path, url.path])
        return url
    }

    /// A 24-bit FLAC at the given rate, or a 16-bit one when `depth` is 16.
    private func makeFLAC(rate: UInt32, depth: UInt16) throws -> URL {
        let url = library.appendingPathComponent("tone-\(rate)-\(depth).flac")
        var arguments = ["-f", "lavfi",
                         "-i", "sine=frequency=440:duration=0.5:sample_rate=\(rate)",
                         "-ac", "2"]
        if depth == 24 {
            arguments += ["-sample_fmt", "s32", "-bits_per_raw_sample", "24"]
        }
        arguments += ["-c:a", "flac", url.path]
        try ffmpeg(arguments)
        return url
    }

    private func makeALAC(rate: UInt32, depth: UInt16) throws -> URL {
        let url = library.appendingPathComponent("tone-\(rate)-\(depth).m4a")
        try ffmpeg(["-f", "lavfi",
                    "-i", "sine=frequency=440:duration=0.5:sample_rate=\(rate)",
                    "-ac", "2", "-sample_fmt", "s32p",
                    "-bits_per_raw_sample", String(depth),
                    "-c:a", "alac", url.path])
        return url
    }

    private func makeWAV(rate: UInt32, depth: UInt16) throws -> URL {
        let url = library.appendingPathComponent("tone-\(rate)-\(depth).wav")
        try ffmpeg(["-f", "lavfi",
                    "-i", "sine=frequency=440:duration=0.5:sample_rate=\(rate)",
                    "-ac", "2", "-c:a", depth == 24 ? "pcm_s24le" : "pcm_s16le",
                    url.path])
        return url
    }

    private func makeAIFF(rate: UInt32, depth: UInt16) throws -> URL {
        let url = library.appendingPathComponent("tone-\(rate)-\(depth).aiff")
        try ffmpeg(["-f", "lavfi",
                    "-i", "sine=frequency=440:duration=0.5:sample_rate=\(rate)",
                    "-ac", "2", "-c:a", depth == 24 ? "pcm_s24be" : "pcm_s16be",
                    url.path])
        return url
    }

    /// WMA 2, which CoreAudio refuses to open. This is the failure fixture: the
    /// document lists WMA as "converted at sync" (§11.3) and the engine cannot
    /// decode it, which is a fact the report has to carry rather than hide.
    private func makeWMA() throws -> URL {
        let url = library.appendingPathComponent("tone.wma")
        try ffmpeg(["-f", "lavfi",
                    "-i", "sine=frequency=440:duration=0.5:sample_rate=44100",
                    "-ac", "2", "-c:a", "wmav2", "-b:a", "128k", url.path])
        return url
    }

    // MARK: - the tools

    @discardableResult
    private func run(_ tool: String, _ arguments: [String]) throws -> String {
        let process = Process()
        process.executableURL = URL(fileURLWithPath: tool)
        process.arguments = arguments

        let output = Pipe()
        let errors = Pipe()
        process.standardOutput = output
        process.standardError = errors

        try process.run()
        let outputData = output.fileHandleForReading.readDataToEndOfFile()
        let errorData = errors.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()

        guard process.terminationStatus == 0 else {
            let message = String(decoding: errorData, as: UTF8.self)
                .trimmingCharacters(in: .whitespacesAndNewlines)
            throw NSError(domain: "TranscoderTests", code: Int(process.terminationStatus),
                          userInfo: [NSLocalizedDescriptionKey: message])
        }
        return String(decoding: outputData, as: UTF8.self)
    }

    private func ffmpeg(_ arguments: [String]) throws {
        try run("/usr/bin/env",
                ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y"]
                + arguments)
    }

    // MARK: - the artefact's own facts

    private struct Probe: Equatable {
        let codec: String
        let profile: String?
        let sampleRate: UInt32
        let bits: UInt16?
    }

    /// What the file is, in a form a test can state. ffprobe reads the headers the
    /// device's index will read, so this is a check on the artefact and not on our
    /// intention.
    private func probe(_ url: URL) throws -> Probe {
        let json = try run("/usr/bin/env",
                           ["ffprobe", "-v", "error", "-select_streams", "a:0",
                            "-show_entries",
                            "stream=codec_name,profile,sample_rate,bits_per_raw_sample,bits_per_sample",
                            "-of", "json", url.path])
        let data = Data(json.utf8)
        let object = try JSONSerialization.jsonObject(with: data)
        guard let root = object as? [String: Any],
              let streams = root["streams"] as? [[String: Any]],
              let stream = streams.first
        else {
            throw NSError(domain: "TranscoderTests", code: 1,
                          userInfo: [NSLocalizedDescriptionKey:
                                     "ffprobe reported no audio stream for \(url.path)"])
        }
        let rawBits = UInt16(stream["bits_per_raw_sample"] as? String ?? "")
        let sampleBits = (stream["bits_per_sample"] as? NSNumber)
            .map { UInt16($0.intValue) }
        return Probe(
            codec: stream["codec_name"] as? String ?? "",
            profile: stream["profile"] as? String,
            sampleRate: UInt32(stream["sample_rate"] as? String ?? "") ?? 0,
            bits: rawBits ?? sampleBits)
    }

    /// Decode a file to the canonical PCM shape, exactly as the producer's first
    /// stage does. Used as the reference for the lossless proof.
    private func decode(_ source: URL, rate: UInt32, named name: String) throws -> URL {
        let url = sandbox.appendingPathComponent(name)
        try run("/usr/bin/afconvert",
                ["-f", "WAVE", "-d", "LEI16@\(rate)", source.path, url.path])
        return url
    }

    // MARK: - the library

    private func track(_ file: URL, devicePath: String, format: AudioFormat,
                       rate: UInt32, depth: UInt16) throws -> Track
    {
        let attributes = try FileManager.default.attributesOfItem(atPath: file.path)
        let bytes = (attributes[.size] as? NSNumber)?.uint64Value ?? 0
        return Track(contentHash: try ContentHash.of(fileAt: file),
                     path: devicePath, bytes: bytes, format: format,
                     sampleRate: rate, bitDepth: depth)
    }

    private func plan(_ tracks: [Track]) -> SyncPlan {
        SyncPlanner.plan(library: tracks,
                         device: DeviceSnapshot(entries: [], freeBytes: 1_000_000_000))
    }

    // MARK: - lossy refused formats become AAC-LC

    /// §7.7: conversion happens for files the device cannot play. §11.3 refuses
    /// Opus; §11.16's ceiling is 48 kHz, which Opus already uses, so the artefact
    /// is AAC-LC at 48 kHz — and the plan's `.convert(to: .alac)` placeholder did
    /// not decide it.
    func testOpusBecomesAACLCAtItsOwnRate() throws {
        let source = try makeOpus(rate: 48_000)
        let track = try track(source, devicePath: "Music/tone.m4a",
                              format: .opus, rate: 48_000, depth: 16)
        let plan = plan([track])

        XCTAssertEqual(plan.items.map(\.action), [.convert(to: .alac)],
                       "the planner still marks the target as a placeholder")

        let batch = transcoder.produce(plan, from: [
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        XCTAssertEqual(batch.failures, [])

        let upload = try XCTUnwrap(batch.uploads.upload(for: plan.items[0]))
        let artefact = try probe(upload.file)
        XCTAssertEqual(artefact.codec, "aac")
        XCTAssertEqual(artefact.profile, "LC")
        XCTAssertEqual(artefact.sampleRate, 48_000)
        XCTAssertEqual(upload.hash, try ContentHash.of(fileAt: upload.file),
                       "the upload carries the artefact's own hash")

        // The intermediate PCM is not left beside the artefact: a conversion
        // costs one artefact and not an album-sized second file.
        let files = try FileManager.default.contentsOfDirectory(
            atPath: upload.file.deletingLastPathComponent().path)
        XCTAssertEqual(files, [upload.file.lastPathComponent])

        let report = SyncExecutor(volume: volume, uploads: batch.uploads).execute(plan)
        XCTAssertTrue(report.isComplete)
        XCTAssertEqual(report.entries.map(\.result),
                       [.copied(bytes: UInt64(try Data(contentsOf: upload.file).count))])
        XCTAssertEqual(try ContentHash.of(
            fileAt: volume.appendingPathComponent("Music/tone.m4a")), upload.hash)
        XCTAssertEqual(report.placed.first?.sourceHash, track.contentHash)
    }

    /// §11.5: 44.1 plays natively, so a 44.1 source is not resampled to 48. The
    /// ceiling is a ceiling.
    func testVorbisStaysAtFortyFourOne() throws {
        let source = try makeVorbis(rate: 44_100)
        let track = try track(source, devicePath: "Music/tone.m4a",
                              format: .vorbis, rate: 44_100, depth: 16)
        let plan = plan([track])

        let batch = transcoder.produce(plan, from: [
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let upload = try XCTUnwrap(batch.uploads.upload(for: plan.items[0]))
        let artefact = try probe(upload.file)

        XCTAssertEqual(artefact.codec, "aac")
        XCTAssertEqual(artefact.profile, "LC")
        XCTAssertEqual(artefact.sampleRate, 44_100)
    }

    /// §11.3 refuses HE-AAC because it is "heavier than LC for an advantage that
    /// only exists at bitrates nobody stores music at". The conversion must
    /// therefore be LC and not a second HE file; the source fixture is checked to
    /// be HE first, so the case cannot pass on an LC source.
    func testHEAACBecomesAACLCAndNotHE() throws {
        let source = try makeHEAAC()
        let sourceProbe = try probe(source)
        XCTAssertEqual(sourceProbe.codec, "aac")
        XCTAssertEqual(sourceProbe.profile, "HE-AAC",
                       "the fixture must actually be HE-AAC")

        let track = try track(source, devicePath: "Music/tone.m4a",
                              format: .heAAC, rate: 44_100, depth: 16)
        let plan = plan([track])

        let batch = transcoder.produce(plan, from: [
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let upload = try XCTUnwrap(batch.uploads.upload(for: plan.items[0]))
        let artefact = try probe(upload.file)

        XCTAssertEqual(artefact.codec, "aac")
        XCTAssertEqual(artefact.profile, "LC")
        XCTAssertEqual(artefact.sampleRate, 44_100)
    }

    // MARK: - lossless stays lossless

    /// §7.7: "it stays lossless where it claims to be … it is never lossy."
    ///
    /// The source is 24-bit; §11.6 sends it to 16, so this is a `.reduce`, not a
    /// `.convert`. The proof is byte-comparable PCM: decode the source once to the
    /// §11.16 shape (the producer's first stage), decode the artefact the same
    /// way, and require the two files to be identical. A lossy detour fails that
    /// comparison; an ALAC/FLAC round trip cannot.
    func testALosslessSourceStaysLosslessWhenTheDepthFalls() throws {
        let source = try makeFLAC(rate: 44_100, depth: 24)
        let track = try track(source, devicePath: "Music/tone.flac",
                              format: .flac, rate: 44_100, depth: 24)
        let plan = plan([track])
        XCTAssertEqual(plan.items.map(\.action), [.reduce(rate: nil, depth: 16)])

        let batch = transcoder.produce(plan, from: [
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let upload = try XCTUnwrap(batch.uploads.upload(for: plan.items[0]))
        let artefact = try probe(upload.file)

        XCTAssertEqual(artefact.codec, "flac", "lossless in, lossless out")
        XCTAssertEqual(artefact.sampleRate, 44_100)
        XCTAssertEqual(artefact.bits, 16, "§11.6's depth, at the source's rate")

        let reference = try decode(source, rate: 44_100, named: "reference.wav")
        let decoded = try decode(upload.file, rate: 44_100, named: "decoded.wav")
        XCTAssertEqual(try Data(contentsOf: reference),
                       try Data(contentsOf: decoded),
                       "the artefact decodes to exactly the PCM the first stage wrote")
    }

    /// §11.5 and §11.16: above 48 kHz is converted to 48, and 24-bit to 16. The
    /// container stays FLAC, and the artefact still decodes to the same PCM a
    /// one-shot conversion produces.
    func testTheCeilingIsFortyEightAndSixteen() throws {
        let source = try makeFLAC(rate: 96_000, depth: 24)
        let track = try track(source, devicePath: "Music/tone.flac",
                              format: .flac, rate: 96_000, depth: 24)
        let plan = plan([track])
        XCTAssertEqual(plan.items.map(\.action), [.reduce(rate: 48_000, depth: 16)])

        let batch = transcoder.produce(plan, from: [
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let upload = try XCTUnwrap(batch.uploads.upload(for: plan.items[0]))
        let artefact = try probe(upload.file)

        XCTAssertEqual(artefact.codec, "flac")
        XCTAssertEqual(artefact.sampleRate, 48_000)
        XCTAssertEqual(artefact.bits, 16)

        let reference = try decode(source, rate: 48_000, named: "reference48.wav")
        let decoded = try decode(upload.file, rate: 48_000, named: "decoded48.wav")
        XCTAssertEqual(try Data(contentsOf: reference),
                       try Data(contentsOf: decoded))
    }

    /// §7.7 names this case: "ALAC to ALAC may be downsampled (192 kHz to 44.1 kHz
    /// is allowed because it must be), but it is never lossy." The container is
    /// the source's, the ceiling is §11.16's, and the decode proof is the same.
    func testALACToALACMayBeDownsampledButStaysLossless() throws {
        let source = try makeALAC(rate: 96_000, depth: 24)
        let track = try track(source, devicePath: "Music/tone.m4a",
                              format: .alac, rate: 96_000, depth: 24)
        let plan = plan([track])
        XCTAssertEqual(plan.items.map(\.action), [.reduce(rate: 48_000, depth: 16)])

        let batch = transcoder.produce(plan, from: [
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let upload = try XCTUnwrap(batch.uploads.upload(for: plan.items[0]))
        let artefact = try probe(upload.file)

        XCTAssertEqual(artefact.codec, "alac")
        XCTAssertEqual(artefact.sampleRate, 48_000)
        XCTAssertEqual(artefact.bits, 16)

        let reference = try decode(source, rate: 48_000, named: "alac-reference.wav")
        let decoded = try decode(upload.file, rate: 48_000, named: "alac-decoded.wav")
        XCTAssertEqual(try Data(contentsOf: reference),
                       try Data(contentsOf: decoded))
    }

    /// WAV and AIFF have no encoder to lose anything in, but they still have to be
    /// rewritten at the ceiling, and their engines are different enough to be
    /// tested separately from the compressed ones.
    func testAWAVSourceIsRewrittenAsWAVAtTheCeiling() throws {
        let source = try makeWAV(rate: 96_000, depth: 24)
        let track = try track(source, devicePath: "Music/tone.wav",
                              format: .wav, rate: 96_000, depth: 24)
        let plan = plan([track])
        XCTAssertEqual(plan.items.map(\.action), [.reduce(rate: 48_000, depth: 16)])

        let batch = transcoder.produce(plan, from: [
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let upload = try XCTUnwrap(batch.uploads.upload(for: plan.items[0]))
        let artefact = try probe(upload.file)

        XCTAssertEqual(artefact.codec, "pcm_s16le")
        XCTAssertEqual(artefact.sampleRate, 48_000)
        XCTAssertEqual(artefact.bits, 16)
    }

    func testAnAIFFSourceIsRewrittenAsAIFFAtTheCeiling() throws {
        let source = try makeAIFF(rate: 96_000, depth: 24)
        let track = try track(source, devicePath: "Music/tone.aiff",
                              format: .aiff, rate: 96_000, depth: 24)
        let plan = plan([track])
        XCTAssertEqual(plan.items.map(\.action), [.reduce(rate: 48_000, depth: 16)])

        let batch = transcoder.produce(plan, from: [
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let upload = try XCTUnwrap(batch.uploads.upload(for: plan.items[0]))
        let artefact = try probe(upload.file)

        XCTAssertEqual(artefact.codec, "pcm_s16be")
        XCTAssertEqual(artefact.sampleRate, 48_000)
        XCTAssertEqual(artefact.bits, 16)
    }

    // MARK: - the policy is the document's, not the plan's

    /// §7.7 draws one line: lossless stays lossless, lossy does not. The plan's
    /// `.convert(to:)` payload is the planner's placeholder, so the policy decides
    /// from the source's own format. APE and DSD are the two refused formats that
    /// preserve their samples; everything else becomes AAC-LC.
    ///
    /// WMA is reported as an open question: the container cannot say whether the
    /// file inside is lossy or lossless, and this picks the common case.
    func testTheTargetFollowsTheSourcesLosslessness() throws {
        let hash = ContentHash(String(repeating: "a", count: 64))!
        let item = PlanItem(action: .convert(to: .alac), sourceHash: hash,
                            path: "Music/tone.m4a", bytes: nil)

        func target(_ format: AudioFormat, rate: UInt32, depth: UInt16)
            throws -> TranscodeTarget
        {
            let source = TranscodeSource(
                file: library.appendingPathComponent("unused"),
                format: format, sampleRate: rate, bitDepth: depth)
            return try XCTUnwrap(TranscodePolicy.target(for: item, from: source))
        }

        for format in [AudioFormat.ape, .dsd] {
            let lossless = try target(format, rate: 2_822_400, depth: 1)
            XCTAssertEqual(lossless.format, .alac, format.name)
            XCTAssertEqual(lossless.sampleRate, 48_000, format.name)
            XCTAssertEqual(lossless.bitDepth, 16, format.name)
            XCTAssertNil(lossless.bitrate, format.name)
        }

        for format in [AudioFormat.opus, .vorbis, .heAAC, .wma, .unknown] {
            let lossy = try target(format, rate: 44_100, depth: 16)
            XCTAssertEqual(lossy.format, .aacLC, format.name)
            XCTAssertEqual(lossy.sampleRate, 44_100, format.name)
            XCTAssertEqual(lossy.bitDepth, 16, format.name)
            XCTAssertEqual(lossy.bitrate, TranscodePolicy.aacBitrate, format.name)
        }
    }

    /// A `.reduce` never resamples upward: the device plays 44.1 natively, and an
    /// upward conversion would invent samples. It also never deepens a source.
    func testAReductionNeverUpsamplesOrDeepens() throws {
        let hash = ContentHash(String(repeating: "b", count: 64))!
        let item = PlanItem(action: .reduce(rate: 48_000, depth: 16),
                            sourceHash: hash, path: "Music/tone.flac", bytes: nil)
        let source = TranscodeSource(
            file: library.appendingPathComponent("unused"),
            format: .flac, sampleRate: 44_100, bitDepth: 16)

        let target = try XCTUnwrap(TranscodePolicy.target(for: item, from: source))
        XCTAssertEqual(target.format, .flac)
        XCTAssertEqual(target.sampleRate, 44_100)
        XCTAssertEqual(target.bitDepth, 16)
        XCTAssertNil(target.bitrate)
    }

    // MARK: - the seam

    /// `SyncUploadSource` is where the plan meets the artefact. One conversion line
    /// has an artefact and executes; the other has no source and the executor says
    /// `.notPrepared`, because from its side no artefact exists. The plan's other
    /// lines are not held hostage (§7.7).
    func testAPreparedConversionExecutesAndAnUnpreparedOneStaysNotPrepared() throws {
        let preparedSource = try makeOpus(rate: 48_000)
        let prepared = try track(preparedSource, devicePath: "Music/prepared.m4a",
                                 format: .opus, rate: 48_000, depth: 16)
        let secondSource = try makeVorbis(rate: 44_100)
        let unprepared = try track(secondSource, devicePath: "Music/unprepared.m4a",
                                   format: .vorbis, rate: 44_100, depth: 16)

        let plan = plan([prepared, unprepared])
        XCTAssertEqual(plan.items.count, 2)

        let batch = transcoder.produce(plan, from: [
            prepared.contentHash: TranscodeSource(file: preparedSource,
                                                  track: prepared),
        ])
        XCTAssertNotNil(batch.uploads.upload(for: plan.items[0]))
        XCTAssertNil(batch.uploads.upload(for: plan.items[1]))
        XCTAssertEqual(batch.failures.map(\.item), [plan.items[1]])
        XCTAssertFalse(batch.failures[0].reason.isEmpty)

        let report = SyncExecutor(volume: volume, uploads: batch.uploads)
            .execute(plan)

        XCTAssertFalse(report.isComplete)
        XCTAssertEqual(report.entries.map(\.result).count, 2)
        guard case .copied = report.entries[0].result else {
            return XCTFail("the prepared line must execute: \(report.entries[0].result)")
        }
        XCTAssertEqual(report.entries[1].result, .failed(.notPrepared))
        XCTAssertEqual(report.placed.map(\.sourceHash), [prepared.contentHash])
        XCTAssertTrue(FileManager.default.fileExists(
            atPath: volume.appendingPathComponent("Music/prepared.m4a").path))
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: volume.appendingPathComponent("Music/unprepared.m4a").path))
    }

    /// A failing conversion is reported with the engine's own sentence, and the
    /// plan's other lines still run. The failing line leaves nothing behind: the
    /// executor writes what the producer produced, and the producer produced
    /// nothing.
    func testAConversionFailureIsReportedAndTheRestRuns() throws {
        let wmaSource = try makeWMA()
        let wma = try track(wmaSource, devicePath: "Music/wma.m4a",
                            format: .wma, rate: 44_100, depth: 16)
        let opusSource = try makeOpus(rate: 48_000)
        let opus = try track(opusSource, devicePath: "Music/opus.m4a",
                             format: .opus, rate: 48_000, depth: 16)
        let plan = plan([wma, opus])

        let batch = transcoder.produce(plan, from: [
            wma.contentHash: TranscodeSource(file: wmaSource, track: wma),
            opus.contentHash: TranscodeSource(file: opusSource, track: opus),
        ])

        XCTAssertEqual(batch.failures.map(\.item), [plan.items[0]])
        XCTAssertFalse(batch.failures[0].reason.isEmpty,
                       "the engine's reason is the failure list's sentence")
        XCTAssertNotNil(batch.uploads.upload(for: plan.items[1]))

        // The failed conversion's directory is gone; only the good artefact's
        // remains, so a broken line cannot leave a half file for a later sync.
        let directories = try FileManager.default.contentsOfDirectory(
            atPath: workspace.path)
        XCTAssertEqual(directories.count, 1)

        let report = SyncExecutor(volume: volume, uploads: batch.uploads)
            .execute(plan)
        XCTAssertEqual(report.entries.map(\.result).first,
                       .failed(.notPrepared))
        guard case .copied = report.entries[1].result else {
            return XCTFail("the playable conversion must still run")
        }
        XCTAssertEqual(report.failures.count, 1)
        XCTAssertEqual(report.placed.map(\.sourceHash), [opus.contentHash])
    }

    /// A source the caller cannot point at is a failure with a reason, not a crash
    /// and not a silent skip.
    func testAMissingSourceFileIsAFailureWithAReason() throws {
        let source = try makeOpus(rate: 48_000)
        let track = try track(source, devicePath: "Music/tone.m4a",
                              format: .opus, rate: 48_000, depth: 16)
        let plan = plan([track])
        try FileManager.default.removeItem(at: source)

        let batch = transcoder.produce(plan, from: [
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        XCTAssertEqual(batch.failures.map(\.item), plan.items)
        XCTAssertFalse(batch.failures[0].reason.isEmpty)
        XCTAssertNil(batch.uploads.upload(for: plan.items[0]))

        let report = SyncExecutor(volume: volume, uploads: batch.uploads)
            .execute(plan)
        XCTAssertEqual(report.entries.map(\.result), [.failed(.notPrepared)])
    }

    /// The plan names content (§7.3), so a Mac file that changed after the scan is
    /// not the track the plan is about. A conversion's output is held to the
    /// artefact's hash and cannot notice this downstream, which makes the producer
    /// the one place that can refuse it.
    func testAChangedSourceIsNotConvertedIntoAnotherTracksIdentity() throws {
        let source = try makeOpus(rate: 48_000)
        let track = try track(source, devicePath: "Music/tone.m4a",
                              format: .opus, rate: 48_000, depth: 16)
        let plan = plan([track])

        try Data("changed after the scan".utf8).write(to: source)

        let batch = transcoder.produce(plan, from: [
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        XCTAssertEqual(batch.failures.map(\.item), plan.items)
        XCTAssertTrue(batch.failures[0].reason.contains("is not the content the plan named"),
                      batch.failures[0].reason)
        XCTAssertNil(batch.uploads.upload(for: plan.items[0]))

        let report = SyncExecutor(volume: volume, uploads: batch.uploads)
            .execute(plan)
        XCTAssertEqual(report.entries.map(\.result), [.failed(.notPrepared)])
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: volume.appendingPathComponent("Music/tone.m4a").path))
    }

    // MARK: - copies and artefacts are one map

    /// §7.7: playable files go first. The producer's work is the rewriting lines;
    /// a copy is the app's own file. `PreparedUploads.merging` puts the two maps
    /// together and the executor does not care which side an upload came from.
    func testTheProducerLeavesCopyLinesToTheApp() throws {
        let copySource = try makeFLAC(rate: 44_100, depth: 16)
        let copy = try track(copySource, devicePath: "Music/copy.flac",
                             format: .flac, rate: 44_100, depth: 16)
        let opusSource = try makeOpus(rate: 48_000)
        let opus = try track(opusSource, devicePath: "Music/converted.m4a",
                             format: .opus, rate: 48_000, depth: 16)
        let plan = plan([copy, opus])
        XCTAssertEqual(plan.items.map(\.action), [
            .copy,
            .convert(to: .alac),
        ])

        let batch = transcoder.produce(plan, from: [
            opus.contentHash: TranscodeSource(file: opusSource, track: opus),
        ])
        XCTAssertNil(batch.uploads.upload(for: plan.items[0]),
                     "a copy is not the producer's work")
        XCTAssertNotNil(batch.uploads.upload(for: plan.items[1]))

        let copies = PreparedUploads([
            copy.contentHash: SyncUpload(file: copySource,
                                         hash: copy.contentHash),
        ])
        let uploads = copies.merging(batch.uploads)

        let report = SyncExecutor(volume: volume, uploads: uploads).execute(plan)
        XCTAssertTrue(report.isComplete)
        XCTAssertEqual(report.entries.count, 2)
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(
            atPath: volume.appendingPathComponent("Music").path).count, 2)
    }

    // MARK: - the hash the executor holds the artefact to

    /// The executor's expected hash for a rewriting line is the upload's own hash
    /// (the artefact's), not the plan's source hash. Tampering with the artefact
    /// after production is what makes that visible: the write is refused and
    /// nothing is left on the volume.
    func testTheExecutorVerifiesAgainstTheArtefactsHash() throws {
        let source = try makeOpus(rate: 48_000)
        let track = try track(source, devicePath: "Music/tone.m4a",
                              format: .opus, rate: 48_000, depth: 16)
        let plan = plan([track])

        let batch = transcoder.produce(plan, from: [
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let upload = try XCTUnwrap(batch.uploads.upload(for: plan.items[0]))

        let tampered = Data("not the artefact".utf8)
        try tampered.write(to: upload.file)
        let actual = try ContentHash.of(fileAt: upload.file)

        let report = SyncExecutor(volume: volume, uploads: batch.uploads)
            .execute(plan)
        XCTAssertEqual(report.entries.map(\.result), [
            .failed(.hashMismatch(expected: upload.hash, actual: actual)),
        ])
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: volume.appendingPathComponent("Music/tone.m4a").path))
    }

    // MARK: - the workspace is temporary

    /// §7.4 refuses an unbounded cache, and an album of artefacts is a cache. The
    /// batch removes what it made; the next sync produces what it still needs.
    func testTheBatchCanBeDiscarded() throws {
        let source = try makeOpus(rate: 48_000)
        let track = try track(source, devicePath: "Music/tone.m4a",
                              format: .opus, rate: 48_000, depth: 16)
        let plan = plan([track])

        let batch = transcoder.produce(plan, from: [
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let upload = try XCTUnwrap(batch.uploads.upload(for: plan.items[0]))
        XCTAssertTrue(FileManager.default.fileExists(atPath: upload.file.path))

        batch.discard()
        XCTAssertFalse(FileManager.default.fileExists(atPath: upload.file.path))
        XCTAssertTrue(try FileManager.default.contentsOfDirectory(
            atPath: workspace.path).isEmpty)
    }
}
