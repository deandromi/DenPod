// DenPod companion tests — library time capsules (roadmap #17).

import XCTest
@testable import DenPodCompanion

final class LibraryTimeCapsuleTests: XCTestCase {

    private func temporaryDirectory() throws -> URL {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("DenPodTimeCapsuleTests-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        addTeardownBlock {
            try? FileManager.default.removeItem(at: directory)
        }
        return directory
    }

    private func hash(_ character: Character) -> String {
        String(repeating: String(character), count: 64)
    }

    private func track(_ character: Character,
                       title: String,
                       artist: String = "Artist",
                       album: String = "Album",
                       path: String? = nil) -> TimeCapsuleTrack {
        let hex = hash(character)
        return TimeCapsuleTrack(contentHashHex: hex,
                                path: path ?? "Music/\(title).flac",
                                title: title,
                                artist: artist,
                                album: album,
                                durationMS: 180_000)
    }

    private func playlist(_ name: String, _ hashes: [String]) -> TimeCapsulePlaylist {
        TimeCapsulePlaylist(name: name, trackHashes: hashes)
    }

    // MARK: - capture, list, load, delete

    func testCapturePersistsAndLoadsSnapshot() throws {
        let base = try temporaryDirectory()
        let store = LibraryTimeCapsuleStore(baseURL: base)
        let t = track("a", title: "Halo")
        let p = playlist("Favourites", [t.contentHashHex])
        let note = PersonalLinerNote(
            subject: .album(artist: "Beyoncé", title: "I Am"),
            story: "A note",
            updatedAtUnixSeconds: 50)

        let snapshot = try store.capture(
            label: "Before the move",
            tracks: [t],
            playlists: [p],
            listeningPlayCount: 42,
            notes: [note],
            id: "snap-1",
            capturedAtUnixSeconds: 1_000)

        XCTAssertEqual(snapshot.id, "snap-1")
        XCTAssertEqual(snapshot.label, "Before the move")
        XCTAssertEqual(snapshot.capturedAtUnixSeconds, 1_000)
        XCTAssertEqual(snapshot.tracks, [t])
        XCTAssertEqual(snapshot.playlists, [p])
        XCTAssertEqual(snapshot.listeningPlayCount, 42)
        XCTAssertEqual(snapshot.notes, [note])

        XCTAssertEqual(store.load(id: "snap-1"), snapshot)
        XCTAssertNil(store.load(id: "missing"))
        XCTAssertTrue(store.delete(id: "snap-1"))
        XCTAssertNil(store.load(id: "snap-1"))
        XCTAssertFalse(store.delete(id: "snap-1"))
    }

    func testCaptureDefaultsToFreshIDAndCurrentTime() throws {
        let base = try temporaryDirectory()
        let store = LibraryTimeCapsuleStore(baseURL: base)
        let before = UInt64(Date().timeIntervalSince1970)
        let snapshot = try store.capture(label: "Now",
                                         tracks: [],
                                         playlists: [],
                                         listeningPlayCount: 0,
                                         notes: [])
        let after = UInt64(Date().timeIntervalSince1970)
        XCTAssertFalse(snapshot.id.isEmpty)
        XCTAssertGreaterThanOrEqual(snapshot.capturedAtUnixSeconds, before)
        XCTAssertLessThanOrEqual(snapshot.capturedAtUnixSeconds, after)
    }

    func testListSnapshotsIsNewestFirst() throws {
        let base = try temporaryDirectory()
        let store = LibraryTimeCapsuleStore(baseURL: base)
        try store.capture(label: "Middle", tracks: [], playlists: [],
                          listeningPlayCount: 0, notes: [],
                          id: "mid", capturedAtUnixSeconds: 2_000)
        try store.capture(label: "Oldest", tracks: [], playlists: [],
                          listeningPlayCount: 0, notes: [],
                          id: "old", capturedAtUnixSeconds: 1_000)
        try store.capture(label: "Newest", tracks: [], playlists: [],
                          listeningPlayCount: 0, notes: [],
                          id: "new", capturedAtUnixSeconds: 3_000)

        let list = store.listSnapshots()
        XCTAssertEqual(list.map(\.id), ["new", "mid", "old"])
        XCTAssertEqual(list.map(\.label), ["Newest", "Middle", "Oldest"])
    }

    func testUnsafeIDsAreRejected() throws {
        let base = try temporaryDirectory()
        let store = LibraryTimeCapsuleStore(baseURL: base)
        XCTAssertThrowsError(try store.capture(
            label: "Bad", tracks: [], playlists: [], listeningPlayCount: 0,
            notes: [], id: "../escape", capturedAtUnixSeconds: 1))
        XCTAssertNil(store.load(id: "../escape"))
        XCTAssertFalse(store.delete(id: "../escape"))
    }

    func testSnapshotCodableRoundTripWithNotes() throws {
        let snapshot = TimeCapsuleSnapshot(
            id: "roundtrip",
            label: "Label",
            capturedAtUnixSeconds: 123,
            tracks: [track("a", title: "One")],
            playlists: [playlist("Set", [hash("a")])],
            listeningPlayCount: 9,
            notes: [PersonalLinerNote(subject: .track(contentHashHex: hash("a")),
                                      story: "Story",
                                      acquiredAt: "1999",
                                      introducedBy: "Alex",
                                      updatedAtUnixSeconds: 77)])
        let data = try JSONEncoder().encode(snapshot)
        let decoded = try JSONDecoder().decode(TimeCapsuleSnapshot.self, from: data)
        XCTAssertEqual(decoded, snapshot)
    }

    // MARK: - diff

    func testDiffReportsAddedAndRemovedTracksAndPlaylists() {
        let t1 = track("1", title: "One")
        let t2 = track("2", title: "Two")
        let t3 = track("3", title: "Three")
        let older = TimeCapsuleSnapshot(
            id: "older", label: "2020", capturedAtUnixSeconds: 1,
            tracks: [t1, t2],
            playlists: [playlist("Favourites", [hash("1")]),
                        playlist("Road Trip", [hash("2")])],
            listeningPlayCount: 10, notes: [])
        let newer = TimeCapsuleSnapshot(
            id: "newer", label: "2026", capturedAtUnixSeconds: 2,
            tracks: [t2, t3],
            playlists: [playlist("Favourites", [hash("3")]),
                        playlist("Late Night", [hash("3")])],
            listeningPlayCount: 20, notes: [])

        let diff = LibraryTimeCapsuleStore.diff(from: older, to: newer)
        XCTAssertEqual(diff.addedTracks, [t3])
        XCTAssertEqual(diff.removedTracks, [t1])
        XCTAssertEqual(diff.addedPlaylists, ["Late Night"])
        XCTAssertEqual(diff.removedPlaylists, ["Road Trip"])
    }

    func testDiffOfIdenticalSnapshotsIsEmpty() {
        let t = track("a", title: "Same")
        let snapshot = TimeCapsuleSnapshot(
            id: "same", label: "Same", capturedAtUnixSeconds: 1,
            tracks: [t], playlists: [playlist("P", [hash("a")])],
            listeningPlayCount: 3, notes: [])
        let diff = LibraryTimeCapsuleStore.diff(from: snapshot, to: snapshot)
        XCTAssertTrue(diff.addedTracks.isEmpty)
        XCTAssertTrue(diff.removedTracks.isEmpty)
        XCTAssertTrue(diff.addedPlaylists.isEmpty)
        XCTAssertTrue(diff.removedPlaylists.isEmpty)
    }

    // MARK: - reconstruction

    func testReconstructPairsArchivedHashesAndReportsMissing() {
        let t1 = track("1", title: "One")
        let t2 = track("2", title: "Two")
        let t3 = track("3", title: "Three")
        let snapshot = TimeCapsuleSnapshot(
            id: "snap", label: "L", capturedAtUnixSeconds: 1,
            tracks: [t1, t2, t3], playlists: [], listeningPlayCount: 0,
            notes: [])
        let url1 = URL(fileURLWithPath: "/archive/one.flac")
        let url3 = URL(fileURLWithPath: "/archive/three.flac")
        let archive: [ContentHash: URL] = [
            ContentHash(hash("1"))!: url1,
            ContentHash(hash("3"))!: url3,
        ]

        let result = LibraryTimeCapsuleStore.reconstruct(
            snapshot, againstArchive: archive)
        XCTAssertEqual(result.matched.count, 2)
        XCTAssertEqual(result.matched[0].0, t1)
        XCTAssertEqual(result.matched[0].1, url1)
        XCTAssertEqual(result.matched[1].0, t3)
        XCTAssertEqual(result.matched[1].1, url3)
        XCTAssertEqual(result.missing, [t2])
    }

    func testReconstructAcceptsUppercaseHashAndDropsInvalidHash() {
        let upper = TimeCapsuleTrack(contentHashHex: hash("A").uppercased(),
                                     path: "Music/a.flac", title: "A",
                                     artist: "Artist", album: "Album",
                                     durationMS: 1)
        let invalid = TimeCapsuleTrack(contentHashHex: "not-a-hash",
                                       path: "Music/b.flac", title: "B",
                                       artist: "Artist", album: "Album",
                                       durationMS: 1)
        let snapshot = TimeCapsuleSnapshot(
            id: "s", label: "L", capturedAtUnixSeconds: 1,
            tracks: [upper, invalid], playlists: [],
            listeningPlayCount: 0, notes: [])
        let url = URL(fileURLWithPath: "/archive/a.flac")
        let result = LibraryTimeCapsuleStore.reconstruct(
            snapshot, againstArchive: [ContentHash(hash("a"))!: url])
        XCTAssertEqual(result.matched.count, 1)
        XCTAssertEqual(result.matched[0].1, url)
        XCTAssertEqual(result.missing, [invalid])
    }

    func testReconstructionEquatableComparesTuples() {
        let track = track("a", title: "A")
        let url1 = URL(fileURLWithPath: "/a.flac")
        let url2 = URL(fileURLWithPath: "/b.flac")
        let a = TimeCapsuleReconstruction(matched: [(track, url1)], missing: [])
        let b = TimeCapsuleReconstruction(matched: [(track, url1)], missing: [])
        let c = TimeCapsuleReconstruction(matched: [(track, url2)], missing: [])
        let d = TimeCapsuleReconstruction(matched: [], missing: [track])
        XCTAssertEqual(a, b)
        XCTAssertNotEqual(a, c)
        XCTAssertNotEqual(a, d)
    }
}
