// DenPod companion tests — Musical X-Ray role parsing, tag parsing, index
// queries and the persistent credit store.

import Foundation
import XCTest
@testable import DenPodCompanion

final class MusicalXRayTests: XCTestCase {

    // MARK: - roles

    func testCreditRoleRawValuesAndDisplayNames() {
        XCTAssertEqual(CreditRole.allCases.count, 15)
        XCTAssertEqual(CreditRole.allCases.map(\.rawValue), [
            "vocals", "backingVocals", "guitar", "bass", "drums",
            "keyboards", "strings", "brass", "producer", "engineer",
            "mixing", "mastering", "composer", "lyricist", "other"
        ])
        XCTAssertEqual(CreditRole.vocals.displayName, "Vocals")
        XCTAssertEqual(CreditRole.backingVocals.displayName, "Backing Vocals")
        XCTAssertEqual(CreditRole.bass.displayName, "Bass")
        XCTAssertEqual(CreditRole.mastering.displayName, "Mastering")
        XCTAssertEqual(CreditRole.other.displayName, "Other")
        XCTAssertTrue(CreditRole.allCases.allSatisfy {
            !$0.displayName.isEmpty
        })
    }

    func testRoleParsingCoversID3VorbisAndMusicBrainzSpellings() {
        let cases: [(String, CreditRole)] = [
            ("vocals", .vocals),
            ("Lead Vocals", .vocals),
            ("vocalist", .vocals),
            ("feat.", .vocals),
            ("vocals, backing", .backingVocals),
            ("backing vocals", .backingVocals),
            ("Backing Singer", .backingVocals),
            ("background vocals", .backingVocals),
            ("Vocals (background)", .backingVocals),
            ("bgv", .backingVocals),
            ("guitar", .guitar),
            ("Electric Guitar", .guitar),
            ("guitarist", .guitar),
            ("guitar, vocals", .guitar),
            ("vocals, guitar", .vocals),
            ("bass", .bass),
            ("bassist", .bass),
            ("Bassist (electric)", .bass),
            ("Bass Guitar", .bass),
            ("double bass", .bass),
            ("string bass", .bass),
            ("upright bass", .bass),
            ("drums", .drums),
            ("drummer", .drums),
            ("Drummer!!", .drums),
            ("drum programming", .drums),
            ("percussionist", .drums),
            ("keyboards", .keyboards),
            ("piano", .keyboards),
            ("synthesizer", .keyboards),
            ("Rhodes", .keyboards),
            ("strings", .strings),
            ("violinist", .strings),
            ("cello", .strings),
            ("string quartet", .strings),
            ("harp", .strings),
            ("brass", .brass),
            ("trumpeter", .brass),
            ("saxophone", .brass),
            ("French horn", .brass),
            ("trombone", .brass),
            ("producer", .producer),
            ("Produced by", .producer),
            ("co-producer", .producer),
            ("Executive Producer", .producer),
            ("engineer", .engineer),
            ("Recording Engineer", .engineer),
            ("engineered by", .engineer),
            ("mixing", .mixing),
            ("mixed by", .mixing),
            ("Mix Engineer", .mixing),
            ("remixer", .mixing),
            ("mastering", .mastering),
            ("Mastered by", .mastering),
            ("mastering engineer", .mastering),
            ("composer", .composer),
            ("composed by", .composer),
            ("songwriter", .composer),
            ("written by", .composer),
            ("lyricist", .lyricist),
            ("lyrics by", .lyricist),
            ("words by", .lyricist),
            ("Lyrics", .lyricist),
            ("organic", .other),
            ("woodwind", .other),
            ("", .other),
            ("   ", .other)
        ]
        for (raw, expected) in cases {
            XCTAssertEqual(CreditRole.parse(raw), expected,
                           "unexpected role for \(raw)")
        }
    }

    // MARK: - tag parsing

    func testID3InvolvedPeopleParsesAlternatingRolePersonPairs() {
        let credits = MusicalXRayIndex.parseID3InvolvedPeople(rawPairs: [
            "producer", "Brian Eno",
            "guitar", "Robert Fripp",
            "drummer", "Bill Bruford",
            "bassist", "Tony Levin",
            "chapman stick", "Trey Gunn",
            "writer", ""
        ])
        XCTAssertEqual(credits, [
            TrackCredit(person: "Brian Eno", role: .producer),
            TrackCredit(person: "Robert Fripp", role: .guitar),
            TrackCredit(person: "Bill Bruford", role: .drums),
            TrackCredit(person: "Tony Levin", role: .bass),
            TrackCredit(person: "Trey Gunn", role: .other,
                        detail: "chapman stick")
        ])
    }

    func testID3InvolvedPeopleIgnoresTrailingRoleWithoutPerson() {
        XCTAssertEqual(
            MusicalXRayIndex.parseID3InvolvedPeople(
                rawPairs: ["Lead Vocals", "  Adrian Belew  ", "guitar"]),
            [TrackCredit(person: "Adrian Belew", role: .vocals)])
        XCTAssertTrue(
            MusicalXRayIndex.parseID3InvolvedPeople(rawPairs: []).isEmpty)
    }

    func testVorbisPerformerAndRoleTags() {
        let tags: [(key: String, value: String)] = [
            ("PERFORMER", "Tony Levin (bass)"),
            ("PRODUCER", "Brian Eno"),
            ("performer", "Robert Fripp (guitar, vocals)"),
            ("ENGINEER", "Andy Warne"),
            ("MIXING ENGINEER", "Steven Wilson"),
            ("MASTERED BY", "Bob Ludwig"),
            ("VOCALS", "Adrian Belew"),
            ("ARTIST", "King Crimson"),
            ("TITLE", "Larks' Tongues in Aspic"),
            ("PERFORMER", "Trey Gunn (chapman stick)"),
            ("PERFORMER", "Pat Mastelotto"),
            ("PERFORMER", "   "),
            ("PERFORMER", "Bill Bruford (drums, percussion)"),
            ("REMIXER", "Someone Else")
        ]
        let credits = MusicalXRayIndex.parseVorbisPerformerTags(tags)
        XCTAssertEqual(credits, [
            TrackCredit(person: "Tony Levin", role: .bass,
                        detail: "bass"),
            TrackCredit(person: "Brian Eno", role: .producer),
            TrackCredit(person: "Robert Fripp", role: .guitar,
                        detail: "guitar"),
            TrackCredit(person: "Robert Fripp", role: .vocals,
                        detail: "vocals"),
            TrackCredit(person: "Andy Warne", role: .engineer),
            TrackCredit(person: "Steven Wilson", role: .mixing),
            TrackCredit(person: "Bob Ludwig", role: .mastering),
            TrackCredit(person: "Adrian Belew", role: .vocals),
            TrackCredit(person: "Trey Gunn", role: .other,
                        detail: "chapman stick"),
            TrackCredit(person: "Pat Mastelotto", role: .other),
            TrackCredit(person: "Bill Bruford", role: .drums,
                        detail: "drums"),
            TrackCredit(person: "Someone Else", role: .mixing)
        ])
    }

    func testVorbisPerformerWithoutParenthesesAndEmptyTags() {
        XCTAssertEqual(
            MusicalXRayIndex.parseVorbisPerformerTags([
                ("PERFORMER", "Bare Name")
            ]),
            [TrackCredit(person: "Bare Name", role: .other)])
        XCTAssertTrue(
            MusicalXRayIndex.parseVorbisPerformerTags([]).isEmpty)
        XCTAssertTrue(
            MusicalXRayIndex.parseVorbisPerformerTags([
                ("PRODUCER", "   "),
                ("UNKNOWN", "Nobody")
            ]).isEmpty)
    }

    func testCreditRecordsCodableRoundTrip() throws {
        let record = TrackCreditsRecord(
            contentHashHex: String(repeating: "a", count: 64),
            title: "Red", artist: "King Crimson", album: "Red",
            credits: [TrackCredit(person: "Robert Fripp", role: .guitar,
                                  detail: "lead guitar")])
        let data = try JSONEncoder().encode(record)
        XCTAssertEqual(try JSONDecoder().decode(TrackCreditsRecord.self,
                                                from: data), record)
    }

    // MARK: - index queries

    private func sampleIndex() -> (MusicalXRayIndex, [TrackCreditsRecord]) {
        let records = [
            TrackCreditsRecord(
                contentHashHex: "h1", title: "Red", artist: "King Crimson",
                album: "Red", credits: [
                    TrackCredit(person: "Brian Eno", role: .producer),
                    TrackCredit(person: "Robert Fripp", role: .guitar),
                    TrackCredit(person: "Robert Fripp", role: .keyboards),
                    TrackCredit(person: "Beyoncé", role: .vocals)
                ]),
            TrackCreditsRecord(
                contentHashHex: "h2", title: "Eden", artist: "Talk Talk",
                album: "Spirit of Eden", credits: [
                    TrackCredit(person: "Brian Eno", role: .producer),
                    TrackCredit(person: "beyonce", role: .vocals),
                    TrackCredit(person: "Tony Levin", role: .bass)
                ]),
            TrackCreditsRecord(
                contentHashHex: "h3", title: "Discipline", artist: "King Crimson",
                album: "Discipline", credits: [
                    TrackCredit(person: "BRIAN ENO", role: .engineer),
                    TrackCredit(person: "Robert Fripp", role: .guitar),
                    TrackCredit(person: "Tony Levin", role: .bass)
                ])
        ]
        return (MusicalXRayIndex(records: records), records)
    }

    func testAllPeopleGroupsFoldNamesCountsDistinctRecordsAndSorts() {
        let (index, _) = sampleIndex()
        let people = index.allPeople()
        XCTAssertEqual(people.map(\.person), [
            "Beyoncé", "Brian Eno", "Robert Fripp", "Tony Levin"
        ])
        let byPerson = Dictionary(uniqueKeysWithValues: people.map {
            ($0.person, $0)
        })
        XCTAssertEqual(byPerson["Beyoncé"]?.recordingCount, 2)
        XCTAssertEqual(byPerson["Beyoncé"]?.roles, [.vocals])
        XCTAssertEqual(byPerson["Brian Eno"]?.recordingCount, 3)
        XCTAssertEqual(byPerson["Brian Eno"]?.roles, [.producer, .engineer])
        XCTAssertEqual(byPerson["Robert Fripp"]?.recordingCount, 2)
        XCTAssertEqual(byPerson["Robert Fripp"]?.roles, [.guitar, .keyboards])
        XCTAssertEqual(byPerson["Tony Levin"]?.recordingCount, 2)
        XCTAssertEqual(byPerson["Tony Levin"]?.roles, [.bass])
        XCTAssertTrue(MusicalXRayIndex(records: []).allPeople().isEmpty)
    }

    func testRecordingsForPersonFoldsCaseAndDiacriticsAndFiltersRole() {
        let (index, records) = sampleIndex()
        XCTAssertEqual(index.recordings(forPerson: "beyonce").map(\.contentHashHex),
                       ["h1", "h2"])
        XCTAssertEqual(index.recordings(forPerson: "BEYONCÉ").map(\.contentHashHex),
                       ["h1", "h2"])
        XCTAssertEqual(index.recordings(forPerson: "Brian Eno",
                                       role: .engineer).map(\.contentHashHex),
                       ["h3"])
        XCTAssertEqual(index.recordings(forPerson: "Robert Fripp",
                                       role: .guitar).map(\.contentHashHex),
                       ["h1", "h3"])
        XCTAssertEqual(index.recordings(forPerson: "Tony Levin").count, 2)
        XCTAssertTrue(index.recordings(forPerson: "Tony Levin",
                                       role: .guitar).isEmpty)
        XCTAssertTrue(index.recordings(forPerson: "Nobody").isEmpty)
        XCTAssertTrue(index.recordings(forPerson: "   ").isEmpty)
        XCTAssertEqual(index.recordings(forPerson: "brian eno"),
                       [records[0], records[1], records[2]])
    }

    func testCollaboratorsCountsSharedRecordingsAndSorts() {
        let (index, _) = sampleIndex()

        let brian = index.collaborators(forPerson: "Brian Eno")
        XCTAssertEqual(brian.map(\.person),
                       ["Beyoncé", "Robert Fripp", "Tony Levin"])
        XCTAssertEqual(brian.map(\.sharedRecordings), [2, 2, 2])

        let robert = index.collaborators(forPerson: "Robert Fripp")
        XCTAssertEqual(robert.map(\.person),
                       ["Brian Eno", "Beyoncé", "Tony Levin"])
        XCTAssertEqual(robert.map(\.sharedRecordings), [2, 1, 1])

        let beyonce = index.collaborators(forPerson: "beyoncé")
        XCTAssertEqual(beyonce.map(\.person),
                       ["Brian Eno", "Robert Fripp", "Tony Levin"])
        XCTAssertEqual(beyonce.map(\.sharedRecordings), [2, 1, 1])

        XCTAssertTrue(index.collaborators(forPerson: "Unknown").isEmpty)
        XCTAssertTrue(index.collaborators(forPerson: " ").isEmpty)
    }

    func testCollaboratorsDeduplicateRepeatedCreditsOnOneRecord() {
        let record = TrackCreditsRecord(
            contentHashHex: "d1", title: "T", artist: "A", album: "B",
            credits: [
                TrackCredit(person: "Alice", role: .vocals),
                TrackCredit(person: "Bob", role: .guitar),
                TrackCredit(person: "BOB", role: .bass)
            ])
        let index = MusicalXRayIndex(records: [record])
        let collaborators = index.collaborators(forPerson: "alice")
        XCTAssertEqual(collaborators.count, 1)
        XCTAssertEqual(collaborators.first?.person, "Bob")
        XCTAssertEqual(collaborators.first?.sharedRecordings, 1)

        let bob = index.allPeople().first {
            LibrarySearch.folded($0.person) == "bob"
        }
        XCTAssertEqual(bob?.recordingCount, 1)
        XCTAssertEqual(bob?.roles, [.guitar, .bass])
    }

    // MARK: - MusicalXRayStore persistence (H9)

    private func makeStoreDirectory(_ label: String) throws -> URL {
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent("MusicalXRayTests-\(label)-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
        return url
    }

    private func sampleRecord(_ hash: String = "h1") -> TrackCreditsRecord {
        TrackCreditsRecord(
            contentHashHex: hash,
            title: "Red", artist: "King Crimson", album: "Red",
            credits: [
                TrackCredit(person: "Robert Fripp", role: .guitar,
                            detail: "lead guitar"),
                TrackCredit(person: "Bill Bruford", role: .drums)
            ])
    }

    func testStoreRoundTripPersistsRecords() throws {
        let dir = try makeStoreDirectory("roundtrip")
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MusicalXRayStore(baseURL: dir)

        // Missing file loads as empty.
        XCTAssertTrue(store.loadAll().isEmpty)
        XCTAssertTrue(try store.loadAllStrict().isEmpty)

        // Save and reload.
        let records = [sampleRecord("h1"), sampleRecord("h2")]
        try store.save(records)
        XCTAssertEqual(store.loadAll(), records)
        XCTAssertEqual(try store.loadAllStrict(), records)

        // Overwrite with a subset.
        try store.save([sampleRecord("h1")])
        XCTAssertEqual(store.loadAll(), [sampleRecord("h1")])

        // Save an empty list.
        try store.save([])
        XCTAssertTrue(store.loadAll().isEmpty)
    }

    func testStoreFailsClosedOnCorruptFile() throws {
        let dir = try makeStoreDirectory("corrupt")
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MusicalXRayStore(baseURL: dir)

        // Write garbage bytes directly to the store file.
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let fileURL = dir.appendingPathComponent(MusicalXRayStore.fileName)
        try Data("not valid json {{{".utf8).write(to: fileURL)

        // loadAll() is safe and returns empty.
        XCTAssertTrue(store.loadAll().isEmpty)

        // loadAllStrict() throws corruptFile.
        XCTAssertThrowsError(try store.loadAllStrict()) { error in
            guard case MusicalXRayStoreError.corruptFile = error else {
                return XCTFail("expected corruptFile, got \(error)")
            }
        }

        // save() refuses to overwrite the corrupt file.
        XCTAssertThrowsError(try store.save([sampleRecord()])) { error in
            guard case MusicalXRayStoreError.corruptFile = error else {
                return XCTFail("expected corruptFile, got \(error)")
            }
        }

        // The corrupt bytes are still there — nothing was overwritten.
        let data = try Data(contentsOf: fileURL)
        XCTAssertEqual(data, Data("not valid json {{{".utf8))
    }

    func testStoreFailsClosedOnZeroByteFile() throws {
        let dir = try makeStoreDirectory("zerobyte")
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MusicalXRayStore(baseURL: dir)

        let fileURL = dir.appendingPathComponent(MusicalXRayStore.fileName)
        try Data().write(to: fileURL)

        XCTAssertTrue(store.loadAll().isEmpty)
        XCTAssertThrowsError(try store.loadAllStrict()) { error in
            guard case MusicalXRayStoreError.corruptFile = error else {
                return XCTFail("expected corruptFile, got \(error)")
            }
        }
        XCTAssertThrowsError(try store.save([sampleRecord()]))
    }

    func testStoreDefaultBaseURLIsUnderApplicationSupport() {
        let url = MusicalXRayStore.defaultBaseURL()
        XCTAssertTrue(url.path.contains("Application Support"))
        XCTAssertTrue(url.path.contains("DenPod"))
        XCTAssertTrue(url.path.contains("MusicalXRay"))
        XCTAssertEqual(MusicalXRayStore.fileName, "credits.json")
    }
}
