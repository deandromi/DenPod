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
//   * the policy's targets are §7.7's rule and not the plan's: the plan says
//     `.convert` for every refused format, and a lossy source still comes out
//     AAC-LC;
//   * the seam is `SyncUploadSource`, asked per line: a `.convert` line with a
//     prepared artefact executes and is held to the artefact's own hash; a line
//     the producer refuses carries its sentence into `SyncReport`, the one failure
//     list; the plan's other lines still run;
//   * the workspace is temporary, so a transcoder can be discarded (§7.4's "no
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

    /// A real MP3 at a podcast rate, mono or stereo. libmp3lame is the
    /// fixture encoder only — nothing in the app encodes MP3 (afconvert
    /// cannot, which is the fact under test below).
    private func makeMP3(rate: UInt32, channels: Int, bitrate: String,
                         named name: String) throws -> URL {
        let url = library.appendingPathComponent(name)
        try ffmpeg(["-f", "lavfi",
                    "-i", "sine=frequency=440:duration=0.5:sample_rate=\(rate)",
                    "-ac", String(channels), "-c:a", "libmp3lame",
                    "-b:a", bitrate, url.path])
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
        let channels: Int
    }

    /// What the file is, in a form a test can state. ffprobe reads the headers the
    /// device's index will read, so this is a check on the artefact and not on our
    /// intention.
    private func probe(_ url: URL) throws -> Probe {
        let json = try run("/usr/bin/env",
                           ["ffprobe", "-v", "error", "-select_streams", "a:0",
                            "-show_entries",
                            "stream=codec_name,profile,sample_rate,bits_per_raw_sample,bits_per_sample,channels",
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
            bits: rawBits ?? sampleBits,
            channels: (stream["channels"] as? NSNumber)?.intValue
                ?? Int(stream["channels"] as? String ?? "") ?? 0)
    }

    /// Decode a file to the canonical PCM shape, exactly as the producer's first
    /// stage does. Used as the reference for the lossless proof.
    private func decode(_ source: URL, rate: UInt32, named name: String) throws -> URL {
        let url = sandbox.appendingPathComponent(name)
        try run("/usr/bin/afconvert",
                ["-f", "WAVE", "-d", "LEI16@\(rate)", source.path, url.path])
        return url
    }

    // MARK: - the library and the seam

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

    /// These cases exercise encoding, not capacity planning. Give unknown
    /// rewrites a zero-byte fit placeholder; the executor still verifies the
    /// artefact's real bytes and hash. The app measures real sizes before sync.
    private func executable(_ plan: SyncPlan) -> SyncPlan {
        let items = plan.items.map { item -> PlanItem in
            guard item.transfers, item.bytes == nil else { return item }
            return PlanItem(action: item.action, sourceHash: item.sourceHash,
                            path: item.path, bytes: 0, kind: item.kind)
        }
        return SyncPlan(items: items, requiredBytes: plan.requiredBytes,
                        freedBytes: plan.freedBytes, unknownSizes: 0,
                        freeBytes: plan.freeBytes, refusals: plan.refusals,
                        lyricsWarnings: plan.lyricsWarnings)
    }

    /// The producer the app composes with: the scan's file for each content hash.
    private func producer(_ sources: [ContentHash: TranscodeSource])
        -> SyncTranscoder
    {
        SyncTranscoder(workspace: workspace, library: sources)
    }

    /// The one answer this test is about. A refusal fails the test with its own
    /// sentence rather than unwrapping into a crash.
    private func upload(from source: any SyncUploadSource,
                        for item: PlanItem) throws -> SyncUpload {
        let preparation = source.preparation(for: item)
        guard case let .prepared(upload) = preparation else {
            throw NSError(domain: "TranscoderTests", code: 1,
                          userInfo: [NSLocalizedDescriptionKey:
                                     "no artefact for \(item.path): \(preparation)"])
        }
        return upload
    }

    /// A source that answers with an artefact already produced. It is keyed by the
    /// plan's path — the line — so a test can inspect the bytes and then execute
    /// them without asking the engine a second time.
    private struct LineUploads: SyncUploadSource {
        let byPath: [String: SyncUpload]

        func preparation(for item: PlanItem) -> SyncPreparation {
            guard let upload = byPath[item.path] else { return .absent }
            return .prepared(upload)
        }
    }

    private func volumeFile(_ path: String) -> URL {
        volume.appendingPathComponent(path)
    }

    private func volumeIsEmpty() throws -> Bool {
        try FileManager.default.contentsOfDirectory(
            at: volume, includingPropertiesForKeys: nil).isEmpty
    }

    // MARK: - lossy refused formats become AAC-LC

    /// §7.7: conversion happens for files the device cannot play. §11.3 refuses
    /// Opus; §11.16's ceiling is 48 kHz, which Opus already uses, so the artefact
    /// is AAC-LC at 48 kHz — and the plan, which names only `.convert`, did not
    /// decide it.
    func testOpusBecomesAACLCAtItsOwnRate() throws {
        let source = try makeOpus(rate: 48_000)
        let track = try track(source, devicePath: "Music/tone.m4a",
                              format: .opus, rate: 48_000, depth: 16)
        let plan = plan([track])

        XCTAssertEqual(plan.items.map(\.action), [.convert],
                       "the line names the work, not the target")

        let producer = producer([
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let upload = try upload(from: producer, for: plan.items[0])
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

        let report = SyncExecutor(
            volume: volume,
            uploads: LineUploads(byPath: [plan.items[0].path: upload]))
            .execute(executable(plan))
        XCTAssertTrue(report.isComplete)
        XCTAssertEqual(report.entries.map(\.result),
                       [.copied(bytes: UInt64(try Data(contentsOf: upload.file).count))])
        XCTAssertEqual(try ContentHash.of(fileAt: volumeFile("Music/tone.m4a")),
                       upload.hash)
        XCTAssertEqual(report.placed.first?.sourceHash, track.contentHash)
    }

    /// The low-rate MP3 regression, mono — the podcast speech file. At
    /// 22.05 kHz the device cannot play it (§11.5) and afconvert cannot
    /// re-encode MP3, so the plan is a `.convert` to the `.m4a`
    /// destination even though the track was built with its `.mp3` path,
    /// and the artefact is AAC-LC at 48 kHz. The bitrate is the mono cap:
    /// afconvert refuses 320 kbps mono (`!dat`, measured), so routing this
    /// file through an uncapped AAC 320 target would fail the sync again
    /// at the encoder instead of at the policy.
    func testLowRateMonoMP3BecomesAACLCAt48kMono() throws {
        let source = try makeMP3(rate: 22_050, channels: 1, bitrate: "32k",
                                 named: "episode-mono.mp3")
        let track = try track(source, devicePath: "Podcasts/episode.mp3",
                              format: .mp3, rate: 22_050, depth: 16)
        let plan = plan([track])

        XCTAssertEqual(plan.items.map(\.action), [.convert])
        XCTAssertEqual(plan.items.first?.path, "Podcasts/episode.m4a")

        let transcodeSource = TranscodeSource(file: source, track: track,
                                              channels: 1)
        let target = try XCTUnwrap(TranscodePolicy.target(
            for: plan.items[0], from: transcodeSource))
        XCTAssertEqual(target.format, .aacLC)
        XCTAssertEqual(target.sampleRate, 48_000)
        XCTAssertEqual(target.bitrate, 160_000)

        let upload = try upload(from: producer([
            track.contentHash: transcodeSource,
        ]), for: plan.items[0])
        XCTAssertEqual(upload.file.pathExtension, "m4a")
        let artefact = try probe(upload.file)
        XCTAssertEqual(artefact.codec, "aac")
        XCTAssertEqual(artefact.profile, "LC")
        XCTAssertEqual(artefact.sampleRate, 48_000)
        XCTAssertEqual(artefact.channels, 1)
    }

    /// The stereo twin at 24 kHz: same conversion, uncapped bitrate. The
    /// cap is per channel, not a lower blanket rate for every AAC file.
    func testLowRateStereoMP3BecomesAACLCAt48kStereo() throws {
        let source = try makeMP3(rate: 24_000, channels: 2, bitrate: "64k",
                                 named: "episode-stereo.mp3")
        let track = try track(source, devicePath: "Podcasts/episode.mp3",
                              format: .mp3, rate: 24_000, depth: 16)
        let plan = plan([track])

        XCTAssertEqual(plan.items.map(\.action), [.convert])
        XCTAssertEqual(plan.items.first?.path, "Podcasts/episode.m4a")

        let transcodeSource = TranscodeSource(file: source, track: track,
                                              channels: 2)
        let target = try XCTUnwrap(TranscodePolicy.target(
            for: plan.items[0], from: transcodeSource))
        XCTAssertEqual(target.format, .aacLC)
        XCTAssertEqual(target.sampleRate, 48_000)
        XCTAssertEqual(target.bitrate, 320_000)

        let upload = try upload(from: producer([
            track.contentHash: transcodeSource,
        ]), for: plan.items[0])
        XCTAssertEqual(upload.file.pathExtension, "m4a")
        let artefact = try probe(upload.file)
        XCTAssertEqual(artefact.codec, "aac")
        XCTAssertEqual(artefact.profile, "LC")
        XCTAssertEqual(artefact.sampleRate, 48_000)
        XCTAssertEqual(artefact.channels, 2)
    }

    /// §11.5: 44.1 plays natively, so a 44.1 source is not resampled to 48. The
    /// ceiling is a ceiling.
    func testVorbisStaysAtFortyFourOne() throws {
        let source = try makeVorbis(rate: 44_100)
        let track = try track(source, devicePath: "Music/tone.m4a",
                              format: .vorbis, rate: 44_100, depth: 16)
        let plan = plan([track])

        let upload = try upload(from: producer([
            track.contentHash: TranscodeSource(file: source, track: track),
        ]), for: plan.items[0])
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

        let upload = try upload(from: producer([
            track.contentHash: TranscodeSource(file: source, track: track),
        ]), for: plan.items[0])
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

        let upload = try upload(from: producer([
            track.contentHash: TranscodeSource(file: source, track: track),
        ]), for: plan.items[0])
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

        let upload = try upload(from: producer([
            track.contentHash: TranscodeSource(file: source, track: track),
        ]), for: plan.items[0])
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

        let upload = try upload(from: producer([
            track.contentHash: TranscodeSource(file: source, track: track),
        ]), for: plan.items[0])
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

        let upload = try upload(from: producer([
            track.contentHash: TranscodeSource(file: source, track: track),
        ]), for: plan.items[0])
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

        let upload = try upload(from: producer([
            track.contentHash: TranscodeSource(file: source, track: track),
        ]), for: plan.items[0])
        let artefact = try probe(upload.file)

        XCTAssertEqual(artefact.codec, "pcm_s16be")
        XCTAssertEqual(artefact.sampleRate, 48_000)
        XCTAssertEqual(artefact.bits, 16)
    }

    // MARK: - the policy is the document's, not the plan's

    /// §7.7 draws one line: lossless stays lossless, lossy does not. The plan says
    /// only `.convert`, so the policy decides from the source's own format. APE and
    /// DSD are the two refused formats that preserve their samples; everything else
    /// becomes AAC-LC.
    ///
    /// WMA is reported as an open question: the container cannot say whether the
    /// file inside is lossy or lossless, and this picks the common case.
    func testTheTargetFollowsTheSourcesLosslessness() throws {
        let hash = ContentHash(String(repeating: "a", count: 64))!
        let item = PlanItem(action: .convert, sourceHash: hash,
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

    /// §7.7's blanket switch, named on the line: a `.convertToAAC320` item's
    /// target is AAC-LC at 320 kbps in `.m4a` for every playable source —
    /// FLAC, WAV, AIFF, MP3, ALAC — never the lossless ALAC a plain
    /// `.convert` of a lossless source would have produced.
    func testBlanketAAC320TargetIsAACLC320ForPlayableSources() throws {
        let hash = ContentHash(String(repeating: "c", count: 64))!
        let item = PlanItem(action: .convertToAAC320, sourceHash: hash,
                            path: "Music/tone.m4a", bytes: nil)

        for format in [AudioFormat.flac, .wav, .aiff, .mp3, .alac, .aacLC] {
            let source = TranscodeSource(
                file: library.appendingPathComponent("unused"),
                format: format, sampleRate: 44_100, bitDepth: 24)
            let target = try XCTUnwrap(
                TranscodePolicy.target(for: item, from: source), format.name)
            XCTAssertEqual(target.format, .aacLC, format.name)
            XCTAssertEqual(target.bitrate, 320_000, format.name)
            XCTAssertEqual(target.bitrate, TranscodePolicy.aacBitrate, format.name)
            XCTAssertEqual(target.fileExtension, "m4a", format.name)
            XCTAssertEqual(target.sampleRate, 44_100, format.name)
            XCTAssertEqual(target.bitDepth, 16, format.name)
        }

        // The plain `.convert` line still follows losslessness: a FLAC
        // source becomes lossless ALAC, which is the contrast the blanket
        // line exists to override.
        let plainItem = PlanItem(action: .convert, sourceHash: hash,
                                 path: "Music/tone.m4a", bytes: nil)
        let flacSource = TranscodeSource(
            file: library.appendingPathComponent("unused"),
            format: .flac, sampleRate: 44_100, bitDepth: 16)
        let plain = try XCTUnwrap(TranscodePolicy.target(for: plainItem,
                                                         from: flacSource))
        XCTAssertEqual(plain.format, .alac)
        XCTAssertNil(plain.bitrate)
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

    /// Rates below 32 kHz have no native device path, so the target rate is
    /// normalised UP to 48 kHz for both a `.reduce` the planner named at
    /// 48 kHz and a plain `.convert` — 48 kHz preserves the source's full
    /// bandwidth instead of dropping the file to a rate the device cannot
    /// play. 32 kHz itself is native (§11.5), so it keeps its rate.
    func testSubThirtyTwoKilolhertzSourcesAreNormalisedToFortyEightKilohertz() throws {
        let hash = ContentHash(String(repeating: "e", count: 64))!
        let reduceItem = PlanItem(action: .reduce(rate: 48_000, depth: nil),
                                  sourceHash: hash, path: "Music/tone.flac",
                                  bytes: nil)
        let convertItem = PlanItem(action: .convert, sourceHash: hash,
                                   path: "Music/tone.m4a", bytes: nil)

        for rate in [UInt32(22_050), 16_000] {
            let source = TranscodeSource(
                file: library.appendingPathComponent("unused"),
                format: .flac, sampleRate: rate, bitDepth: 16)
            let reduced = try XCTUnwrap(
                TranscodePolicy.target(for: reduceItem, from: source))
            XCTAssertEqual(reduced.sampleRate, 48_000, "\(rate) reduce")
            let converted = try XCTUnwrap(
                TranscodePolicy.target(for: convertItem, from: source))
            XCTAssertEqual(converted.sampleRate, 48_000, "\(rate) convert")
        }

        // 32 kHz plays natively and is never resampled up to 48 kHz; 44.1
        // and 48 kHz keep their rates as well.
        for rate in [UInt32(32_000), 44_100, 48_000] {
            let nativeSource = TranscodeSource(
                file: library.appendingPathComponent("unused"),
                format: .flac, sampleRate: rate, bitDepth: 16)
            let native = try XCTUnwrap(
                TranscodePolicy.target(for: convertItem, from: nativeSource))
            XCTAssertEqual(native.sampleRate, rate, "\(rate) convert")
        }
        let thirtyTwo = TranscodeSource(
            file: library.appendingPathComponent("unused"),
            format: .flac, sampleRate: 32_000, bitDepth: 16)
        let reduced32 = try XCTUnwrap(
            TranscodePolicy.target(for: reduceItem, from: thirtyTwo))
        XCTAssertEqual(reduced32.sampleRate, 32_000)
    }

    /// Unsupported rates inside the 32–48 kHz band (33, 37.8 and 40 kHz) are
    /// not native: both a plain `.convert` and a `.reduce` target normalise
    /// them to 48 kHz, because the firmware only clocks 32, 44.1 and 48 kHz.
    func testUnsupportedInBandRatesNormaliseToFortyEightKilohertz() throws {
        let hash = ContentHash(String(repeating: "f", count: 64))!
        let reduceItem = PlanItem(action: .reduce(rate: 48_000, depth: nil),
                                  sourceHash: hash, path: "Music/tone.flac",
                                  bytes: nil)
        let convertItem = PlanItem(action: .convert, sourceHash: hash,
                                   path: "Music/tone.m4a", bytes: nil)

        for rate in [UInt32(33_000), 37_800, 40_000] {
            let source = TranscodeSource(
                file: library.appendingPathComponent("unused"),
                format: .flac, sampleRate: rate, bitDepth: 16)
            let reduced = try XCTUnwrap(
                TranscodePolicy.target(for: reduceItem, from: source))
            XCTAssertEqual(reduced.sampleRate, 48_000, "\(rate) reduce")
            let converted = try XCTUnwrap(
                TranscodePolicy.target(for: convertItem, from: source))
            XCTAssertEqual(converted.sampleRate, 48_000, "\(rate) convert")
        }
    }

    // MARK: - the seam

    /// §7.7's failure list is one list. The producer's own sentence is the reason a
    /// line could not be written, so it must arrive in `SyncReport`: a report that
    /// says only `.notPrepared` makes the app keep a second list keyed by content
    /// and join the two, which is the split this seam ends.
    func testAProducersRefusalReachesTheReportWithItsReason() throws {
        let source = try makeOpus(rate: 48_000)
        let track = try track(source, devicePath: "Music/tone.m4a",
                              format: .opus, rate: 48_000, depth: 16)
        let plan = plan([track])

        try Data("changed after the scan".utf8).write(to: source)

        let report = SyncExecutor(
            volume: volume,
            uploads: producer([
                track.contentHash: TranscodeSource(file: source, track: track),
            ])).execute(executable(plan))

        guard case let .failed(.notPrepared(reason)) = report.entries[0].result else {
            return XCTFail("the line must be reported as not prepared: "
                + "\(report.entries[0].result)")
        }
        XCTAssertNotNil(reason, "the producer's refusal must reach the report")
        XCTAssertTrue(reason?.contains("is not the content the plan named") == true,
                      reason ?? "no reason")
        XCTAssertEqual(report.failures.count, 1)
        XCTAssertTrue(try volumeIsEmpty())
    }

    /// The silent tie-break this seam removes: one content hash, one `.copy` line
    /// and one `.convert` line. The copy is the app's file and the artefact is the
    /// other line's; a hash-keyed merge cannot tell them apart and lets the
    /// produced bytes win the copy's path.
    func testACopyLineWritesTheAppsFileAndNotTheProducersArtefact() throws {
        let source = try makeOpus(rate: 48_000)
        let track = try track(source, devicePath: "Music/copy.opus",
                              format: .opus, rate: 48_000, depth: 16)
        let copyItem = PlanItem(action: .copy, sourceHash: track.contentHash,
                                path: "Music/copy.opus", bytes: track.bytes)
        let convertItem = PlanItem(action: .convert,
                                   sourceHash: track.contentHash,
                                   path: "Music/converted.m4a", bytes: nil)
        let plan = SyncPlan(items: [copyItem, convertItem],
                            requiredBytes: track.bytes, freedBytes: 0,
                            unknownSizes: 1, freeBytes: 1_000_000)

        let producer = producer([
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let copies = PreparedUploads([
            track.contentHash: SyncUpload(file: source, hash: track.contentHash),
        ])
        let uploads = ComposedUploads(copies: copies, rewrites: producer)

        // The producer knows its side: a copy is not its work. Which side answers
        // the rewrite is `ComposedUploads`' decision, not a lookup in the map.
        XCTAssertEqual(producer.preparation(for: copyItem), .absent,
                       "the producer does not answer for a copy")

        let report = SyncExecutor(volume: volume, uploads: uploads).execute(executable(plan))

        XCTAssertEqual(report.entries.map(\.succeeded), [true, true])
        XCTAssertEqual(try Data(contentsOf: volumeFile(copyItem.path)),
                       try Data(contentsOf: source),
                       "a copy is the app's file; the artefact belongs to the other line")
        XCTAssertNotEqual(try Data(contentsOf: volumeFile(convertItem.path)),
                          try Data(contentsOf: source),
                          "the conversion is the producer's artefact")
    }

    /// The producer answers per line, not per content hash: two lines that name
    /// the same content each get their own artefact, so a line's failure or its
    /// path cannot be decided by whichever line was asked first.
    func testTwoRewriteLinesOfOneContentGetTwoArtefacts() throws {
        let source = try makeOpus(rate: 48_000)
        let track = try track(source, devicePath: "Music/one.m4a",
                              format: .opus, rate: 48_000, depth: 16)
        let one = PlanItem(action: .convert,
                           sourceHash: track.contentHash,
                           path: "Music/one.m4a", bytes: nil)
        let two = PlanItem(action: .convert,
                           sourceHash: track.contentHash,
                           path: "Music/two.m4a", bytes: nil)

        let producer = producer([
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let first = try upload(from: producer, for: one)
        let second = try upload(from: producer, for: two)

        XCTAssertNotEqual(first.file, second.file,
                          "a line names its own artefact; content is not the key")
    }

    /// A target the engine cannot encode has no extension to invent. "m4a" for a
    /// Vorbis target is a name for a file the next stage refuses to write, and a
    /// temporary artefact that lies about itself is the one thing
    /// `TranscodeTarget.fileExtension` exists to prevent.
    func testATargetWithNoEncoderRefusesRatherThanInventingAnExtension() {
        let target = TranscodeTarget(format: .vorbis, sampleRate: 44_100,
                                     bitDepth: 16)
        XCTAssertNil(target.fileExtension,
                     "m4a is not a name for a container the engine cannot write")
    }

    /// One conversion line has a source and executes; the other has none in the
    /// scan's map, and the producer refuses it by name. The plan's other lines are
    /// not held hostage (§7.7), and the refusal arrives in the report rather than
    /// in a second list.
    func testAPreparedConversionExecutesAndAnUnpreparedOneIsRefused() throws {
        let preparedSource = try makeOpus(rate: 48_000)
        let prepared = try track(preparedSource, devicePath: "Music/prepared.m4a",
                                 format: .opus, rate: 48_000, depth: 16)
        let secondSource = try makeVorbis(rate: 44_100)
        let unprepared = try track(secondSource, devicePath: "Music/unprepared.m4a",
                                   format: .vorbis, rate: 44_100, depth: 16)

        let plan = plan([prepared, unprepared])
        XCTAssertEqual(plan.items.count, 2)

        let report = SyncExecutor(
            volume: volume,
            uploads: producer([
                prepared.contentHash: TranscodeSource(file: preparedSource,
                                                      track: prepared),
            ])).execute(executable(plan))

        XCTAssertFalse(report.isComplete)
        XCTAssertEqual(report.entries.map(\.result).count, 2)
        guard case .copied = report.entries[0].result else {
            return XCTFail("the prepared line must execute: \(report.entries[0].result)")
        }
        guard case let .failed(.notPrepared(reason)) = report.entries[1].result else {
            return XCTFail("the unprepared line must be refused: "
                + "\(report.entries[1].result)")
        }
        XCTAssertEqual(reason, "no Mac file was supplied for Music/unprepared.m4a")
        XCTAssertEqual(report.placed.map(\.sourceHash), [prepared.contentHash])
        XCTAssertTrue(FileManager.default.fileExists(
            atPath: volumeFile("Music/prepared.m4a").path))
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: volumeFile("Music/unprepared.m4a").path))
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

        let report = SyncExecutor(
            volume: volume,
            uploads: producer([
                wma.contentHash: TranscodeSource(file: wmaSource, track: wma),
                opus.contentHash: TranscodeSource(file: opusSource, track: opus),
            ])).execute(executable(plan))

        XCTAssertEqual(report.entries.count, 2)
        guard case let .failed(.notPrepared(reason)) = report.entries[0].result else {
            return XCTFail("the WMA line must fail: \(report.entries[0].result)")
        }
        XCTAssertFalse(reason?.isEmpty ?? true,
                       "the engine's reason is the failure list's sentence")
        guard case .copied = report.entries[1].result else {
            return XCTFail("the playable conversion must still run")
        }
        XCTAssertEqual(report.failures.count, 1)
        XCTAssertEqual(report.placed.map(\.sourceHash), [opus.contentHash])

        // The failed conversion's directory is gone; only the good artefact's
        // remains, so a broken line cannot leave a half file for a later sync.
        let directories = try FileManager.default.contentsOfDirectory(
            atPath: workspace.path)
        XCTAssertEqual(directories.count, 1)
    }

    /// A source the caller cannot point at is a failure with a reason, not a crash
    /// and not a silent skip.
    func testAMissingSourceFileIsAFailureWithAReason() throws {
        let source = try makeOpus(rate: 48_000)
        let track = try track(source, devicePath: "Music/tone.m4a",
                              format: .opus, rate: 48_000, depth: 16)
        let plan = plan([track])
        let producer = producer([
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        try FileManager.default.removeItem(at: source)

        let report = SyncExecutor(volume: volume, uploads: producer).execute(executable(plan))

        guard case let .failed(.notPrepared(reason)) = report.entries[0].result else {
            return XCTFail("the line must be reported as not prepared: "
                + "\(report.entries[0].result)")
        }
        XCTAssertFalse(reason?.isEmpty ?? true)
        XCTAssertTrue(try volumeIsEmpty())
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

        let report = SyncExecutor(
            volume: volume,
            uploads: producer([
                track.contentHash: TranscodeSource(file: source, track: track),
            ])).execute(executable(plan))

        guard case let .failed(.notPrepared(reason)) = report.entries[0].result else {
            return XCTFail("the line must be reported as not prepared: "
                + "\(report.entries[0].result)")
        }
        XCTAssertTrue(reason?.contains("is not the content the plan named") == true,
                      reason ?? "no reason")
        XCTAssertTrue(try volumeIsEmpty())
    }

    // MARK: - copies and artefacts, composed by line

    /// §7.7: playable files go first. The producer's work is the rewriting lines;
    /// a copy is the app's own file. `ComposedUploads` gives each line to its owner
    /// and asks neither side for the other's line.
    func testTheAppComposesCopiesAndArtefactsByLine() throws {
        let copySource = try makeFLAC(rate: 44_100, depth: 16)
        let copy = try track(copySource, devicePath: "Music/copy.flac",
                             format: .flac, rate: 44_100, depth: 16)
        let opusSource = try makeOpus(rate: 48_000)
        let opus = try track(opusSource, devicePath: "Music/converted.m4a",
                             format: .opus, rate: 48_000, depth: 16)
        let plan = plan([copy, opus])
        XCTAssertEqual(plan.items.map(\.action), [.copy, .convert])

        let producer = producer([
            opus.contentHash: TranscodeSource(file: opusSource, track: opus),
        ])
        let copies = PreparedUploads([
            copy.contentHash: SyncUpload(file: copySource, hash: copy.contentHash),
        ])
        let uploads = ComposedUploads(copies: copies, rewrites: producer)

        let report = SyncExecutor(volume: volume, uploads: uploads).execute(executable(plan))

        XCTAssertTrue(report.isComplete)
        XCTAssertEqual(report.entries.count, 2)
        XCTAssertEqual(try Data(contentsOf: volumeFile(copy.path)),
                       try Data(contentsOf: copySource))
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

        let producer = producer([
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let upload = try upload(from: producer, for: plan.items[0])

        let tampered = Data("not the artefact".utf8)
        try tampered.write(to: upload.file)
        let actual = try ContentHash.of(fileAt: upload.file)

        let report = SyncExecutor(
            volume: volume,
            uploads: LineUploads(byPath: [plan.items[0].path: upload]))
            .execute(executable(plan))
        XCTAssertEqual(report.entries.map(\.result), [
            .failed(.hashMismatch(expected: upload.hash, actual: actual)),
        ])
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: volumeFile("Music/tone.m4a").path))
    }

    // MARK: - the workspace is temporary

    /// §7.4 refuses an unbounded cache, and an album of artefacts is a cache. The
    /// transcoder removes what it made; the next sync produces what it still needs.
    func testTheTranscoderCanBeDiscarded() throws {
        let source = try makeOpus(rate: 48_000)
        let track = try track(source, devicePath: "Music/tone.m4a",
                              format: .opus, rate: 48_000, depth: 16)
        let plan = plan([track])

        let producer = producer([
            track.contentHash: TranscodeSource(file: source, track: track),
        ])
        let upload = try upload(from: producer, for: plan.items[0])
        XCTAssertTrue(FileManager.default.fileExists(atPath: upload.file.path))

        producer.discard()
        XCTAssertFalse(FileManager.default.fileExists(atPath: upload.file.path))
        XCTAssertTrue(try FileManager.default.contentsOfDirectory(
            atPath: workspace.path).isEmpty)
    }
}
