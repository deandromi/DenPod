import AVFoundation
import XCTest
@testable import DenPodCompanion

final class LibraryArchaeologyTests: XCTestCase {

    // MARK: - helpers

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func makeTrack(_ id: Int,
                           path: String? = nil,
                           title: String? = nil,
                           artist: String? = "Artist",
                           album: String? = "Album",
                           trackNumber: Int? = nil,
                           discNumber: Int? = nil,
                           discTotal: Int? = nil,
                           durationMS: Int? = nil,
                           sampleRateHz: UInt32? = 44_100,
                           coverHash: ContentHash? = nil,
                           sonicDNA: SonicDNA? = nil,
                           fileURL: URL? = nil) -> ArchaeologyTrackInput {
        ArchaeologyTrackInput(
            contentHash: hash(id),
            path: path ?? String(format: "Music/%03d.flac", id),
            title: title ?? "Track \(id)",
            artist: artist,
            album: album,
            trackNumber: trackNumber,
            discNumber: discNumber,
            discTotal: discTotal,
            durationMS: durationMS,
            sampleRateHz: sampleRateHz,
            coverHash: coverHash,
            sonicDNA: sonicDNA,
            fileURL: fileURL)
    }

    private func makeDNA(hash: UInt64 = 1,
                         bands: [UInt8] = [10, 20, 30, 40, 50, 60, 70, 80],
                         energy: UInt8 = 100,
                         dynamics: UInt8 = 100,
                         bpm: UInt8 = 120,
                         pulse: UInt8 = 100) -> SonicDNA {
        SonicDNA(hash: hash,
                 waveform: [UInt8](repeating: 0, count: 74),
                 bands: bands,
                 energy: energy,
                 dynamics: dynamics,
                 bpm: bpm,
                 pulse: pulse)
    }

    private func makeTemporaryDirectory() throws -> URL {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("LibraryArchaeologyTests-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        return directory
    }

    private func writeWAV(at url: URL,
                          sampleRate: Double,
                          frames: Int,
                          generator: (Int, Int) -> Float) throws {
        guard let format = AVAudioFormat(standardFormatWithSampleRate: sampleRate,
                                         channels: 2),
              let buffer = AVAudioPCMBuffer(pcmFormat: format,
                                            frameCapacity: AVAudioFrameCount(frames)) else {
            XCTFail("Could not create test audio format")
            return
        }
        buffer.frameLength = AVAudioFrameCount(frames)
        guard let channels = buffer.floatChannelData else {
            XCTFail("Could not create test audio buffer")
            return
        }
        for frame in 0..<frames {
            let left = generator(frame, 0)
            let right = generator(frame, 1)
            channels[0][frame] = left
            channels[1][frame] = right
        }
        let file = try AVAudioFile(forWriting: url, settings: format.settings)
        try file.write(from: buffer)
    }

    /// Many tones spread below 12 kHz, with nothing above that band: the
    /// spectral signature of a band-limited or upsampled recording.
    private func bandLimitedGenerator(sampleRate: Double) -> (Int, Int) -> Float {
        let frequencies = stride(from: 400.0, through: 12_000.0, by: 800.0).map { $0 }
        let phases = frequencies.enumerated().map { Double($0.offset) * 0.7 }
        return { frame, channel in
            let time = Double(frame) / sampleRate
            var value = 0.0
            for (index, frequency) in frequencies.enumerated() {
                value += sin(2 * .pi * frequency * time + phases[index] + Double(channel) * 0.3)
            }
            return Float(value / Double(frequencies.count) * 0.8)
        }
    }

    /// Deterministic white noise with energy all the way to Nyquist.
    private func fullBandSample(_ frame: Int, _ channel: Int) -> Float {
        var value = UInt64(bitPattern: Int64(frame)) &* 0x9E37_79B9_7F4A_7C15
        value &+= UInt64(channel) &* 0xBF58_476D_1CE4_E5B9
        value ^= value >> 30
        value &*= 0xBF58_476D_1CE4_E5B9
        value ^= value >> 27
        value &*= 0x94D0_49BB_1331_11EB
        value ^= value >> 31
        let unit = Double(value >> 11) / Double(UInt64(1) << 53)
        return Float((unit - 0.5) * 2.0 * 0.35)
    }

    private func findings(in report: ArchaeologyReport,
                          category: ArchaeologyCategory) -> [ArchaeologyFinding] {
        report.findings.filter { $0.category == category }
    }

    // MARK: - report model and categories

    func testEmptyLibraryProducesCleanCompleteReport() {
        let report = LibraryArchaeology.scan([])
        XCTAssertEqual(report.scannedTrackCount, 0)
        XCTAssertTrue(report.findings.isEmpty)
        XCTAssertEqual(report.countsByCategory.count, ArchaeologyCategory.allCases.count)
        for category in ArchaeologyCategory.allCases {
            XCTAssertEqual(report.countsByCategory[category], 0)
        }
        XCTAssertTrue(report.summaryText.contains("0 tracks"))
        XCTAssertTrue(report.summaryText.contains("No issues found"))
    }

    func testCategoryAndSeverityShape() {
        XCTAssertEqual(ArchaeologyCategory.allCases.count, 7)
        XCTAssertEqual(ArchaeologyCategory.missingTracks.rawValue, "missingTracks")
        XCTAssertEqual(ArchaeologyCategory.damagedAudio.rawValue, "damagedAudio")
        XCTAssertLessThan(ArchaeologySeverity.info, .warning)
        XCTAssertLessThan(ArchaeologySeverity.warning, .critical)
        XCTAssertEqual([ArchaeologySeverity.critical, .info, .warning].sorted(),
                       [.info, .warning, .critical])
        for category in ArchaeologyCategory.allCases {
            XCTAssertFalse(category.displayName.isEmpty)
        }
    }

    // MARK: - missing tracks

    func testMissingTracksDetectedPerDisc() {
        let tracks = [
            makeTrack(1, album: "Hole", trackNumber: 1, discNumber: 1),
            makeTrack(2, album: "Hole", trackNumber: 2, discNumber: 1),
            makeTrack(3, album: "Hole", trackNumber: 4, discNumber: 1),
            makeTrack(4, album: "Two Discs", trackNumber: 1, discNumber: 1),
            makeTrack(5, album: "Two Discs", trackNumber: 2, discNumber: 1),
            makeTrack(6, album: "Two Discs", trackNumber: 1, discNumber: 2),
            makeTrack(7, album: "Two Discs", trackNumber: 3, discNumber: 2),
            makeTrack(8, album: "Complete", trackNumber: 1, discNumber: 1),
            makeTrack(9, album: "Complete", trackNumber: 2, discNumber: 1),
        ]

        let report = LibraryArchaeology.scan(tracks)
        let missing = findings(in: report, category: .missingTracks)
        XCTAssertEqual(missing.count, 2)

        let hole = missing.first { $0.explanation.contains("Hole") }
        XCTAssertNotNil(hole)
        XCTAssertTrue(hole?.explanation.contains("track 3") ?? false)
        XCTAssertEqual(hole?.affectedPaths.sorted(), ["Music/001.flac", "Music/002.flac", "Music/003.flac"])
        XCTAssertEqual(Set(hole?.affectedHashes ?? []), Set([hash(1), hash(2), hash(3)]))

        let twoDiscs = missing.first { $0.explanation.contains("Two Discs") }
        XCTAssertNotNil(twoDiscs)
        XCTAssertTrue(twoDiscs?.explanation.contains("disc 2") ?? false)
        XCTAssertTrue(twoDiscs?.explanation.contains("track 2") ?? false)
    }

    func testMissingTracksSkipsUnnumberedAndUntitledAlbums() {
        let tracks = [
            makeTrack(1, album: nil, trackNumber: 2),
            makeTrack(2, album: nil, trackNumber: 4),
            makeTrack(3, album: "No Numbers"),
            makeTrack(4, album: "No Numbers"),
        ]
        let report = LibraryArchaeology.scan(tracks)
        XCTAssertEqual(report.countsByCategory[.missingTracks], 0)
    }

    // MARK: - inconsistent disc numbering

    func testInconsistentDiscNumberingDetectsMixedGapsAndExcess() {
        let tracks = [
            // Mixed presence: one track has a disc number, one does not.
            makeTrack(1, album: "Mixed", trackNumber: 1, discNumber: 1),
            makeTrack(2, album: "Mixed", trackNumber: 2, discNumber: nil),
            // Gap: disc 1 and disc 3, no disc 2.
            makeTrack(3, album: "Gap", trackNumber: 1, discNumber: 1, discTotal: 3),
            makeTrack(4, album: "Gap", trackNumber: 1, discNumber: 3, discTotal: 3),
            // Excess: disc 2 when only one disc is declared.
            makeTrack(5, album: "Excess", trackNumber: 1, discNumber: 2, discTotal: 1),
            // Clean two-disc album.
            makeTrack(6, album: "Clean", trackNumber: 1, discNumber: 1, discTotal: 2),
            makeTrack(7, album: "Clean", trackNumber: 1, discNumber: 2, discTotal: 2),
        ]

        let report = LibraryArchaeology.scan(tracks)
        let discFindings = findings(in: report, category: .inconsistentDiscNumbering)
        XCTAssertEqual(discFindings.count, 3)

        let mixed = discFindings.first { $0.explanation.contains("Mixed") }
        XCTAssertNotNil(mixed)
        XCTAssertTrue(mixed?.explanation.contains("others do not") ?? false)

        let gap = discFindings.first { $0.explanation.contains("Gap") }
        XCTAssertNotNil(gap)
        XCTAssertTrue(gap?.explanation.contains("Disc 2 is missing") ?? false)

        let excess = discFindings.first { $0.explanation.contains("Excess") }
        XCTAssertNotNil(excess)
        XCTAssertTrue(excess?.explanation.contains("exceeds") ?? false)
        XCTAssertEqual(excess?.affectedPaths, ["Music/005.flac"])
    }

    func testConsistentDiscNumberingProducesNoFinding() {
        let tracks = [
            makeTrack(1, album: "Consistent", trackNumber: 1, discNumber: 1, discTotal: 2),
            makeTrack(2, album: "Consistent", trackNumber: 2, discNumber: 1, discTotal: 2),
            makeTrack(3, album: "Consistent", trackNumber: 1, discNumber: 2, discTotal: 2),
            makeTrack(4, album: "No Disc Tag", trackNumber: 1, discNumber: nil),
            makeTrack(5, album: "No Disc Tag", trackNumber: 2, discNumber: nil),
        ]
        let report = LibraryArchaeology.scan(tracks)
        XCTAssertEqual(report.countsByCategory[.inconsistentDiscNumbering], 0)
    }

    // MARK: - mismatched covers

    func testMismatchedCoversWithinAlbum() {
        let tracks = [
            makeTrack(1, album: "Mixed Covers", coverHash: hash(101)),
            makeTrack(2, album: "Mixed Covers", coverHash: hash(102)),
            makeTrack(3, album: "Mixed Covers", coverHash: nil),
            makeTrack(4, album: "Same Cover", coverHash: hash(200)),
            makeTrack(5, album: "Same Cover", coverHash: hash(200)),
            makeTrack(6, album: "Same Cover", coverHash: nil),
            makeTrack(7, album: "Another Album", coverHash: hash(300)),
        ]

        let report = LibraryArchaeology.scan(tracks)
        let coverFindings = findings(in: report, category: .mismatchedCovers)
        XCTAssertEqual(coverFindings.count, 1)
        let finding = coverFindings[0]
        XCTAssertTrue(finding.explanation.contains("Mixed Covers"))
        XCTAssertTrue(finding.explanation.contains("2 different cover"))
        XCTAssertEqual(finding.affectedPaths, ["Music/001.flac", "Music/002.flac"])
        XCTAssertEqual(Set(finding.affectedHashes), Set([hash(1), hash(2)]))
    }

    // MARK: - duplicate recordings

    func testDuplicateRecordingsUnderDifferentNames() {
        let first = makeTrack(1,
                              title: "Original Title",
                              artist: "Artist A",
                              album: "Album A",
                              durationMS: 200_000,
                              sonicDNA: makeDNA(hash: 1, dynamics: 100))
        let second = makeTrack(2,
                               title: "Renamed Copy",
                               artist: "Artist B",
                               album: "Album B",
                               durationMS: 202_500,
                               sonicDNA: makeDNA(hash: 2, dynamics: 108))
        let third = makeTrack(3,
                              title: "Different Recording",
                              artist: "Artist C",
                              album: "Album C",
                              durationMS: 230_000,
                              sonicDNA: makeDNA(hash: 3,
                                                bands: [200, 200, 200, 200, 200, 200, 200, 200],
                                                dynamics: 200))
        let report = LibraryArchaeology.scan([first, second, third])
        let duplicates = findings(in: report, category: .duplicateRecordings)
        XCTAssertEqual(duplicates.count, 1)
        let finding = duplicates[0]
        XCTAssertTrue(finding.title.contains("Original Title"))
        XCTAssertTrue(finding.title.contains("Renamed Copy"))
        XCTAssertEqual(finding.affectedPaths, ["Music/001.flac", "Music/002.flac"])
        XCTAssertEqual(Set(finding.affectedHashes), Set([hash(1), hash(2)]))
    }

    func testDuplicateRecordingsRequiresDifferentNamesAndThresholds() {
        let base = makeDNA(hash: 1, dynamics: 100)

        // Same title and album: not a duplicate under a different name.
        let sameMetadata = [
            makeTrack(1, title: "Song", album: "Album", durationMS: 200_000, sonicDNA: base),
            makeTrack(2, title: "Song", album: "Album", durationMS: 200_100, sonicDNA: makeDNA(hash: 2, dynamics: 104)),
        ]
        XCTAssertEqual(LibraryArchaeology.scan(sameMetadata).countsByCategory[.duplicateRecordings], 0)

        // Duration differs by more than 3000 ms.
        let farInTime = [
            makeTrack(1, title: "One", album: "A", durationMS: 200_000, sonicDNA: base),
            makeTrack(2, title: "Two", album: "B", durationMS: 203_001, sonicDNA: makeDNA(hash: 2, dynamics: 104)),
        ]
        XCTAssertEqual(LibraryArchaeology.scan(farInTime).countsByCategory[.duplicateRecordings], 0)

        // Dynamics differ by 18 or more.
        let differentDynamics = [
            makeTrack(1, title: "One", album: "A", durationMS: 200_000, sonicDNA: base),
            makeTrack(2, title: "Two", album: "B", durationMS: 200_000, sonicDNA: makeDNA(hash: 2, dynamics: 118)),
        ]
        XCTAssertEqual(LibraryArchaeology.scan(differentDynamics).countsByCategory[.duplicateRecordings], 0)

        // Spectral profile is too distant.
        let differentSpectrum = [
            makeTrack(1, title: "One", album: "A", durationMS: 200_000, sonicDNA: base),
            makeTrack(2, title: "Two", album: "B", durationMS: 200_000,
                      sonicDNA: makeDNA(hash: 2, bands: [100, 100, 100, 100, 100, 100, 100, 100], dynamics: 104)),
        ]
        XCTAssertEqual(LibraryArchaeology.scan(differentSpectrum).countsByCategory[.duplicateRecordings], 0)
    }

    // MARK: - distinct masterings

    func testDistinctMasteringsSameTitleAndArtist() {
        let original = makeTrack(1,
                                 title: "Café Song",
                                 artist: "The Band",
                                 album: "Original Master",
                                 durationMS: 210_000,
                                 sonicDNA: makeDNA(hash: 1, dynamics: 40))
        let remaster = makeTrack(2,
                                 title: "cafe song",
                                 artist: "the band",
                                 album: "Loudness War Remaster",
                                 durationMS: 210_500,
                                 sonicDNA: makeDNA(hash: 2, dynamics: 120))

        let report = LibraryArchaeology.scan([original, remaster])
        let masterings = findings(in: report, category: .distinctMasterings)
        XCTAssertEqual(masterings.count, 1)
        XCTAssertEqual(masterings[0].severity, .info)
        XCTAssertTrue(masterings[0].explanation.contains("dynamics measurements differ by 80"))
        XCTAssertEqual(masterings[0].affectedPaths, ["Music/001.flac", "Music/002.flac"])
        XCTAssertEqual(report.countsByCategory[.duplicateRecordings], 0)
    }

    func testDistinctMasteringsBySpectralProfileWithDifferentTitles() {
        let first = makeTrack(1,
                              title: "Radio Mix",
                              artist: "Artist One",
                              album: "Single",
                              durationMS: 190_000,
                              sonicDNA: makeDNA(hash: 1, dynamics: 60))
        let second = makeTrack(2,
                               title: "Club Mix",
                               artist: "Artist Two",
                               album: "Remix EP",
                               durationMS: 192_000,
                               sonicDNA: makeDNA(hash: 2, dynamics: 100))

        let report = LibraryArchaeology.scan([first, second])
        XCTAssertEqual(report.countsByCategory[.distinctMasterings], 1)
        XCTAssertEqual(report.countsByCategory[.duplicateRecordings], 0)
    }

    func testDistinctMasteringsDynamicsBoundaryAndMissingDNA() {
        // Difference 27 is below the threshold.
        let below = [
            makeTrack(1, title: "Track", artist: "Artist", album: "A",
                      durationMS: 100_000, sonicDNA: makeDNA(hash: 1, dynamics: 50)),
            makeTrack(2, title: "Track", artist: "Artist", album: "B",
                      durationMS: 100_000, sonicDNA: makeDNA(hash: 2, dynamics: 77)),
        ]
        XCTAssertEqual(LibraryArchaeology.scan(below).countsByCategory[.distinctMasterings], 0)

        // Difference exactly 28 meets the threshold.
        let boundary = [
            makeTrack(1, title: "Track", artist: "Artist", album: "A",
                      durationMS: 100_000, sonicDNA: makeDNA(hash: 1, dynamics: 50)),
            makeTrack(2, title: "Track", artist: "Artist", album: "B",
                      durationMS: 100_000, sonicDNA: makeDNA(hash: 2, dynamics: 78)),
        ]
        XCTAssertEqual(LibraryArchaeology.scan(boundary).countsByCategory[.distinctMasterings], 1)

        // Without Sonic DNA there is no mastering evidence.
        let noDNA = [
            makeTrack(1, title: "Track", artist: "Artist", album: "A", durationMS: 100_000),
            makeTrack(2, title: "Track", artist: "Artist", album: "B", durationMS: 100_000),
        ]
        XCTAssertEqual(LibraryArchaeology.scan(noDNA).countsByCategory[.distinctMasterings], 0)
    }

    // MARK: - suspected upsampling

    func testSuspectedUpsamplingInHighResolutionBandLimitedFixture() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("upsampled.wav")
        try writeWAV(at: url,
                     sampleRate: 96_000,
                     frames: 24_000,
                     generator: bandLimitedGenerator(sampleRate: 96_000))

        let before = try ContentHash.of(fileAt: url)
        let track = makeTrack(1,
                              path: "Music/upsampled.wav",
                              title: "Upsampled",
                              sampleRateHz: 96_000,
                              fileURL: url)
        let report = LibraryArchaeology.scan([track], checkAudioFiles: true)

        XCTAssertEqual(report.countsByCategory[.suspectedUpsampling], 1)
        XCTAssertEqual(report.countsByCategory[.damagedAudio], 0)
        let finding = findings(in: report, category: .suspectedUpsampling)[0]
        XCTAssertEqual(finding.severity, .warning)
        XCTAssertEqual(finding.affectedPaths, ["Music/upsampled.wav"])
        XCTAssertEqual(finding.affectedHashes, [hash(1)])
        XCTAssertTrue(finding.explanation.contains("96000 Hz"))
        XCTAssertTrue(finding.explanation.contains("20000 Hz"))
        XCTAssertEqual(try ContentHash.of(fileAt: url), before)
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(atPath: directory.path),
                       ["upsampled.wav"])
    }

    func testFullBandHighResolutionFixtureIsNotFlagged() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("native96.wav")
        try writeWAV(at: url,
                     sampleRate: 96_000,
                     frames: 24_000,
                     generator: { frame, channel in self.fullBandSample(frame, channel) })

        let track = makeTrack(1,
                              path: "Music/native96.wav",
                              title: "Native 96",
                              sampleRateHz: 96_000,
                              fileURL: url)
        let report = LibraryArchaeology.scan([track], checkAudioFiles: true)
        XCTAssertEqual(report.countsByCategory[.suspectedUpsampling], 0)
        XCTAssertEqual(report.countsByCategory[.damagedAudio], 0)
        XCTAssertTrue(report.findings.isEmpty)
    }

    func testLosslessLowRateBrickwallFlaggedButFullBandClean() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let lowpassURL = directory.appendingPathComponent("transcoded.wav")
        let fullURL = directory.appendingPathComponent("native48.wav")
        try writeWAV(at: lowpassURL,
                     sampleRate: 48_000,
                     frames: 12_000,
                     generator: bandLimitedGenerator(sampleRate: 48_000))
        try writeWAV(at: fullURL,
                     sampleRate: 48_000,
                     frames: 12_000,
                     generator: { frame, channel in self.fullBandSample(frame, channel) })

        let transcoded = makeTrack(1,
                                   path: "Music/transcoded.wav",
                                   title: "Transcoded",
                                   sampleRateHz: 48_000,
                                   fileURL: lowpassURL)
        let native = makeTrack(2,
                               path: "Music/native48.wav",
                               title: "Native 48",
                               sampleRateHz: 48_000,
                               fileURL: fullURL)

        let transcodeReport = LibraryArchaeology.scan([transcoded], checkAudioFiles: true)
        XCTAssertEqual(transcodeReport.countsByCategory[.suspectedUpsampling], 1)
        XCTAssertTrue(transcodeReport.findings[0].explanation.contains("16000 Hz"))

        let nativeReport = LibraryArchaeology.scan([native], checkAudioFiles: true)
        XCTAssertEqual(nativeReport.countsByCategory[.suspectedUpsampling], 0)
        XCTAssertEqual(nativeReport.countsByCategory[.damagedAudio], 0)
    }

    func testAudioChecksDisabledSkipsAudioAnalysis() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let url = directory.appendingPathComponent("upsampled.wav")
        try writeWAV(at: url,
                     sampleRate: 96_000,
                     frames: 24_000,
                     generator: bandLimitedGenerator(sampleRate: 96_000))
        let damagedURL = directory.appendingPathComponent("broken.wav")
        try Data("not audio".utf8).write(to: damagedURL)

        let tracks = [
            makeTrack(1, path: "Music/upsampled.wav", fileURL: url),
            makeTrack(2, path: "Music/broken.wav", fileURL: damagedURL),
        ]
        let report = LibraryArchaeology.scan(tracks, checkAudioFiles: false)
        XCTAssertEqual(report.countsByCategory[.suspectedUpsampling], 0)
        XCTAssertEqual(report.countsByCategory[.damagedAudio], 0)
        XCTAssertTrue(report.findings.isEmpty)
    }

    // MARK: - damaged audio

    func testDamagedAudioFixtureReportedCriticalAndUntouched() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let badURL = directory.appendingPathComponent("broken.wav")
        let emptyURL = directory.appendingPathComponent("empty.wav")
        let missingURL = directory.appendingPathComponent("missing.wav")
        let badBytes = Data("this is not a wav file".utf8)
        try badBytes.write(to: badURL)
        try Data().write(to: emptyURL)

        let tracks = [
            makeTrack(1, path: "Music/broken.wav", fileURL: badURL),
            makeTrack(2, path: "Music/empty.wav", fileURL: emptyURL),
            makeTrack(3, path: "Music/missing.wav", fileURL: missingURL),
        ]
        let report = LibraryArchaeology.scan(tracks, checkAudioFiles: true)
        let damaged = findings(in: report, category: .damagedAudio)
        XCTAssertEqual(damaged.count, 3)
        XCTAssertTrue(damaged.allSatisfy { $0.severity == .critical })
        XCTAssertEqual(Set(damaged.flatMap(\.affectedPaths)),
                       Set(["Music/broken.wav", "Music/empty.wav", "Music/missing.wav"]))
        XCTAssertEqual(try Data(contentsOf: badURL), badBytes)
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(atPath: directory.path).sorted(),
                       ["broken.wav", "empty.wav"])
    }

    func testTruncatedWAVIsReportedAsDamaged() throws {
        let directory = try makeTemporaryDirectory()
        defer { try? FileManager.default.removeItem(at: directory) }
        let originalURL = directory.appendingPathComponent("source.wav")
        try writeWAV(at: originalURL,
                     sampleRate: 48_000,
                     frames: 12_000,
                     generator: { frame, channel in self.fullBandSample(frame, channel) })
        let truncatedURL = directory.appendingPathComponent("truncated.wav")
        let fullData = try Data(contentsOf: originalURL)
        try Data(fullData.prefix(fullData.count / 4)).write(to: truncatedURL)

        let track = makeTrack(1, path: "Music/truncated.wav", fileURL: truncatedURL)
        let report = LibraryArchaeology.scan([track], checkAudioFiles: true)
        XCTAssertEqual(report.countsByCategory[.damagedAudio], 1)
    }

    // MARK: - report summary

    func testSummaryCountsFindingsAndCategories() {
        let tracks = [
            makeTrack(1, album: "Hole", trackNumber: 1),
            makeTrack(2, album: "Hole", trackNumber: 3),
            makeTrack(3, album: "Mixed Covers", coverHash: hash(101)),
            makeTrack(4, album: "Mixed Covers", coverHash: hash(102)),
        ]
        let report = LibraryArchaeology.scan(tracks)
        XCTAssertEqual(report.scannedTrackCount, 4)
        XCTAssertEqual(report.countsByCategory[.missingTracks], 1)
        XCTAssertEqual(report.countsByCategory[.mismatchedCovers], 1)
        XCTAssertEqual(report.findings.count, 2)
        XCTAssertTrue(report.summaryText.contains("4 tracks"))
        XCTAssertTrue(report.summaryText.contains("2 findings"))
        XCTAssertTrue(report.summaryText.contains("2 categories"))
        XCTAssertTrue(report.summaryText.contains("Missing tracks: 1"))
        XCTAssertTrue(report.summaryText.contains("Mismatched covers: 1"))
    }
}
