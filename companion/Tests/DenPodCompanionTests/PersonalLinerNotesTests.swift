// DenPod companion tests — personal liner notes (roadmap #15).

import XCTest
@testable import DenPodCompanion

final class PersonalLinerNotesTests: XCTestCase {

    private func temporaryDirectory() throws -> URL {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodLinerNotesTests-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        addTeardownBlock {
            try? FileManager.default.removeItem(at: directory)
        }
        return directory
    }

    private func note(story: String,
                      artist: String = "Beyoncé",
                      title: String = "Halo",
                      updatedAt: UInt64 = 1_700_000_000,
                      acquiredAt: String? = "12 March 2009",
                      introducedBy: String? = "Sam") -> PersonalLinerNote {
        PersonalLinerNote(subject: .album(artist: artist, title: title),
                          story: story,
                          acquiredAt: acquiredAt,
                          introducedBy: introducedBy,
                          updatedAtUnixSeconds: updatedAt)
    }

    // MARK: - subject canonical key

    func testAlbumStorageKeyFoldsCaseDiacriticsAndWhitespace() {
        let a = LinerNoteSubject.album(artist: "  Beyoncé ", title: "HALO  ")
        let b = LinerNoteSubject.album(artist: "beyonce", title: "halo")
        XCTAssertEqual(a.storageKey, b.storageKey)
        XCTAssertNotEqual(
            a.storageKey,
            LinerNoteSubject.album(artist: "Beyonce", title: "Other").storageKey)
    }

    func testAlbumAndTrackSubjectsDoNotCollide() {
        let album = LinerNoteSubject.album(artist: "artist", title: "title")
        let track = LinerNoteSubject.track(
            contentHashHex: String(repeating: "a", count: 64))
        XCTAssertNotEqual(album.storageKey, track.storageKey)
        XCTAssertEqual(
            track.storageKey,
            LinerNoteSubject.track(
                contentHashHex: String(repeating: "A", count: 64)).storageKey)
    }

    func testSubjectCodableRoundTrip() throws {
        let subjects: [LinerNoteSubject] = [
            .album(artist: "Talk Talk", title: "Spirit of Eden"),
            .track(contentHashHex: String(repeating: "ab", count: 32)),
        ]
        for subject in subjects {
            let data = try JSONEncoder().encode(subject)
            let decoded = try JSONDecoder().decode(LinerNoteSubject.self, from: data)
            XCTAssertEqual(decoded, subject)
        }
    }

    // MARK: - store

    func testSaveLoadOverwriteAndDelete() throws {
        let base = try temporaryDirectory()
        let store = PersonalLinerNotesStore(baseURL: base)
        XCTAssertTrue(store.allNotes().isEmpty)

        let first = note(story: "Bought at the market.")
        try store.save(first)
        XCTAssertEqual(store.load(for: first.subject), first)

        let updated = PersonalLinerNote(subject: first.subject,
                                        story: "Bought at the market, 2009.",
                                        acquiredAt: "12 March 2009",
                                        introducedBy: "Sam",
                                        updatedAtUnixSeconds: 1_700_000_100)
        try store.save(updated)
        XCTAssertEqual(store.load(for: updated.subject), updated)
        XCTAssertEqual(store.allNotes().count, 1)

        let reloaded = PersonalLinerNotesStore(baseURL: base)
        XCTAssertEqual(reloaded.load(for: updated.subject), updated)

        XCTAssertTrue(store.delete(for: updated.subject))
        XCTAssertNil(store.load(for: updated.subject))
        XCTAssertFalse(store.delete(for: updated.subject))
    }

    func testLoadNormalizesSubjectLookup() throws {
        let base = try temporaryDirectory()
        let store = PersonalLinerNotesStore(baseURL: base)
        let saved = note(story: "Story")
        try store.save(saved)
        let lookup = LinerNoteSubject.album(artist: "beyonce", title: "HALO")
        XCTAssertEqual(store.load(for: lookup), saved)
    }

    func testAllNotesIsNewestFirstAndDoesNotEvict() throws {
        let base = try temporaryDirectory()
        let store = PersonalLinerNotesStore(baseURL: base)
        for index in 0..<70 {
            let n = PersonalLinerNote(
                subject: .album(artist: "Artist", title: "Album \(index)"),
                story: "Story \(index)",
                updatedAtUnixSeconds: UInt64(1_000 + index))
            try store.save(n)
        }
        let notes = store.allNotes()
        XCTAssertEqual(notes.count, 70)
        XCTAssertEqual(notes.first?.story, "Story 69")
        XCTAssertEqual(notes.last?.story, "Story 0")
        for index in 0..<(notes.count - 1) {
            XCTAssertGreaterThanOrEqual(
                notes[index].updatedAtUnixSeconds,
                notes[index + 1].updatedAtUnixSeconds)
        }
    }

    func testCorruptNoteIsSkipped() throws {
        let base = try temporaryDirectory()
        let store = PersonalLinerNotesStore(baseURL: base)
        try store.save(note(story: "Good"))
        try Data("not json".utf8).write(
            to: base.appendingPathComponent("note-corrupt.json"))
        XCTAssertEqual(store.allNotes().count, 1)
        XCTAssertEqual(store.allNotes().first?.story, "Good")
    }

    // MARK: - device formatting

    func testFormatForDevicePreservesTextWithinLimit() {
        let story = "A story with é, 日本語 and 😀."
        let data = PersonalLinerNotesStore.formatForDevice(note(story: story))
        XCTAssertLessThanOrEqual(data.count, 2048)
        XCTAssertEqual(String(data: data, encoding: .utf8), story)
    }

    func testFormatForDeviceTruncatesOnCharacterBoundaries() {
        // é = 2 bytes, 😀 = 4 bytes, a = 1 byte.
        let story = "é😀ab"
        XCTAssertEqual(
            String(data: PersonalLinerNotesStore.formatForDevice(
                note(story: story), maxBytes: 1), encoding: .utf8), "")
        XCTAssertEqual(
            String(data: PersonalLinerNotesStore.formatForDevice(
                note(story: story), maxBytes: 2), encoding: .utf8), "é")
        XCTAssertEqual(
            String(data: PersonalLinerNotesStore.formatForDevice(
                note(story: story), maxBytes: 5), encoding: .utf8), "é")
        XCTAssertEqual(
            String(data: PersonalLinerNotesStore.formatForDevice(
                note(story: story), maxBytes: 6), encoding: .utf8), "é😀")
        XCTAssertEqual(
            String(data: PersonalLinerNotesStore.formatForDevice(
                note(story: story), maxBytes: 100), encoding: .utf8), story)
    }

    func testFormatForDeviceHonoursDefaultByteCap() {
        let long = String(repeating: "é", count: 2000)
        let data = PersonalLinerNotesStore.formatForDevice(note(story: long))
        XCTAssertEqual(data.count, 2048)
        XCTAssertNotNil(String(data: data, encoding: .utf8))
    }

    func testFormatForDeviceNonPositiveLimitIsEmpty() {
        XCTAssertEqual(
            PersonalLinerNotesStore.formatForDevice(note(story: "hello"),
                                                    maxBytes: 0).count, 0)
        XCTAssertEqual(
            PersonalLinerNotesStore.formatForDevice(note(story: "hello"),
                                                    maxBytes: -5).count, 0)
    }

    // MARK: - device sidecar

    func testWriteDeviceSidecarNamesAndWritesAtomically() throws {
        let mount = try temporaryDirectory()
        let store = PersonalLinerNotesStore(baseURL: try temporaryDirectory())
        let hash: UInt64 = 0x0123456789abcdef
        let n = note(story: "Listen to this on a rainy afternoon.")
        try store.writeDeviceSidecar(forHash: hash, note: n, to: mount)

        let expected = mount.appendingPathComponent("Covers")
            .appendingPathComponent("0123456789abcdef.txt")
        XCTAssertEqual(PersonalLinerNotesStore.sidecarURL(
            forHash: hash, mount: mount).standardizedFileURL,
            expected.standardizedFileURL)
        let data = try Data(contentsOf: expected)
        XCTAssertEqual(data, PersonalLinerNotesStore.formatForDevice(n))

        let files = try FileManager.default.contentsOfDirectory(
            atPath: expected.deletingLastPathComponent().path)
        XCTAssertEqual(files, ["0123456789abcdef.txt"])

        // A second write replaces the payload in place.
        let newer = note(story: "Updated story.")
        try store.writeDeviceSidecar(forHash: hash, note: newer, to: mount)
        XCTAssertEqual(try Data(contentsOf: expected),
                       PersonalLinerNotesStore.formatForDevice(newer))
    }

    func testWriteDeviceSidecarRefusesSymlinkedCoversDirectory() throws {
        let root = try temporaryDirectory()
        let mount = root.appendingPathComponent("mount", isDirectory: true)
        let outside = root.appendingPathComponent("outside", isDirectory: true)
        try FileManager.default.createDirectory(at: mount,
                                                withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: outside,
                                                withIntermediateDirectories: true)
        try FileManager.default.createSymbolicLink(
            at: mount.appendingPathComponent("Covers", isDirectory: true),
            withDestinationURL: outside)

        let store = PersonalLinerNotesStore(baseURL: try temporaryDirectory())
        XCTAssertThrowsError(try store.writeDeviceSidecar(
            forHash: 42, note: note(story: "Escape"), to: mount))
        let escaped = outside.appendingPathComponent(
            String(format: "%016llx.txt", UInt64(42)))
        XCTAssertFalse(FileManager.default.fileExists(atPath: escaped.path))
    }

    func testWriteDeviceSidecarRefusesExistingTargetSymlink() throws {
        let root = try temporaryDirectory()
        let mount = root.appendingPathComponent("mount", isDirectory: true)
        let covers = mount.appendingPathComponent("Covers", isDirectory: true)
        try FileManager.default.createDirectory(at: covers,
                                                withIntermediateDirectories: true)
        let victim = root.appendingPathComponent("victim.txt")
        try Data("do not touch".utf8).write(to: victim)
        let target = covers.appendingPathComponent(
            String(format: "%016llx.txt", UInt64(7)))
        try FileManager.default.createSymbolicLink(at: target,
                                                   withDestinationURL: victim)

        let store = PersonalLinerNotesStore(baseURL: try temporaryDirectory())
        XCTAssertThrowsError(try store.writeDeviceSidecar(
            forHash: 7, note: note(story: "Overwrite"), to: mount))
        XCTAssertEqual(try Data(contentsOf: victim), Data("do not touch".utf8))
    }
}
