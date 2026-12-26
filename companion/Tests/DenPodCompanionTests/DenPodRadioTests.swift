import XCTest
@testable import DenPodCompanion

final class DenPodRadioTests: XCTestCase {

    private func makeDNA(hash: UInt64, bpm: UInt8 = 120,
                         pulse: UInt8 = 150, energy: UInt8 = 160,
                         bands: [UInt8]? = nil) -> SonicDNA {
        SonicDNA(hash: hash,
                 waveform: [UInt8](repeating: 128, count: 74),
                 bands: bands ?? [UInt8](repeating: 100, count: 8),
                 energy: energy, dynamics: 110,
                 bpm: bpm, pulse: pulse)
    }

    private func track(_ index: Int,
                       artist: String,
                       title: String,
                       album: String = "Test Album",
                       year: Int? = 1998,
                       duration: Int = 180,
                       dna: SonicDNA? = nil,
                       editorialNote: String? = nil,
                       path: String? = nil) -> RadioTrackInput {
        let hash = UInt64(index)
        let hex = String(repeating: "0", count: 48) +
                  String(format: "%016llx", hash)
        return RadioTrackInput(
            hash: hash,
            hashHex: hex,
            title: title,
            artist: artist,
            album: album,
            year: year,
            path: path ?? "Music/\(artist)/\(title).flac",
            durationSeconds: duration,
            dna: dna,
            editorialNote: editorialNote)
    }

    // MARK: - Assembly and shape

    func testBuildProgrammeStructureContainsAllKindsAndFitsTarget() {
        let tracks = [
            track(1, artist: "Artist A", title: "One", duration: 180),
            track(2, artist: "Artist B", title: "Two", duration: 200),
            track(3, artist: "Artist C", title: "Three", duration: 220),
            track(4, artist: "Artist D", title: "Four", duration: 190),
            track(5, artist: "Artist E", title: "Five", duration: 210),
        ]
        let programme = DenPodRadio.buildProgramme(
            title: "The Evening Sequence",
            theme: "Late-night ambient and electronic music",
            tracks: tracks,
            targetMinutes: 45,
            includeJingles: true)

        XCTAssertTrue(programme.id.hasPrefix("radio-"))
        XCTAssertEqual(programme.showTitle, "The Evening Sequence")
        XCTAssertEqual(programme.themeDescription,
                       "Late-night ambient and electronic music")
        XCTAssertEqual(programme.totalDurationSeconds,
                       programme.segments.reduce(0) {
                           $0 + $1.estimatedDurationSeconds
                       })
        XCTAssertLessThanOrEqual(programme.totalDurationSeconds, 45 * 60)
        XCTAssertEqual(Set(programme.segments.map(\.id)).count,
                       programme.segments.count)

        let kinds = programme.segments.map(\.kind)
        XCTAssertEqual(kinds.first, .showIntro)
        XCTAssertEqual(kinds.last, .showOutro)
        for kind in [RadioSegmentKind.showIntro, .jingle, .trackIntro,
                     .artistStory, .musicTrack, .showOutro] {
            XCTAssertTrue(kinds.contains(kind), "missing \(kind.rawValue)")
        }

        let music = programme.segments.filter { $0.kind == .musicTrack }
        XCTAssertEqual(music.count, tracks.count)
        XCTAssertEqual(Set(music.compactMap(\.trackHashHex)),
                       Set(tracks.map(\.hashHex)))
        XCTAssertEqual(Set(music.compactMap(\.trackPath)),
                       Set(tracks.map(\.path)))
        for segment in programme.segments where segment.kind != .musicTrack {
            let script = segment.spokenScript?
                .trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
            XCTAssertFalse(script.isEmpty,
                           "missing script for \(segment.kind.rawValue)")
        }
        for segment in music {
            XCTAssertNil(segment.spokenScript)
        }
        XCTAssertGreaterThan(
            programme.segments.filter { $0.kind == .artistStory }.count, 0)
        XCTAssertGreaterThanOrEqual(
            programme.segments.filter { $0.kind == .jingle }.count, 2)
    }

    func testBuildProgrammeWithJinglesDisabledOmitsJingles() {
        let tracks = (1...4).map {
            track($0, artist: "Artist \($0)", title: "Song \($0)",
                  duration: 120)
        }
        let programme = DenPodRadio.buildProgramme(
            title: "Quiet Hour", theme: "Slow music",
            tracks: tracks, targetMinutes: 45, includeJingles: false)
        let kinds = programme.segments.map(\.kind)
        XCTAssertFalse(kinds.contains(.jingle))
        XCTAssertEqual(kinds.filter { $0 == .musicTrack }.count, 4)
        XCTAssertEqual(kinds.first, .showIntro)
        XCTAssertEqual(kinds.last, .showOutro)
        XCTAssertLessThanOrEqual(programme.totalDurationSeconds, 45 * 60)
    }

    func testBuildProgrammeNoTracksStillHasIntroAndOutro() {
        let programme = DenPodRadio.buildProgramme(
            title: "Empty Room", theme: "Silence", tracks: [],
            targetMinutes: 10, includeJingles: true)
        XCTAssertEqual(programme.segments.map(\.kind), [.showIntro, .showOutro])
        XCTAssertEqual(programme.totalDurationSeconds,
                       programme.segments.reduce(0) {
                           $0 + $1.estimatedDurationSeconds
                       })
        XCTAssertLessThanOrEqual(programme.totalDurationSeconds, 600)
        XCTAssertTrue(programme.segments.last?.spokenScript?
            .contains("0 tracks") ?? false)
    }

    func testBuildProgrammeIsDeterministic() {
        let tracks = [
            track(1, artist: "Boards of Canada", title: "Roygbiv",
                  duration: 180, dna: makeDNA(hash: 1, bpm: 120,
                                              pulse: 180)),
            track(2, artist: "Talk Talk", title: "Eden", duration: 220,
                  dna: makeDNA(hash: 2, bpm: 90, pulse: 50)),
            track(3, artist: "Boards of Canada", title: "Olson",
                  duration: 200, dna: makeDNA(hash: 3, bpm: 100,
                                              pulse: 120)),
        ]
        let first = DenPodRadio.buildProgramme(
            title: "Deterministic Mix", theme: "Repeatable",
            tracks: tracks, targetMinutes: 45)
        let second = DenPodRadio.buildProgramme(
            title: "Deterministic Mix", theme: "Repeatable",
            tracks: tracks, targetMinutes: 45)
        XCTAssertEqual(first, second)
    }

    // MARK: - Ordering

    func testOrderTracksAlternatesArtistsEvenWhenInputClustersThem() {
        let inputs = [
            track(1, artist: "Alpha", title: "One"),
            track(2, artist: "Alpha", title: "Two"),
            track(3, artist: "Beta", title: "Three"),
            track(4, artist: "Alpha", title: "Four"),
            track(5, artist: "Beta", title: "Five"),
            track(6, artist: "Gamma", title: "Six"),
        ]
        let ordered = DenPodRadio.orderTracks(inputs)
        XCTAssertEqual(Set(ordered.map(\.hash)), Set(inputs.map(\.hash)))
        XCTAssertEqual(ordered.count, inputs.count)
        XCTAssertEqual(ordered.map(\.artist),
                       ["Alpha", "Beta", "Alpha", "Beta", "Alpha", "Gamma"])
        for pair in zip(ordered, ordered.dropFirst()) {
            XCTAssertNotEqual(pair.0.artist, pair.1.artist)
        }
    }

    func testOrderTracksUsesSonicDNADistanceAsGreedyChain() {
        let first = track(1, artist: "Artist A", title: "Start",
                          dna: makeDNA(hash: 1, bands: [UInt8](repeating: 100, count: 8)))
        let distant = track(3, artist: "Artist C", title: "Far",
                            dna: makeDNA(hash: 3, bands: [UInt8](repeating: 200, count: 8)))
        let close = track(2, artist: "Artist B", title: "Near",
                          dna: makeDNA(hash: 2, bands: [UInt8](repeating: 102, count: 8)))
        // Input order puts the distant track before the close one; the DNA
        // distance must pull the close track next in the chain.
        let ordered = DenPodRadio.orderTracks([first, distant, close])
        XCTAssertEqual(ordered.map(\.hash), [1, 2, 3])
        XCTAssertGreaterThan(first.dna!.distance(to: distant.dna!),
                             first.dna!.distance(to: close.dna!))
    }

    func testProgrammeMusicFollowsAlternatingOrderWithExplicitNoteStory() {
        let first = track(1, artist: "Boards of Canada", title: "Roygbiv",
                          album: "Music Has the Right to Children",
                          duration: 180, dna: makeDNA(hash: 1, bpm: 120,
                                                      pulse: 180),
                          editorialNote: "Recorded in a converted chapel over three winter nights.")
        let second = track(2, artist: "Talk Talk", title: "Eden",
                           album: "Spirit of Eden",
                           duration: 220, dna: makeDNA(hash: 2, bpm: 90,
                                                       pulse: 50))
        let programme = DenPodRadio.buildProgramme(
            title: "Late Night", theme: "Ambient and post-rock",
            tracks: [first, second], targetMinutes: 45)

        let music = programme.segments.filter { $0.kind == .musicTrack }
        XCTAssertEqual(music.compactMap(\.trackHashHex),
                       [first.hashHex, second.hashHex])
        XCTAssertEqual(music.compactMap(\.trackPath),
                       [first.path, second.path])
        // The second track gets the periodic artist story, and the first gets
        // one because it carries an editorial note.
        let stories = programme.segments.filter { $0.kind == .artistStory }
        XCTAssertEqual(stories.count, 2)
        XCTAssertTrue(stories[0].spokenScript?.contains(
            "Recorded in a converted chapel over three winter nights.") ?? false)
        XCTAssertTrue(stories[0].spokenScript?.contains("1998") ?? false)
        XCTAssertTrue(stories[0].spokenScript?.contains(
            "Music Has the Right to Children") ?? false)
        XCTAssertTrue(stories[1].spokenScript?.contains("Talk Talk") ?? false)
        XCTAssertTrue(stories[1].spokenScript?.contains("Spirit of Eden") ?? false)
    }

    // MARK: - Budget

    func testBuildProgrammeFitsTargetMinutesByDroppingOverflow() {
        let tracks = (1...10).map {
            track($0, artist: "Artist \($0 % 4)", title: "Long \($0)",
                  duration: 120, dna: makeDNA(hash: UInt64($0)))
        }
        let programme = DenPodRadio.buildProgramme(
            title: "Short Showcase", theme: "Two-minute songs",
            tracks: tracks, targetMinutes: 5, includeJingles: true)

        XCTAssertLessThanOrEqual(programme.totalDurationSeconds, 5 * 60)
        XCTAssertEqual(programme.totalDurationSeconds,
                       programme.segments.reduce(0) {
                           $0 + $1.estimatedDurationSeconds
                       })
        let music = programme.segments.filter { $0.kind == .musicTrack }
        XCTAssertGreaterThan(music.count, 0)
        XCTAssertLessThan(music.count, tracks.count)
        XCTAssertEqual(programme.segments.last?.kind, .showOutro)
    }

    func testBuildProgrammeDropsAllTracksWhenTargetIsTooSmall() {
        let tracks = (1...3).map {
            track($0, artist: "Artist \($0)", title: "Long Song",
                  duration: 600)
        }
        let programme = DenPodRadio.buildProgramme(
            title: "Tiny Window", theme: "Ambient",
            tracks: tracks, targetMinutes: 1, includeJingles: true)
        XCTAssertLessThanOrEqual(programme.totalDurationSeconds, 60)
        XCTAssertEqual(programme.segments.filter { $0.kind == .musicTrack }.count, 0)
        XCTAssertEqual(programme.segments.first?.kind, .showIntro)
        XCTAssertEqual(programme.segments.last?.kind, .showOutro)
    }

    func testZeroTargetMinutesProducesEmptyButValidExports() {
        let programme = DenPodRadio.buildProgramme(
            title: "Zero", theme: "None",
            tracks: [track(1, artist: "A", title: "B", duration: 60)],
            targetMinutes: 0)
        XCTAssertEqual(programme.totalDurationSeconds, 0)
        XCTAssertTrue(programme.segments.isEmpty)
        XCTAssertEqual(programme.exportM3U(), "#EXTM3U\n")
        XCTAssertTrue(programme.scriptTranscript().contains("DenPod Radio — Zero"))
        XCTAssertTrue(programme.speechLines().isEmpty)
    }

    // MARK: - Scripts and exports

    func testSpokenScriptsDrawFromMetadataAndTheme() {
        let note = "Recorded in a converted chapel over three winter nights."
        let first = track(1, artist: "Boards of Canada", title: "Roygbiv",
                          album: "Music Has the Right to Children",
                          year: 1998, duration: 180,
                          dna: makeDNA(hash: 1, bpm: 120, pulse: 180,
                                       energy: 170),
                          editorialNote: note)
        let second = track(2, artist: "Talk Talk", title: "Eden",
                           album: "Spirit of Eden", year: 1988,
                           duration: 200,
                           dna: makeDNA(hash: 2, bpm: 90, pulse: 50,
                                        energy: 100))
        let programme = DenPodRadio.buildProgramme(
            title: "The Late Show",
            theme: "Ambient and post-rock classics",
            tracks: [first, second], targetMinutes: 45)

        let allScripts = programme.segments
            .compactMap(\.spokenScript)
            .joined(separator: " ")
        XCTAssertTrue(programme.segments
            .first { $0.kind == .showIntro }?
            .spokenScript?.contains("The Late Show") ?? false)
        XCTAssertTrue(programme.segments
            .first { $0.kind == .showIntro }?
            .spokenScript?.contains("Ambient and post-rock classics") ?? false)
        XCTAssertTrue(allScripts.contains(note))
        XCTAssertTrue(allScripts.contains("Boards of Canada"))
        XCTAssertTrue(allScripts.contains("Roygbiv"))
        XCTAssertTrue(allScripts.contains("Music Has the Right to Children"))
        XCTAssertTrue(allScripts.contains("1998"))
        XCTAssertTrue(allScripts.contains("120 BPM"))
        XCTAssertTrue(allScripts.contains("Talk Talk"))
        XCTAssertTrue(allScripts.contains("Eden"))
        XCTAssertTrue(allScripts.contains("Spirit of Eden"))
        XCTAssertTrue(allScripts.contains("1988"))
        XCTAssertTrue(allScripts.contains("90 BPM"))
        let outro = programme.segments.first { $0.kind == .showOutro }
        XCTAssertTrue(outro?.spokenScript?.contains("The Late Show") ?? false)
        XCTAssertTrue(outro?.spokenScript?.contains("2 tracks") ?? false)
    }

    func testProgrammeExportsCleanM3UAndScriptSheet() {
        let first = track(1, artist: "Artist One", title: "Line\nBreak",
                          duration: 123, path: "Music/one.flac")
        let second = track(2, artist: "Artist Two", title: "Second",
                           duration: 234, path: "Music/two.flac")
        let programme = DenPodRadio.buildProgramme(
            title: "Export Show", theme: "Testing exports",
            tracks: [first, second], targetMinutes: 45)

        let m3u = programme.exportM3U()
        XCTAssertEqual(programme.m3uPlaylist(), m3u)
        XCTAssertEqual(programme.m3u8, m3u)
        XCTAssertTrue(m3u.hasPrefix("#EXTM3U\n"))
        XCTAssertTrue(m3u.hasSuffix("\n"))
        let lines = m3u.split(separator: "\n").map(String.init)
        XCTAssertEqual(lines.count, 5)
        XCTAssertEqual(lines[0], "#EXTM3U")
        XCTAssertTrue(lines[1].hasPrefix("#EXTINF:123,"))
        XCTAssertTrue(lines[1].contains("Artist One - Line Break"))
        XCTAssertEqual(lines[2], "Music/one.flac")
        XCTAssertTrue(lines[3].hasPrefix("#EXTINF:234,"))
        XCTAssertEqual(lines[4], "Music/two.flac")

        let transcript = programme.scriptTranscript()
        XCTAssertTrue(transcript.contains("DenPod Radio — Export Show"))
        XCTAssertTrue(transcript.contains("Theme: Testing exports"))
        XCTAssertTrue(transcript.contains("Estimated runtime:"))
        XCTAssertTrue(transcript.contains("[00:00] SHOW INTRO"))
        XCTAssertTrue(transcript.contains("MUSIC — Artist One - Line Break"))
        XCTAssertTrue(transcript.contains("Music cue"))
        XCTAssertTrue(transcript.contains("Music/one.flac"))
        XCTAssertTrue(transcript.contains("Music/two.flac"))
        for segment in programme.segments {
            if let script = segment.spokenScript {
                XCTAssertTrue(transcript.contains(script),
                              "transcript missing script for \(segment.kind.rawValue)")
            }
        }

        let speech = programme.speechLines()
        let expectedSpeech = programme.segments
            .filter { $0.kind != .musicTrack }
            .compactMap { $0.spokenScript }
        XCTAssertEqual(speech, expectedSpeech)
        XCTAssertFalse(speech.contains { $0.contains("Music/one.flac") })
    }

    // MARK: - Codable and identifiers

    func testRadioTypesCodableAndRawValues() throws {
        let expectedRaw: [(RadioSegmentKind, String)] = [
            (.showIntro, "showIntro"),
            (.trackIntro, "trackIntro"),
            (.artistStory, "artistStory"),
            (.jingle, "jingle"),
            (.musicTrack, "musicTrack"),
            (.showOutro, "showOutro"),
        ]
        for (kind, raw) in expectedRaw {
            XCTAssertEqual(kind.rawValue, raw)
            XCTAssertEqual(RadioSegmentKind(rawValue: raw), kind)
        }

        let programme = DenPodRadio.buildProgramme(
            title: "Codable Show", theme: "Round trip",
            tracks: [
                track(1, artist: "Artist", title: "Track", duration: 100),
                track(2, artist: "Other", title: "Second", duration: 100),
            ], targetMinutes: 10)
        let data = try JSONEncoder().encode(programme)
        let decoded = try JSONDecoder().decode(RadioProgramme.self, from: data)
        XCTAssertEqual(decoded, programme)
        XCTAssertEqual(decoded.segments.first?.kind, .showIntro)
        XCTAssertNotNil(decoded.segments.first?.spokenScript)
    }
}
