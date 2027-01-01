// Regression tests for the historical read-only bug hunt, companion library
// layer (C1-C8, CC7, BA1-BA5, R1-R4, V2-V12, SC* companion side).
//
// This file holds the canonical SafeMountPath containment tests (C1/C2/CC7
// core). Per-finding regression tests contributed by the parallel fix lanes
// live in the BugHuntFixTestsA..F classes at the bottom of this file.

import XCTest
@testable import DenPodCompanion

final class BugHuntCompanionFixTests: XCTestCase {

    private var root: URL!
    private var mount: URL!
    private var outside: URL!

    override func setUpWithError() throws {
        root = FileManager.default.temporaryDirectory
            .appendingPathComponent("BugHuntCompanionFixTests-\(UUID().uuidString)",
                                    isDirectory: true)
        mount = root.appendingPathComponent("mount", isDirectory: true)
        outside = root.appendingPathComponent("outside", isDirectory: true)
        try FileManager.default.createDirectory(at: mount,
                                                withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: outside,
                                                withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        try? FileManager.default.removeItem(at: root)
    }

    // MARK: - C2/CC7: parent-directory symlink escape

    func testDenpodParentSymlinkEscapeIsRefusedForWrite() throws {
        // `.denpod` inside the mount is a symlink pointing OUTSIDE the mount.
        let escaping = outside.appendingPathComponent("escaped", isDirectory: true)
        try FileManager.default.createDirectory(at: escaping,
                                                withIntermediateDirectories: true)
        let denpod = mount.appendingPathComponent(".denpod", isDirectory: true)
        try FileManager.default.createSymbolicLink(
            at: denpod, withDestinationURL: escaping)

        let target = denpod.appendingPathComponent("device.json")
        XCTAssertThrowsError(
            try SafeMountPath.createVerifiedDirectory(
                denpod, relativeTo: mount)) { error in
            guard case SafeMountPathError.symlinkComponent = error else {
                return XCTFail("expected symlinkComponent, got \(error)")
            }
        }
        XCTAssertThrowsError(
            try SafeMountPath.verifiedFileURL(target, relativeTo: mount))
        // Nothing may have been written through the escaping symlink.
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: escaping.appendingPathComponent("device.json").path))
    }

    func testDenpodParentSymlinkEscapeIsRefusedForRead() throws {
        // Plant a secret outside the mount and point `.denpod` at it.
        let secret = outside.appendingPathComponent("scrobbles.json")
        try Data("[]".utf8).write(to: secret)
        let denpod = mount.appendingPathComponent(".denpod", isDirectory: true)
        try FileManager.default.createSymbolicLink(
            at: denpod, withDestinationURL: outside)

        let target = denpod.appendingPathComponent("scrobbles.json")
        XCTAssertThrowsError(
            try SafeMountPath.readVerifiedFile(target,
                                               relativeTo: mount,
                                               maximumBytes: 1024))
        XCTAssertFalse(SafeMountPath.isContained(target, relativeTo: mount))
    }

    func testInternalSymlinkComponentIsStillRefused() throws {
        // Even a symlink that stays INSIDE the mount is refused: sidecar
        // writers must not follow any symlink component on a device volume.
        let inner = mount.appendingPathComponent("inner", isDirectory: true)
        try FileManager.default.createDirectory(at: inner,
                                                withIntermediateDirectories: true)
        let link = mount.appendingPathComponent("link", isDirectory: true)
        try FileManager.default.createSymbolicLink(
            at: link, withDestinationURL: inner)
        XCTAssertThrowsError(
            try SafeMountPath.verifiedDirectory(
                link.appendingPathComponent("sub", isDirectory: true),
                relativeTo: mount))
    }

    func testFinalComponentSymlinkIsRefused() throws {
        let real = outside.appendingPathComponent("real.json")
        try Data("{}".utf8).write(to: real)
        let denpod = mount.appendingPathComponent(".denpod", isDirectory: true)
        try FileManager.default.createDirectory(at: denpod,
                                                withIntermediateDirectories: true)
        let target = denpod.appendingPathComponent("device.json")
        try FileManager.default.createSymbolicLink(
            at: target, withDestinationURL: real)

        XCTAssertThrowsError(
            try SafeMountPath.verifiedFileURL(target, relativeTo: mount)) { error in
            guard case SafeMountPathError.symlinkTarget = error else {
                return XCTFail("expected symlinkTarget, got \(error)")
            }
        }
        XCTAssertThrowsError(
            try SafeMountPath.readVerifiedFile(target,
                                               relativeTo: mount,
                                               maximumBytes: 1024))
    }

    func testLexicalDotDotEscapeIsRefused() throws {
        let escaping = mount.appendingPathComponent("..")
            .appendingPathComponent("outside")
            .appendingPathComponent("evil.json")
        XCTAssertThrowsError(
            try SafeMountPath.verifiedFileURL(escaping, relativeTo: mount)) { error in
            guard case SafeMountPathError.outsideMount = error else {
                return XCTFail("expected outsideMount, got \(error)")
            }
        }
    }

    func testResolvedEscapeViaSymlinkedAncestorIsRefused() throws {
        // A symlinked directory inside the mount points outside; the resolved
        // path check must catch it even if the component walk were bypassed.
        let denpod = mount.appendingPathComponent(".denpod", isDirectory: true)
        try FileManager.default.createSymbolicLink(
            at: denpod, withDestinationURL: outside)
        let target = denpod.appendingPathComponent("deep")
            .appendingPathComponent("file.bin")
        XCTAssertThrowsError(
            try SafeMountPath.verifiedFileURL(target, relativeTo: mount))
    }

    // MARK: - C1: oversized / symlink lyric reads

    func testOversizedFileIsRefusedBeforeLoadingIntoMemory() throws {
        let lyrics = mount.appendingPathComponent("song.lrc")
        // 1 MiB + 1 byte of lyric data with a 1 MiB cap.
        let big = Data(repeating: 0x41, count: 1_048_577)
        try big.write(to: lyrics)

        XCTAssertThrowsError(
            try SafeMountPath.readVerifiedFile(lyrics,
                                               relativeTo: mount,
                                               maximumBytes: 1_048_576)) { error in
            guard case SafeMountPathError.fileTooLarge = error else {
                return XCTFail("expected fileTooLarge, got \(error)")
            }
        }
    }

    func testSymlinkedLyricFileIsRefused() throws {
        let real = outside.appendingPathComponent("real.lrc")
        try Data("[00:01.00] hello".utf8).write(to: real)
        let link = mount.appendingPathComponent("song.lrc")
        try FileManager.default.createSymbolicLink(
            at: link, withDestinationURL: real)

        XCTAssertThrowsError(
            try SafeMountPath.readVerifiedFile(link,
                                               relativeTo: mount,
                                               maximumBytes: 1_048_576)) { error in
            guard case SafeMountPathError.symlinkTarget = error else {
                return XCTFail("expected symlinkTarget, got \(error)")
            }
        }
    }

    func testNonRegularFileIsRefused() throws {
        let directory = mount.appendingPathComponent("directory.lrc",
                                                     isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        XCTAssertThrowsError(
            try SafeMountPath.readVerifiedFile(directory,
                                               relativeTo: mount,
                                               maximumBytes: 1024)) { error in
            guard case SafeMountPathError.notRegularFile = error else {
                return XCTFail("expected notRegularFile, got \(error)")
            }
        }
    }

    // MARK: - positive paths (no false positives)

    func testOrdinaryContainedReadAndWriteSucceed() throws {
        let denpod = mount.appendingPathComponent(".denpod", isDirectory: true)
        let verified = try SafeMountPath.createVerifiedDirectory(denpod,
                                                                 relativeTo: mount)
        XCTAssertEqual(verified.standardizedFileURL.path,
                       denpod.standardizedFileURL.path)

        let target = denpod.appendingPathComponent("device.json")
        let verifiedTarget = try SafeMountPath.verifiedFileURL(target,
                                                               relativeTo: mount)
        try Data("{}".utf8).write(to: verifiedTarget)

        let data = try SafeMountPath.readVerifiedFile(verifiedTarget,
                                                      relativeTo: mount,
                                                      maximumBytes: 1024)
        XCTAssertEqual(data, Data("{}".utf8))
        XCTAssertTrue(SafeMountPath.isContained(verifiedTarget,
                                                relativeTo: mount))
    }

    func testNotYetExistingDeepPathIsContained() throws {
        // Writers routinely target directories that do not exist yet; the
        // helper must verify the existing prefix and allow creation inside.
        let deep = mount.appendingPathComponent("a")
            .appendingPathComponent("b")
            .appendingPathComponent("c", isDirectory: true)
        let verified = try SafeMountPath.createVerifiedDirectory(deep,
                                                                 relativeTo: mount)
        XCTAssertTrue(FileManager.default.fileExists(atPath: verified.path))
    }

    func testPathOutsideMountLexicallyIsRefused() throws {
        let stranger = outside.appendingPathComponent("file.json")
        XCTAssertThrowsError(
            try SafeMountPath.verifiedFileURL(stranger, relativeTo: mount)) { error in
            guard case SafeMountPathError.outsideMount = error else {
                return XCTFail("expected outsideMount, got \(error)")
            }
        }
        XCTAssertFalse(SafeMountPath.isContained(stranger, relativeTo: mount))
    }

    func testMountItselfIsContained() throws {
        XCTAssertNoThrow(
            try SafeMountPath.verifiedDirectory(mount, relativeTo: mount))
    }
}

// MARK: - Lane A regression tests (merged from BugHuntFixFragmentA.swift)

// DenPod companion — regression tests for the fragment-A bug-hunt fixes.
//
// One test per register finding, named for the finding:
//   P1  — leading-dot `.lrc` derivation now matches the firmware
//         (`den_library_bridge_load_lrc`: a dot counts as the extension
//         separator only strictly inside the last path component).
//   AE2 — the ID3v2.2 tag-header size is syncsafe, so the frame walk cannot
//         extend into the audio bytes past the declared tag.
//   C1  — lyric reads refuse symlink targets and cap the size before any
//         bytes are mapped; sidecar lookups never vend a symlink.
//   SC3 — a sidecar the device already holds for a kept track occupies its
//         stem, so a second track's copy is refused by name and successive
//         syncs no longer alternate the winner.
//   SC4 — a lyrics rename onto an existing destination sidecar is refused by
//         name instead of planned blindly, and the old stem is left to the
//         mirror rule, so the next plan converges.
//
// Fixtures live in `FileManager.default.temporaryDirectory` under a UUID path
// and are removed in `defer`. No network, no randomness beyond the UUID.


final class BugHuntFixTestsA: XCTestCase {

    // MARK: - helpers

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func track(_ value: Int, path: String, bytes: UInt64 = 1_000)
        -> Track
    {
        Track(contentHash: hash(value), path: path, bytes: bytes,
              format: .flac, sampleRate: 44_100, bitDepth: 16)
    }

    private func supply(_ text: String) -> LyricsSupply {
        DenPodLyrics.prepare(text: text).supply!
    }

    private func snapshot(_ entries: [DeviceEntry] = [],
                          lyrics: [LyricsDeviceEntry] = [],
                          free: UInt64 = 1_000_000) -> DeviceSnapshot {
        DeviceSnapshot(entries: entries, freeBytes: free,
                       lyricsEntries: lyrics)
    }

    /// A fresh sandbox directory, removed when the test scope exits.
    private func sandbox(_ label: String) throws -> URL {
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-fragment-a-\(label)-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: url,
                                                withIntermediateDirectories: true)
        return url
    }

    private func be32(_ value: UInt32) -> [UInt8] {
        [UInt8((value >> 24) & 0xFF), UInt8((value >> 16) & 0xFF),
         UInt8((value >> 8) & 0xFF), UInt8(value & 0xFF)]
    }

    private func be24(_ value: Int) -> [UInt8] {
        [UInt8((value >> 16) & 0xFF), UInt8((value >> 8) & 0xFF),
         UInt8(value & 0xFF)]
    }

    private func syncsafe(_ value: Int) -> [UInt8] {
        [UInt8((value >> 21) & 0x7F), UInt8((value >> 14) & 0x7F),
         UInt8((value >> 7) & 0x7F), UInt8(value & 0x7F)]
    }

    /// An ID3v2.3 tag whose only frame is a UTF-8 `USLT` carrying `text`.
    private func id3v23LyricsFile(text: String) -> Data {
        var body: [UInt8] = [3] + Array("eng".utf8) + [0]
        body += Array(text.utf8)
        let frame: [UInt8] = Array("USLT".utf8) + be32(UInt32(body.count))
            + [0, 0] + body
        return Data(Array("ID3".utf8) + [3, 0, 0] + syncsafe(frame.count)
            + frame)
    }

    /// A v2.2 `ULT` frame: three-letter id, 24-bit plain size, no flags.
    private func ultFrame(text: String) -> [UInt8] {
        var payload: [UInt8] = [3] + Array("eng".utf8) + [0]
        payload += Array(text.utf8)
        return Array("ULT".utf8) + be24(payload.count) + payload
    }

    // MARK: - P1: the leading-dot derivation matches the firmware

    func testDevicePathLeadingDotStartsTheNameNotAnExtension() throws {
        // The register's case: the firmware derives `/Music/.song.lrc` for
        // `/Music/.song` (slash stored as `i+1`, truncate only when
        // `last_dot > last_slash`); the companion once derived `/Music/.lrc`.
        XCTAssertEqual(DenPodLyrics.devicePath(forTrackPath: "/Music/.song"),
                       "/Music/.song.lrc")
        XCTAssertEqual(DenPodLyrics.devicePath(forTrackPath: ".song"),
                       ".song.lrc")
        // A leading dot plus a real extension: the real extension separator
        // is the last dot, which is not at the component start.
        XCTAssertEqual(DenPodLyrics.devicePath(forTrackPath: "Music/.song.mp3"),
                       "Music/.song.lrc")
        // A dot later in the component still separates the extension.
        XCTAssertEqual(DenPodLyrics.devicePath(forTrackPath: "Music/.a.b"),
                       "Music/.a.lrc")
    }

    func testDevicePathOrdinaryNamesKeepTheirDerivation() throws {
        XCTAssertEqual(DenPodLyrics.devicePath(forTrackPath: "song.mp3"),
                       "song.lrc")
        XCTAssertEqual(DenPodLyrics.devicePath(forTrackPath: "dir.with.dot/song"),
                       "dir.with.dot/song.lrc")
        XCTAssertEqual(DenPodLyrics.devicePath(forTrackPath: "noext"),
                       "noext.lrc")
        XCTAssertEqual(DenPodLyrics.devicePath(forTrackPath: "Music/a.b.mp3"),
                       "Music/a.b.lrc")
        XCTAssertEqual(DenPodLyrics.devicePath(forTrackPath: "My.Music/song"),
                       "My.Music/song.lrc")
    }

    // MARK: - AE2: the v2.2 tag-header size is syncsafe

    func testID3v22TagHeaderSizeIsSyncsafe() throws {
        // A compliant v2.2 tag of 200 bytes: syncsafe encodes 200 as
        // `00 00 01 48`, which read as plain big-endian is 328 — past the
        // declared tag and into the bytes that follow. The walk must stop at
        // the declared end either way.
        let declared = 200
        XCTAssertEqual(be32(UInt32(0x00000148)), [0x00, 0x00, 0x01, 0x48])
        let header = Array("ID3".utf8) + [2, 0, 0] + syncsafe(declared)

        // A real `ULT` inside the declared tag is found, and the fake frame
        // trailing the tag is never reached.
        let real = ultFrame(text: "[00:01.00]v22real")
        var withReal = header + real
        withReal += Array(repeating: UInt8(0), count: declared - real.count)
        withReal += ultFrame(text: "[00:09.00]v22fake")
        XCTAssertEqual(DenPodLyrics.embeddedLyrics(in: Data(withReal)),
                       "[00:01.00]v22real")

        // With no frame inside the declared tag, the trailing fake is audio
        // bytes, not lyrics: the walk stops at the syncsafe boundary. (Reading
        // the header as plain big-endian used to walk into it and answer the
        // fake.)
        var withoutReal = header
        withoutReal += Array(repeating: UInt8(0), count: declared)
        withoutReal += ultFrame(text: "[00:09.00]v22fake")
        XCTAssertGreaterThan(withoutReal.count, 10 + declared)
        XCTAssertNil(DenPodLyrics.embeddedLyrics(in: Data(withoutReal)))
    }

    // MARK: - C1: lyric reads refuse symlinks and cap the size first

    func testEmbeddedLyricsAtRefusesSymlinksAndCapsTheSize() throws {
        let root = try sandbox("c1")
        defer { try? FileManager.default.removeItem(at: root) }

        let real = root.appendingPathComponent("real.mp3")
        try id3v23LyricsFile(text: "[00:01.00]embedded").write(to: real)
        XCTAssertEqual(DenPodLyrics.embeddedLyrics(at: real),
                       "[00:01.00]embedded")

        // A symlink to the file is refused, not followed.
        let link = root.appendingPathComponent("link.mp3")
        try FileManager.default.createSymbolicLink(at: link,
                                                   withDestinationURL: real)
        XCTAssertNil(DenPodLyrics.embeddedLyrics(at: link))

        // A dangling symlink is refused too (lstat, not a follow).
        let dangling = root.appendingPathComponent("dangling.mp3")
        try FileManager.default.createSymbolicLink(
            at: dangling,
            withDestinationURL: root.appendingPathComponent("missing.mp3"))
        XCTAssertNil(DenPodLyrics.embeddedLyrics(at: dangling))

        // A non-regular file is refused.
        let directory = root.appendingPathComponent("directory.mp3",
                                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: false)
        XCTAssertNil(DenPodLyrics.embeddedLyrics(at: directory))

        // The size is checked from resource values before anything is read.
        XCTAssertNil(DenPodLyrics.embeddedLyrics(at: real, maximumBytes: 4))
        XCTAssertEqual(DenPodLyrics.embeddedLyrics(at: real,
                                                   maximumBytes: 1_000_000),
                       "[00:01.00]embedded")
    }

    func testEmbeddedLyricsAtMountOverloadVerifiesContainment() throws {
        let root = try sandbox("c1-mount")
        defer { try? FileManager.default.removeItem(at: root) }
        let mount = root.appendingPathComponent("mount", isDirectory: true)
        let outside = root.appendingPathComponent("outside", isDirectory: true)
        try FileManager.default.createDirectory(at: mount,
                                                withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: outside,
                                                withIntermediateDirectories: true)

        let real = mount.appendingPathComponent("real.mp3")
        try id3v23LyricsFile(text: "[00:01.00]mounted").write(to: real)
        let secret = outside.appendingPathComponent("secret.mp3")
        try id3v23LyricsFile(text: "[00:09.00]secret").write(to: secret)

        // A file inside the mount reads normally.
        XCTAssertEqual(
            DenPodLyrics.embeddedLyrics(at: real, relativeTo: mount),
            "[00:01.00]mounted")

        // A file outside the mount is refused, lexically and through `..`.
        XCTAssertNil(DenPodLyrics.embeddedLyrics(at: secret, relativeTo: mount))
        let escaped = URL(fileURLWithPath: mount.path + "/../outside/secret.mp3")
        XCTAssertNil(DenPodLyrics.embeddedLyrics(at: escaped, relativeTo: mount))

        // A symlinked parent chain inside the mount is refused.
        let link = mount.appendingPathComponent("link", isDirectory: true)
        try FileManager.default.createSymbolicLink(at: link,
                                                   withDestinationURL: outside)
        XCTAssertNil(DenPodLyrics.embeddedLyrics(
            at: link.appendingPathComponent("secret.mp3"), relativeTo: mount))

        // A symlinked final target inside the mount is refused.
        let alias = mount.appendingPathComponent("alias.mp3")
        try FileManager.default.createSymbolicLink(at: alias,
                                                   withDestinationURL: real)
        XCTAssertNil(DenPodLyrics.embeddedLyrics(at: alias, relativeTo: mount))
    }

    func testSidecarURLNeverVendsASymlink() throws {
        // Each scenario gets its own directory: the default APFS volume is
        // case-insensitive, so "Song.LRC" (real file) and "Song.lrc"
        // (symlink) cannot coexist in one directory.
        let root = try sandbox("c1-sidecar")
        defer { try? FileManager.default.removeItem(at: root) }
        let target = root.appendingPathComponent("target.lrc")
        try Data("[00:09.00]target".utf8).write(to: target)

        // When the only candidate is a symlink, there is no sidecar.
        let linkDir = root.appendingPathComponent("link", isDirectory: true)
        try FileManager.default.createDirectory(at: linkDir,
                                                withIntermediateDirectories: true)
        try Data("audio".utf8).write(to: linkDir.appendingPathComponent("Song.flac"))
        try FileManager.default.createSymbolicLink(
            at: linkDir.appendingPathComponent("Song.lrc"),
            withDestinationURL: target)
        XCTAssertNil(DenPodLyrics.sidecarURL(
            forAudioURL: linkDir.appendingPathComponent("Song.flac")))

        // A recased but real sidecar is still found.
        let recasedDir = root.appendingPathComponent("recased", isDirectory: true)
        try FileManager.default.createDirectory(at: recasedDir,
                                                withIntermediateDirectories: true)
        try Data("audio".utf8).write(to: recasedDir.appendingPathComponent("Song.flac"))
        try Data("[00:01.00]real".utf8)
            .write(to: recasedDir.appendingPathComponent("Song.LRC"))
        XCTAssertEqual(DenPodLyrics.sidecarURL(
            forAudioURL: recasedDir.appendingPathComponent("Song.flac"))?
            .lastPathComponent, "Song.LRC")

        // An ordinary real sidecar is still found.
        let plainDir = root.appendingPathComponent("plain", isDirectory: true)
        try FileManager.default.createDirectory(at: plainDir,
                                                withIntermediateDirectories: true)
        try Data("audio".utf8).write(to: plainDir.appendingPathComponent("Plain.flac"))
        try Data("[00:01.00]plain".utf8)
            .write(to: plainDir.appendingPathComponent("Plain.lrc"))
        XCTAssertEqual(DenPodLyrics.sidecarURL(
            forAudioURL: plainDir.appendingPathComponent("Plain.flac"))?
            .lastPathComponent, "Plain.lrc")
    }

    // MARK: - SC3: a held sidecar occupies its stem

    func testExistingSidecarOccupiesTheStemAgainstASecondTrack() throws {
        let first = supply("[00:01.00]first")
        let second = supply("[00:02.00]second")
        let library = [track(1, path: "Music/song.flac"),
                       track(2, path: "Music/song.mp3")]
        let audio = [DeviceEntry(sourceHash: hash(1), path: "Music/song.flac",
                                 bytes: 1),
                     DeviceEntry(sourceHash: hash(2), path: "Music/song.mp3",
                                 bytes: 1)]
        let supplies = [hash(1): first, hash(2): second]

        // The device holds the first track's words at the shared stem, so the
        // second track's copy is refused by name and nothing is planned.
        let device = snapshot(audio, lyrics: [
            LyricsDeviceEntry(sourceHash: first.contentHash,
                              path: "Music/song.lrc", bytes: first.bytes),
        ])
        let plan = SyncPlanner.plan(library: library, device: device,
                                    lyricsByTrack: supplies)
        XCTAssertTrue(plan.items.isEmpty, "\(plan.items)")
        XCTAssertEqual(plan.refusals, [
            .transferOntoHeldPath(heldPath: "Music/song.lrc",
                                  path: "Music/song.lrc"),
        ])

        // Re-planning the same state refuses the same line: the winner is
        // stable across syncs, not alternating.
        let again = SyncPlanner.plan(library: library, device: device,
                                     lyricsByTrack: supplies)
        XCTAssertEqual(again.items, plan.items)
        XCTAssertEqual(again.refusals, plan.refusals)

        // The mirror image: the device holds the second track's words, so the
        // first track's copy is the one refused. The device's held bytes
        // decide, not the sync order.
        let flipped = snapshot(audio, lyrics: [
            LyricsDeviceEntry(sourceHash: second.contentHash,
                              path: "Music/song.lrc", bytes: second.bytes),
        ])
        let flippedPlan = SyncPlanner.plan(library: library, device: flipped,
                                           lyricsByTrack: supplies)
        XCTAssertTrue(flippedPlan.items.isEmpty, "\(flippedPlan.items)")
        XCTAssertEqual(flippedPlan.refusals, [
            .transferOntoHeldPath(heldPath: "Music/song.lrc",
                                  path: "Music/song.lrc"),
        ])
    }

    // MARK: - SC4: a rename onto an existing destination sidecar

    func testLyricsRenameOntoExistingDestinationIsRefusedAndConverges() throws {
        let lyrics = supply("[00:01.00]sung")

        // Sync 1: the track renames old→new; the device holds the matching
        // sidecar at the old stem and a stale sidecar at the new stem.
        let device = snapshot(
            [DeviceEntry(sourceHash: hash(1), path: "Music/old.flac", bytes: 1)],
            lyrics: [
                LyricsDeviceEntry(sourceHash: lyrics.contentHash,
                                  path: "Music/old.lrc", bytes: lyrics.bytes),
                LyricsDeviceEntry(sourceHash: hash(77), path: "Music/new.lrc",
                                  bytes: 12),
            ])
        let plan = SyncPlanner.plan(library: [track(1, path: "Music/new.flac")],
                                    device: device,
                                    lyricsByTrack: [hash(1): lyrics])

        // The audio rename runs; the lyrics rename onto the occupied
        // destination is refused by name rather than planned blindly.
        XCTAssertEqual(plan.items.map(\.path),
                       ["Music/old.lrc", "Music/new.flac"])
        XCTAssertEqual(plan.items.map(\.action),
                       [.remove, .rename(from: "Music/old.flac")])
        XCTAssertEqual(plan.refusals, [
            .renameOntoHeldPath(heldPath: "Music/new.lrc",
                                path: "Music/new.lrc"),
        ])
        // The refused rename moves nothing, so the stale sidecar at the old
        // stem is handled by the ordinary mirror rule.
        XCTAssertTrue(plan.items.contains {
            $0.action == .remove && $0.path == "Music/old.lrc"
        })

        // Sync 2, from what sync 1 left: the audio holds the new path and the
        // stale destination sidecar is still there, so the words go as an
        // ordinary copy — the sync converges instead of failing forever.
        let after = snapshot(
            [DeviceEntry(sourceHash: hash(1), path: "Music/new.flac", bytes: 1)],
            lyrics: [LyricsDeviceEntry(sourceHash: hash(77),
                                       path: "Music/new.lrc", bytes: 12)])
        let next = SyncPlanner.plan(library: [track(1, path: "Music/new.flac")],
                                    device: after,
                                    lyricsByTrack: [hash(1): lyrics])
        XCTAssertEqual(next.items.map(\.path), ["Music/new.lrc"])
        XCTAssertEqual(next.items[0].action, .copy)
        XCTAssertEqual(next.items[0].sourceHash, lyrics.contentHash)
        XCTAssertTrue(next.refusals.isEmpty)
    }

    func testLyricsRenameWithAFreeDestinationStillMoves() throws {
        // Guard for the SC4 occupancy seed: a rename whose destination
        // sidecar the device does not hold is unaffected.
        let lyrics = supply("[00:01.00]sung")
        let device = snapshot(
            [DeviceEntry(sourceHash: hash(1), path: "Music/old.flac", bytes: 1)],
            lyrics: [LyricsDeviceEntry(sourceHash: lyrics.contentHash,
                                       path: "Music/old.lrc",
                                       bytes: lyrics.bytes)])
        let plan = SyncPlanner.plan(library: [track(1, path: "Music/new.flac")],
                                    device: device,
                                    lyricsByTrack: [hash(1): lyrics])
        XCTAssertEqual(plan.items.map(\.path),
                       ["Music/new.flac", "Music/new.lrc"])
        XCTAssertEqual(plan.items[1].action, .rename(from: "Music/old.lrc"))
        XCTAssertTrue(plan.refusals.isEmpty)
    }
}

// MARK: - Lane B regression tests (merged from BugHuntFixFragmentB.swift)

// DenPod companion tests — bug-hunt fix fragment B: fail-closed JSON stores
// (BA1 box sets, V2 memory pins, V9 mastering vault), overflow-safe envelope
// alignment (V5a) and verbatim M3U path export (BA-P3/BA3).


final class BugHuntFixTestsB: XCTestCase {

    // MARK: - fixtures

    private func temporaryDirectory(_ prefix: String) throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("\(prefix)-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir,
                                                withIntermediateDirectories: true)
        return dir
    }

    private func sampleBoxSet(id: String = "box-1",
                              updatedAt: UInt64 = 100) -> DigitalBoxSet {
        DigitalBoxSet(
            id: id, title: "Road to Red", artist: "King Crimson",
            era: "1973-1974", description: "Studio and live.",
            coverAssetPath: nil,
            items: [
                BoxSetItem(id: "\(id)-studio", kind: .studioAlbum,
                           title: "Larks' Tongues in Aspic",
                           trackHashes: ["t1", "t2"])
            ],
            updatedAtUnixSeconds: updatedAt)
    }

    private func exportBoxSet(hashes: [String]) -> DigitalBoxSet {
        DigitalBoxSet(
            id: "b", title: "T", artist: "Artist",
            items: [
                BoxSetItem(id: "1", kind: .studioAlbum, title: "Album",
                           trackHashes: hashes)
            ])
    }

    private func samplePin(id: String = "pin-1",
                           positionMS: UInt32 = 84_000,
                           sequence: UInt32? = 7) -> MemoryPin {
        MemoryPin(id: id, contentHashLow: 0x1111_2222_3333_4444,
                  trackTitle: "Dawn Chorus", artist: "Boards of Canada",
                  album: "Geogaddi", positionMS: positionMS,
                  sequence: sequence, isSpoken: false, caption: nil,
                  createdAtUnixSeconds: 1_760_000_000)
    }

    private func sampleGroup(id: String = "g1") -> VaultTrackGroup {
        VaultTrackGroup(
            id: id, canonicalTitle: "The Rainbow", artist: "Talk Talk",
            album: "Spirit of Eden",
            editions: [
                VaultEdition(id: "\(id)-ref", label: "1988 Original CD",
                             year: 1988, contentHashHex: "hash-a",
                             timeOffsetMS: 0, gainAdjustmentDB: 0,
                             dynamicsScore: 140)
            ])
    }

    private func makeEnvelope(count: Int = 64) -> [Float] {
        (0..<count).map { index -> Float in
            let x = Double(index)
            let primary: Double = 0.6 * abs(sin(x * 0.37))
            let secondary: Double = 0.15 * cos(x * 0.11)
            let value: Double = 0.2 + primary + secondary
            return Float(value)
        }
    }

    // MARK: - BA1: box-set store fails closed on a corrupt file

    func testBoxSetStrictLoadMissingFileIsEmptyAndNormalWritesStillWork() throws {
        let dir = try temporaryDirectory("DenPodBBoxSets")
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = DigitalBoxSetStore(baseURL: dir)

        XCTAssertEqual(try store.loadAllStrict(), [])
        XCTAssertTrue(store.loadAll().isEmpty)

        let first = sampleBoxSet(id: "box-1", updatedAt: 100)
        let second = sampleBoxSet(id: "box-2", updatedAt: 200)
        try store.save(first)
        try store.save(second)
        XCTAssertEqual(try store.loadAllStrict(), [first, second])

        try store.delete(id: "box-1")
        XCTAssertEqual(try store.loadAllStrict(), [second])
        // Deleting an identifier that is not stored stays a no-op.
        try store.delete(id: "missing")
        XCTAssertEqual(try store.loadAllStrict(), [second])
    }

    func testBoxSetCorruptFileStrictLoadThrowsAndWritesRefuseToClobber() throws {
        let dir = try temporaryDirectory("DenPodBBoxSets")
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = DigitalBoxSetStore(baseURL: dir)
        let corrupt = Data("not json".utf8)
        try corrupt.write(to: store.fileURL)

        // The safe load keeps its non-throwing contract...
        XCTAssertTrue(store.loadAll().isEmpty)
        // ...while the strict load surfaces the corruption explicitly.
        XCTAssertThrowsError(try store.loadAllStrict()) { error in
            XCTAssertEqual(error as? DigitalBoxSetStoreError,
                           .corruptFile(store.fileURL))
        }
        XCTAssertThrowsError(try store.save(sampleBoxSet(id: "fresh"))) { error in
            XCTAssertEqual(error as? DigitalBoxSetStoreError,
                           .corruptFile(store.fileURL))
        }
        XCTAssertThrowsError(try store.delete(id: "fresh")) { error in
            XCTAssertEqual(error as? DigitalBoxSetStoreError,
                           .corruptFile(store.fileURL))
        }
        // The recoverable bytes are still on disk, untouched.
        XCTAssertEqual(try Data(contentsOf: store.fileURL), corrupt)
    }

    func testBoxSetZeroByteFileIsCorruptNotEmpty() throws {
        let dir = try temporaryDirectory("DenPodBBoxSets")
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = DigitalBoxSetStore(baseURL: dir)
        try Data().write(to: store.fileURL)

        XCTAssertTrue(store.loadAll().isEmpty)
        XCTAssertThrowsError(try store.loadAllStrict()) { error in
            XCTAssertEqual(error as? DigitalBoxSetStoreError,
                           .corruptFile(store.fileURL))
        }
        XCTAssertThrowsError(try store.save(sampleBoxSet(id: "fresh")))
        XCTAssertEqual(try Data(contentsOf: store.fileURL).count, 0)
    }

    func testBoxSetUnreadableExistingFileThrowsUnreadable() throws {
        let dir = try temporaryDirectory("DenPodBBoxSets")
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = DigitalBoxSetStore(baseURL: dir)
        // A directory sitting where the store file should be exists but
        // cannot be read as data.
        try FileManager.default.createDirectory(at: store.fileURL,
                                                withIntermediateDirectories: true)

        XCTAssertTrue(store.loadAll().isEmpty)
        XCTAssertThrowsError(try store.loadAllStrict()) { error in
            XCTAssertEqual(error as? DigitalBoxSetStoreError,
                           .unreadableFile(store.fileURL))
        }
        XCTAssertThrowsError(try store.save(sampleBoxSet(id: "fresh"))) { error in
            XCTAssertEqual(error as? DigitalBoxSetStoreError,
                           .unreadableFile(store.fileURL))
        }
    }

    // MARK: - BA-P3: M3U export preserves valid path characters

    func testExportPreservesValidPathCharactersVerbatim() {
        let store = DigitalBoxSetStore(
            baseURL: FileManager.default.temporaryDirectory)
        let boxSet = exportBoxSet(hashes: ["h1", "h2", "h3", "h4"])
        let paths: [String: String] = [
            "h1": "Music/my  song .mp3",   // repeated space + space before dot
            "h2": " Music/leading.mp3",     // leading space
            "h3": "Music/trailing.mp3 ",    // trailing space
            "h4": "Music/#1.mp3"            // '#' not at line start
        ]
        let playlist = store.exportDevicePlaylist(boxSet) { paths[$0] }
        let expected = [
            "#EXTM3U",
            "#EXTINF:-1,Artist - Album",
            "Music/my  song .mp3",
            "#EXTINF:-1,Artist - Album",
            " Music/leading.mp3",
            "#EXTINF:-1,Artist - Album",
            "Music/trailing.mp3 ",
            "#EXTINF:-1,Artist - Album",
            "Music/#1.mp3"
        ].joined(separator: "\n") + "\n"
        XCTAssertEqual(playlist, expected)
    }

    func testExportRefusesLineBreakAndLeadingHashPaths() {
        let store = DigitalBoxSetStore(
            baseURL: FileManager.default.temporaryDirectory)
        let boxSet = exportBoxSet(hashes: ["h1", "h2", "h3", "h4", "h5", "h6", "h7"])
        let paths: [String: String] = [
            "h1": "Music/a\nb.mp3",        // LF injection
            "h2": "Music/a\rb.mp3",        // CR injection
            "h3": "Music/a\r\nb.mp3",      // CRLF injection
            "h4": "#comment.mp3",          // leading '#' reads as a comment
            "h5": "#EXTINF:-1,injected",   // leading '#' reads as a directive
            "h6": "",                      // empty path
            "h7": "Music/ok.mp3"
        ]
        let playlist = store.exportDevicePlaylist(boxSet) { paths[$0] }
        // Refused paths emit no line at all — label included — so nothing is
        // altered into a nonexistent path and nothing can inject lines.
        let expected = [
            "#EXTM3U",
            "#EXTINF:-1,Artist - Album",
            "Music/ok.mp3"
        ].joined(separator: "\n") + "\n"
        XCTAssertEqual(playlist, expected)
        XCTAssertFalse(playlist.contains("a b.mp3"))
        let hashLines = playlist.split(separator: "\n").filter {
            $0.hasPrefix("#") && !$0.hasPrefix("#EXTM3U") && !$0.hasPrefix("#EXTINF")
        }
        XCTAssertTrue(hashLines.isEmpty)
    }

    func testExportEmitsCallerResolvedPathsVerbatimWithoutRemapping() {
        // BA3 contract: the library performs no hash-to-destination mapping of
        // its own; it emits exactly what the caller's closure returns, so the
        // caller must pass effective device destinations.
        let store = DigitalBoxSetStore(
            baseURL: FileManager.default.temporaryDirectory)
        let boxSet = exportBoxSet(hashes: ["abc"])
        let playlist = store.exportDevicePlaylist(boxSet) { hash in
            hash == "abc" ? "Music/song.mp3" : nil
        }
        XCTAssertEqual(playlist, [
            "#EXTM3U",
            "#EXTINF:-1,Artist - Album",
            "Music/song.mp3"
        ].joined(separator: "\n") + "\n")
        XCTAssertFalse(playlist.contains(".m4a"))
    }

    // MARK: - V2: memory-pin store fails closed on a corrupt file

    func testPinStrictLoadMissingFileIsEmptyAndNormalWritesStillWork() throws {
        let dir = try temporaryDirectory("DenPodBPins")
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MemoryPinStore(baseURL: dir)

        XCTAssertEqual(try store.loadAllStrict(), [])

        let pin = samplePin(id: "p1")
        try store.add(pin)
        XCTAssertEqual(try store.loadAllStrict(), [pin])

        try store.updateCaption(id: "p1", caption: "chorus")
        XCTAssertEqual(try store.loadAllStrict().first?.caption, "chorus")

        let devicePin = DeviceMemoryPin(contentHashLow: 200, positionMS: 2_000,
                                        sequence: 2, isSpoken: true)
        let added = try store.importDevicePins([devicePin]) { _ in
            ("Eden", "Talk Talk", nil)
        }
        XCTAssertEqual(added, 1)
        XCTAssertEqual(try store.loadAllStrict().count, 2)

        try store.delete(id: "p1")
        XCTAssertEqual(try store.loadAllStrict().count, 1)
        try store.delete(id: "missing")
        XCTAssertEqual(try store.loadAllStrict().count, 1)
    }

    func testPinCorruptFileStrictLoadThrowsAndAllWritesRefuse() throws {
        let dir = try temporaryDirectory("DenPodBPins")
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MemoryPinStore(baseURL: dir)
        let corrupt = Data("not json".utf8)
        try corrupt.write(to: store.pinsFileURL)

        XCTAssertTrue(store.loadAll().isEmpty)
        XCTAssertThrowsError(try store.loadAllStrict()) { error in
            XCTAssertEqual(error as? MemoryPinStoreError,
                           .corruptFile(store.pinsFileURL))
        }
        XCTAssertThrowsError(try store.add(samplePin(id: "fresh"))) { error in
            XCTAssertEqual(error as? MemoryPinStoreError,
                           .corruptFile(store.pinsFileURL))
        }
        XCTAssertThrowsError(try store.updateCaption(id: "fresh", caption: "x"))
        XCTAssertThrowsError(try store.delete(id: "fresh"))
        XCTAssertThrowsError(try store.importDevicePins(
            [DeviceMemoryPin(contentHashLow: 1, positionMS: 1_000, sequence: 1)],
            resolveTrack: { _ in ("Track", "Artist", nil) }))
        XCTAssertEqual(try Data(contentsOf: store.pinsFileURL), corrupt)
    }

    func testPinZeroByteFileIsCorruptNotEmpty() throws {
        let dir = try temporaryDirectory("DenPodBPins")
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MemoryPinStore(baseURL: dir)
        try Data().write(to: store.pinsFileURL)

        XCTAssertTrue(store.loadAll().isEmpty)
        XCTAssertThrowsError(try store.loadAllStrict()) { error in
            XCTAssertEqual(error as? MemoryPinStoreError,
                           .corruptFile(store.pinsFileURL))
        }
        XCTAssertThrowsError(try store.add(samplePin(id: "fresh")))
        XCTAssertEqual(try Data(contentsOf: store.pinsFileURL).count, 0)
    }

    func testPinUnreadableExistingFileThrowsUnreadable() throws {
        let dir = try temporaryDirectory("DenPodBPins")
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MemoryPinStore(baseURL: dir)
        try FileManager.default.createDirectory(at: store.pinsFileURL,
                                                withIntermediateDirectories: true)

        XCTAssertTrue(store.loadAll().isEmpty)
        XCTAssertThrowsError(try store.loadAllStrict()) { error in
            XCTAssertEqual(error as? MemoryPinStoreError,
                           .unreadableFile(store.pinsFileURL))
        }
        XCTAssertThrowsError(try store.add(samplePin(id: "fresh"))) { error in
            XCTAssertEqual(error as? MemoryPinStoreError,
                           .unreadableFile(store.pinsFileURL))
        }
    }

    // MARK: - V9: mastering vault zero-byte file fails closed

    func testVaultZeroByteFileThrowsInsteadOfLoadingEmpty() throws {
        let dir = try temporaryDirectory("DenPodBVault")
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MasteringVaultStore(baseURL: dir)

        // A missing file is still an empty vault.
        XCTAssertEqual(try store.load(), [])

        try Data().write(to: store.fileURL)
        XCTAssertThrowsError(try store.load()) { error in
            XCTAssertTrue(error is DecodingError)
        }
        // Every read-modify-write operation loads first, so all of them
        // refuse and none overwrites the zero-byte file.
        XCTAssertThrowsError(try store.upsert(sampleGroup()))
        XCTAssertThrowsError(try store.addEdition(
            VaultEdition(id: "e", label: "L", contentHashHex: "h"),
            toGroupID: "g1"))
        XCTAssertThrowsError(try store.removeGroup(id: "g1"))
        XCTAssertThrowsError(try store.group(id: "g1"))
        XCTAssertEqual(try Data(contentsOf: store.fileURL).count, 0)
    }

    func testVaultCorruptJSONRefusesReadModifyWriteWithoutClobbering() throws {
        let dir = try temporaryDirectory("DenPodBVault")
        defer { try? FileManager.default.removeItem(at: dir) }
        let store = MasteringVaultStore(baseURL: dir)
        let corrupt = Data("{ not valid json".utf8)
        try corrupt.write(to: store.fileURL)

        XCTAssertThrowsError(try store.load())
        XCTAssertThrowsError(try store.upsert(sampleGroup()))
        XCTAssertThrowsError(try store.removeGroup(id: "g1"))
        XCTAssertEqual(try Data(contentsOf: store.fileURL), corrupt)
    }

    // MARK: - V5a: alignEnvelopes cannot trap on huge hopMS

    func testAlignEnvelopesHugeHopMSClampsInsteadOfTrapping() {
        let base = makeEnvelope()
        // Same shapes as the existing shift tests: a three-step delay wins
        // the correlation search, so bestLag is +3 / -3 respectively.
        let delayed = [Float](repeating: 0, count: 3) + base +
                      [Float](repeating: 0, count: 2)
        let advanced = [Float](repeating: 0, count: 3) + base

        let positive = MasteringVault.alignEnvelopes(
            reference: base, candidate: delayed,
            hopMS: Int.max, maxLagSteps: 10)
        XCTAssertEqual(positive.offsetMS, Int32.max)
        XCTAssertGreaterThan(positive.correlation, 0.999)

        let negative = MasteringVault.alignEnvelopes(
            reference: advanced, candidate: base,
            hopMS: Int.max, maxLagSteps: 10)
        XCTAssertEqual(negative.offsetMS, Int32.min)
        XCTAssertGreaterThan(negative.correlation, 0.999)

        // A zero lag never overflows, whatever hopMS is.
        let zero = MasteringVault.alignEnvelopes(
            reference: base, candidate: base,
            hopMS: Int.max, maxLagSteps: 0)
        XCTAssertEqual(zero.offsetMS, 0)
        XCTAssertEqual(zero.correlation, 1.0, accuracy: 1e-6)

        // Large but representable products still compute exactly.
        let exact = MasteringVault.alignEnvelopes(
            reference: base, candidate: delayed,
            hopMS: 100_000_000, maxLagSteps: 10)
        XCTAssertEqual(exact.offsetMS, 300_000_000)
    }
}

// MARK: - Lane C regression tests (merged from BugHuntFixFragmentC.swift)

// Regression tests for bug-hunt fix fragment C (slot C): R1-R4 radio /
// journey / mixtape findings, C3 mixtape durations, C8 SonicDNAMatch
// clamping, and the C2/CC7 SafeMountPath adoption for the `.dna` / `.sim`
// sidecars in SonicDNA.swift.


final class BugHuntFixTestsC: XCTestCase {

    private var root: URL!

    override func setUpWithError() throws {
        root = FileManager.default.temporaryDirectory
            .appendingPathComponent("BugHuntFixTestsC-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: root,
                                                withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        try? FileManager.default.removeItem(at: root)
    }

    // MARK: - fixtures

    private func makeDNA(hash: UInt64, bands: [UInt8], energy: UInt8 = 100,
                         dynamics: UInt8 = 100, bpm: UInt8 = 120,
                         pulse: UInt8 = 100) -> SonicDNA {
        SonicDNA(hash: hash,
                 waveform: [UInt8](repeating: 0, count: 74),
                 bands: bands,
                 energy: energy, dynamics: dynamics,
                 bpm: bpm, pulse: pulse)
    }

    private func radioTrack(_ index: Int, artist: String, title: String,
                            duration: Int = 180, dna: SonicDNA? = nil,
                            path: String? = nil, hashHex: String? = nil,
                            editorialNote: String? = nil) -> RadioTrackInput {
        RadioTrackInput(hash: UInt64(index),
                        hashHex: hashHex ?? String(format: "%016llx",
                                                    UInt64(index)),
                        title: title,
                        artist: artist,
                        album: "Test Album",
                        year: 1998,
                        path: path ?? "Music/track-\(index).flac",
                        durationSeconds: duration,
                        dna: dna,
                        editorialNote: editorialNote)
    }

    /// Every newline-class scalar except the intended line feed (0x0A) must
    /// be absent from exported metadata text.
    private func assertNoEmbeddedNewlines(_ text: String,
                                          file: StaticString = #filePath,
                                          line: UInt = #line) {
        for scalar in text.unicodeScalars {
            if scalar.value == 0x0A { continue }
            XCTAssertFalse(CharacterSet.newlines.contains(scalar),
                           "embedded newline U+\(String(scalar.value, radix: 16, uppercase: true))",
                           file: file, line: line)
        }
    }

    private func makeMount(_ name: String) throws -> URL {
        let mount = root.appendingPathComponent(name, isDirectory: true)
        try FileManager.default.createDirectory(at: mount,
                                                withIntermediateDirectories: true)
        return mount
    }

    // MARK: - R1: overflow-safe radio arithmetic

    func testR1RadioBudgetMultiplySaturatesInsteadOfTrapping() {
        let tracks = [radioTrack(1, artist: "A", title: "One")]
        // Old code trapped on `max(0, targetMinutes) * 60` for Int.max.
        let programme = DenPodRadio.buildProgramme(title: "Huge", theme: "T",
                                                   tracks: tracks,
                                                   targetMinutes: Int.max)
        XCTAssertTrue(programme.id.hasPrefix("radio-"))
        XCTAssertEqual(programme.segments.filter { $0.kind == .musicTrack }.count, 1)
        XCTAssertEqual(programme.totalDurationSeconds,
                       programme.segments.reduce(0) {
                           $0 + $1.estimatedDurationSeconds
                       })

        // Negative extremes clamp to a zero budget, not a trap.
        let clamped = DenPodRadio.buildProgramme(title: "Neg", theme: "T",
                                                 tracks: tracks,
                                                 targetMinutes: Int.min)
        XCTAssertTrue(clamped.segments.isEmpty)
        XCTAssertEqual(clamped.totalDurationSeconds, 0)
    }

    func testR1RadioExtremeTrackDurationsSaturateInsteadOfTrapping() {
        let huge = radioTrack(1, artist: "A", title: "Huge",
                              duration: Int.max)
        let negative = radioTrack(2, artist: "B", title: "Neg",
                                  duration: Int.min)
        // Old code trapped in the block-duration reduce / budget guard.
        let programme = DenPodRadio.buildProgramme(title: "T", theme: "T",
                                                   tracks: [huge, negative],
                                                   targetMinutes: 45)
        XCTAssertGreaterThanOrEqual(programme.totalDurationSeconds, 0)
        XCTAssertLessThanOrEqual(programme.totalDurationSeconds, 45 * 60)
    }

    func testR1TranscriptElapsedAndExportsSaturateInsteadOfTrapping() {
        let segA = RadioSegment(id: "a", kind: .musicTrack, title: "A",
                                trackPath: "Music/a.flac",
                                estimatedDurationSeconds: Int.max)
        let segB = RadioSegment(id: "b", kind: .musicTrack, title: "B",
                                trackPath: "Music/b.flac",
                                estimatedDurationSeconds: Int.max)
        let programme = RadioProgramme(id: "p", showTitle: "S",
                                       themeDescription: "T",
                                       segments: [segA, segB],
                                       totalDurationSeconds: Int.max)
        // Old code trapped on the second `elapsed += Int.max`.
        let transcript = programme.scriptTranscript()
        XCTAssertTrue(transcript.contains("MUSIC — A"))
        XCTAssertTrue(transcript.contains("MUSIC — B"))
        let m3u = programme.exportM3U()
        XCTAssertTrue(m3u.contains("#EXTINF:\(Int.max),A"))
        XCTAssertTrue(m3u.contains("#EXTINF:\(Int.max),B"))
    }

    // MARK: - R2: full Unicode newline-class sanitization

    func testR2SingleLineFlattensFullUnicodeNewlineClass() {
        let separators = ["\r", "\n", "\u{0B}", "\u{0C}", "\u{85}",
                          "\u{2028}", "\u{2029}"]
        for separator in separators {
            let result = DenPodRadio.singleLine("left\(separator)right")
            XCTAssertEqual(result, "left right",
                           "separator \(separator.debugDescription)")
            XCTAssertFalse(result.unicodeScalars.contains {
                CharacterSet.newlines.contains($0)
            })
        }
        // CR/LF behaviour is unchanged: each maps to one space, ends trim.
        XCTAssertEqual(DenPodRadio.singleLine("  a\r\nb  "), "a  b")
    }

    func testR2RadioExportsContainNoEmbeddedUnicodeNewlines() {
        let nasty = "bad\u{2028}actor\u{2029}name\u{85}here"
        let track = radioTrack(1, artist: nasty, title: "Ti\u{2028}tle",
                               path: "Music/x\u{2029}y.flac",
                               editorialNote: "note\u{85}text")
        let programme = DenPodRadio.buildProgramme(title: "Show\u{2028}Title",
                                                   theme: "Theme\u{2029}Text",
                                                   tracks: [track],
                                                   targetMinutes: 45)
        let m3u = programme.exportM3U()
        let transcript = programme.scriptTranscript()
        assertNoEmbeddedNewlines(m3u)
        assertNoEmbeddedNewlines(transcript)
        XCTAssertTrue(m3u.contains("Music/x y.flac"))
        XCTAssertTrue(transcript.contains("Show Title"))
    }

    func testR2TranscriptSanitizesRawSpokenScript() {
        // A hand-built segment can carry a raw multi-separator script; the
        // transcript must flatten it like every other metadata line.
        let segment = RadioSegment(id: "s", kind: .showIntro, title: "T",
                                   spokenScript: "line one\u{2028}line two\u{85}line three",
                                   estimatedDurationSeconds: 5)
        let programme = RadioProgramme(id: "p", showTitle: "S",
                                       themeDescription: "T",
                                       segments: [segment],
                                       totalDurationSeconds: 5)
        let transcript = programme.scriptTranscript()
        XCTAssertTrue(transcript.contains("line one line two line three"))
        XCTAssertFalse(transcript.contains("\u{2028}"))
        XCTAssertFalse(transcript.contains("\u{85}"))
    }

    func testR2JourneyM3USanitizesUnicodeNewlinesInLabelsAndPaths() {
        let start = JourneyCandidate(hash: 1, title: "A\u{2028}B",
                                     artist: "C\u{2029}D",
                                     path: "Music/x\u{85}y.mp3",
                                     durationMS: 60_000,
                                     dna: makeDNA(hash: 1,
                                                  bands: [UInt8](repeating: 32, count: 8)))
        let end = JourneyCandidate(hash: 2, title: "End", artist: "E",
                                   path: "Music/end.mp3",
                                   durationMS: 60_000,
                                   dna: makeDNA(hash: 2,
                                                bands: [UInt8](repeating: 32, count: 8)))
        let plan = MusicalJourney.build(from: start, to: end,
                                        targetMinutes: 10, pool: [])
        let m3u = plan.m3uText
        XCTAssertTrue(m3u.contains("#EXTINF:60,C D - A B"))
        XCTAssertTrue(m3u.contains("Music/x y.mp3"))
        assertNoEmbeddedNewlines(m3u)
    }

    func testR2MixtapeM3USanitizesUnicodeNewlines() {
        let spec = MixtapeTrackSpec(title: "A\u{2028}B", artist: "C\u{2029}D",
                                    durationSeconds: 100,
                                    transitionNote: "fade\u{85}out")
        let document = MixtapeDocument(id: "d", title: "T\u{2028}X",
                                       personalMessage: "hi\u{2029}there",
                                       sideA: [spec])
        let text = MixtapeStudio.renderM3U(
            document, resolvedPaths: ["Music/a\u{85}b.flac"])
        XCTAssertTrue(text.contains("#PLAYLIST:T X"))
        XCTAssertTrue(text.contains("#EXTINF:100,C D - A B"))
        XCTAssertTrue(text.contains("Music/a b.flac"))
        assertNoEmbeddedNewlines(text)
    }

    // MARK: - R3: programme identity

    func testR3ProgrammeIDCoversBudgetJinglesAndAcceptedSegments() {
        let tracks = (1...3).map {
            radioTrack($0, artist: "Artist \($0)", title: "Song \($0)",
                       duration: 120)
        }
        let base = DenPodRadio.buildProgramme(title: "Show", theme: "Theme",
                                              tracks: tracks, targetMinutes: 45)
        // Same title/theme/tracks, different budget: old code collided.
        let otherBudget = DenPodRadio.buildProgramme(title: "Show",
                                                     theme: "Theme",
                                                     tracks: tracks,
                                                     targetMinutes: 46)
        XCTAssertNotEqual(base.id, otherBudget.id)
        // Jingle policy changes the programme: old code collided here too.
        let noJingles = DenPodRadio.buildProgramme(title: "Show",
                                                   theme: "Theme",
                                                   tracks: tracks,
                                                   targetMinutes: 45,
                                                   includeJingles: false)
        XCTAssertNotEqual(base.id, noJingles.id)
        // A budget that drops every track yields different segments.
        let tiny = DenPodRadio.buildProgramme(title: "Show", theme: "Theme",
                                              tracks: tracks, targetMinutes: 1)
        XCTAssertNotEqual(base.id, tiny.id)
        // Identical inputs still produce identical ids.
        let again = DenPodRadio.buildProgramme(title: "Show", theme: "Theme",
                                               tracks: tracks, targetMinutes: 45)
        XCTAssertEqual(base.id, again.id)
    }

    func testR3ProgrammeIDSeparatorInjectionCannotCollide() {
        // Old code joined raw components with U+001F, so these distinct
        // inputs produced the same fingerprint.
        let first = DenPodRadio.buildProgramme(title: "a\u{1F}b", theme: "c",
                                               tracks: [], targetMinutes: 10)
        let second = DenPodRadio.buildProgramme(title: "a", theme: "b\u{1F}c",
                                                tracks: [], targetMinutes: 10)
        XCTAssertNotEqual(first.id, second.id)

        // The same injection through the ordered-track hash list, with every
        // track dropped by the budget so the segments stay minimal.
        let droppedA = radioTrack(1, artist: "A", title: "T", duration: 600,
                                  hashHex: "p\u{1F}q")
        let droppedB = radioTrack(2, artist: "B", title: "U", duration: 600,
                                  hashHex: "p")
        let droppedC = radioTrack(3, artist: "C", title: "V", duration: 600,
                                  hashHex: "q")
        let progA = DenPodRadio.buildProgramme(title: "S", theme: "T",
                                               tracks: [droppedA],
                                               targetMinutes: 1)
        let progB = DenPodRadio.buildProgramme(title: "S", theme: "T",
                                               tracks: [droppedB, droppedC],
                                               targetMinutes: 1)
        XCTAssertEqual(progA.segments.filter { $0.kind == .musicTrack }.count, 0)
        XCTAssertEqual(progB.segments.filter { $0.kind == .musicTrack }.count, 0)
        XCTAssertNotEqual(progA.id, progB.id)
    }

    // MARK: - R4: unscored transition fallback

    func testR4UnscoredPairNeverOutranksScoredDistanceAboveTen() {
        // A real scored distance can exceed 10 (this pair is ~15.86), so the
        // old finite 10.0 fallback let an unscored pair win the greedy chain.
        let loud = makeDNA(hash: 1, bands: [UInt8](repeating: 255, count: 8),
                           energy: 255, dynamics: 255, bpm: 255, pulse: 255)
        let quiet = makeDNA(hash: 2, bands: [UInt8](repeating: 0, count: 8),
                            energy: 0, dynamics: 0, bpm: 1, pulse: 255)
        XCTAssertGreaterThan(loud.distance(to: quiet), 10.0)

        let anchor = radioTrack(1, artist: "Anchor", title: "A", dna: loud)
        let unscored = radioTrack(2, artist: "Unscored", title: "B", dna: nil)
        let scored = radioTrack(3, artist: "Scored", title: "C", dna: quiet)
        // Input order puts the unscored track first; the scored pair must
        // still be chosen next.
        let ordered = DenPodRadio.orderTracks([anchor, unscored, scored])
        XCTAssertEqual(ordered.map(\.hash), [1, 3, 2])
    }

    func testR4UnscoredPairsKeepInputOrderAmongThemselves() {
        let a = radioTrack(1, artist: "A", title: "1")
        let b = radioTrack(2, artist: "B", title: "2")
        let c = radioTrack(3, artist: "C", title: "3")
        // All pairs unscored: infinite scores tie, so input order is kept.
        let ordered = DenPodRadio.orderTracks([a, b, c])
        XCTAssertEqual(ordered.map(\.hash), [1, 2, 3])
    }

    // MARK: - C8: SonicDNAMatch percentage clamping

    func testC8MatchPercentClampsAtInitSoAcceptEncodeReadbackAgree() throws {
        XCTAssertEqual(SonicDNAMatch(hash: 1, similarityPercent: 101).similarityPercent, 100)
        XCTAssertEqual(SonicDNAMatch(hash: 1, similarityPercent: 255).similarityPercent, 100)
        XCTAssertEqual(SonicDNAMatch(hash: 1, similarityPercent: 100).similarityPercent, 100)
        XCTAssertEqual(SonicDNAMatch(hash: 1, similarityPercent: 0).similarityPercent, 0)

        let matches = SonicDNAMatches(sourceHash: 7, matches: [
            SonicDNAMatch(hash: 8, similarityPercent: 200),
            SonicDNAMatch(hash: 9, similarityPercent: 42),
        ])
        XCTAssertEqual(matches.matches[0].similarityPercent, 100)
        // encode == decode round-trip now agrees with the in-memory value.
        XCTAssertEqual(SonicDNAMatches.decode(matches.encoded, hash: 7), matches)

        // The post-write read-back no longer throws for a value that used to
        // be clamped only at encode time (old code threw fileWriteUnknown
        // after the file had already been written).
        let mount = try makeMount("c8-mount")
        try matches.write(to: mount)
        XCTAssertEqual(SonicDNAMatches.cached(hash: 7, mount: mount), matches)
    }

    // MARK: - C2/CC7: SafeMountPath adoption for .dna / .sim sidecars

    func testC2SonicDNASidecarWriteRefusesSymlinkedCoversDirectory() throws {
        let mount = try makeMount("c2-mount")
        let outside = try makeMount("c2-outside")
        // `Covers` inside the mount is a symlink pointing outside the mount.
        try FileManager.default.createSymbolicLink(
            at: mount.appendingPathComponent("Covers", isDirectory: true),
            withDestinationURL: outside)

        let profile = makeDNA(hash: 0xABCD,
                              bands: [UInt8](repeating: 7, count: 8))
        XCTAssertThrowsError(try profile.write(to: mount)) { error in
            guard case SafeMountPathError.symlinkComponent(_) = error else {
                return XCTFail("expected symlinkComponent, got \(error)")
            }
        }
        // Nothing may have been written through the escaping symlink.
        XCTAssertFalse(FileManager.default.fileExists(atPath: outside
            .appendingPathComponent(String(format: "%016llx.dna", 0xABCD)).path))
        // Reads through the same symlinked directory refuse as well.
        XCTAssertNil(SonicDNA.cached(hash: 0xABCD, mount: mount))
    }

    func testC2SonicDNASidecarReadAndWriteRefuseSymlinkTargetFile() throws {
        let mount = try makeMount("c2b-mount")
        let profile = makeDNA(hash: 0x1234,
                              bands: [UInt8](repeating: 9, count: 8))
        try profile.write(to: mount)
        XCTAssertEqual(SonicDNA.cached(hash: 0x1234, mount: mount), profile)

        // Replace the sidecar with a symlink to an outside file that holds
        // perfectly valid record bytes.
        let outsideFile = root.appendingPathComponent("stolen.dna")
        try profile.encoded.write(to: outsideFile)
        let sidecar = SonicDNA.fileURL(hash: 0x1234, mount: mount)
        try FileManager.default.removeItem(at: sidecar)
        try FileManager.default.createSymbolicLink(at: sidecar,
                                                   withDestinationURL: outsideFile)
        XCTAssertNil(SonicDNA.cached(hash: 0x1234, mount: mount))
        XCTAssertThrowsError(try profile.write(to: mount)) { error in
            XCTAssertTrue(error is SafeMountPathError,
                          "expected SafeMountPathError, got \(error)")
        }
    }

    func testC2SonicDNAMatchesSidecarSymlinkEscapeRefused() throws {
        let mount = try makeMount("c2c-mount")
        let outside = try makeMount("c2c-outside")
        try FileManager.default.createSymbolicLink(
            at: mount.appendingPathComponent("Covers", isDirectory: true),
            withDestinationURL: outside)

        let matches = SonicDNAMatches(sourceHash: 0xCAFE, matches: [
            SonicDNAMatch(hash: 1, similarityPercent: 50),
        ])
        XCTAssertThrowsError(try matches.write(to: mount)) { error in
            XCTAssertTrue(error is SafeMountPathError,
                          "expected SafeMountPathError, got \(error)")
        }
        XCTAssertNil(SonicDNAMatches.cached(hash: 0xCAFE, mount: mount))
        XCTAssertFalse(FileManager.default.fileExists(atPath: outside
            .appendingPathComponent(String(format: "%016llx.sim", 0xCAFE)).path))
    }

    func testC2SonicSidecarRoundtripAndSizeCap() throws {
        let mount = try makeMount("c2d-mount")
        let profile = makeDNA(hash: 0x77,
                              bands: [UInt8](repeating: 3, count: 8))
        try profile.write(to: mount)
        XCTAssertEqual(SonicDNA.cached(hash: 0x77, mount: mount), profile)

        // An oversized file at the sidecar path is refused before loading.
        let sidecar = SonicDNA.fileURL(hash: 0x77, mount: mount)
        try Data(repeating: 0xAB, count: 1024).write(to: sidecar)
        XCTAssertNil(SonicDNA.cached(hash: 0x77, mount: mount))

        // Absent files still read as nil.
        XCTAssertNil(SonicDNA.cached(hash: 0x88, mount: mount))
        XCTAssertNil(SonicDNAMatches.cached(hash: 0x88, mount: mount))
    }

    // MARK: - C3: mixtape duration overflow / negative input

    func testC3MixtapeSideDurationsSaturateOnOverflow() {
        let huge = MixtapeTrackSpec(title: "Huge", artist: "A",
                                    durationSeconds: Int.max)
        let alsoHuge = MixtapeTrackSpec(title: "Also", artist: "A",
                                        durationSeconds: Int.max)
        let document = MixtapeDocument(id: "d", title: "T", length: .c60,
                                       sideA: [huge, alsoHuge],
                                       sideB: [huge])
        // Old code trapped on the plain Int addition.
        XCTAssertEqual(document.sideADurationSeconds, Int.max)
        XCTAssertEqual(document.sideBDurationSeconds, Int.max)
        XCTAssertTrue(document.sideAOverLimit)
        XCTAssertTrue(document.sideBOverLimit)
    }

    func testC3MixtapeNegativeDurationsClampToZero() {
        let negative = MixtapeTrackSpec(title: "Neg", artist: "A",
                                        durationSeconds: -50)
        let positive = MixtapeTrackSpec(title: "Pos", artist: "A",
                                        durationSeconds: 100)
        let document = MixtapeDocument(id: "d", title: "T", length: .c60,
                                       sideA: [negative, positive])
        XCTAssertEqual(document.sideADurationSeconds, 100)
        XCTAssertFalse(document.sideAOverLimit)

        let m3u = MixtapeStudio.renderM3U(
            document, resolvedPaths: ["Music/a.flac", "Music/b.flac"])
        XCTAssertTrue(m3u.contains("#EXTINF:0,A - Neg"))
        XCTAssertTrue(m3u.contains("#EXTINF:100,A - Pos"))
        XCTAssertFalse(m3u.contains("#EXTINF:-"))
    }

    func testC3MixtapeImportedExtremeDurationsDoNotTrap() throws {
        let document = MixtapeDocument(id: "d", title: "T", sideA: [
            MixtapeTrackSpec(title: "H", artist: "A",
                             durationSeconds: Int.max),
            MixtapeTrackSpec(title: "H2", artist: "A",
                             durationSeconds: Int.max),
        ])
        let data = try document.exportData()
        let imported = try MixtapeDocument.importData(data)
        // Accessing the summed duration must saturate, not trap.
        XCTAssertEqual(imported.sideADurationSeconds, Int.max)
        XCTAssertTrue(imported.sideAOverLimit)
    }
}

// MARK: - Lane D regression tests (merged from BugHuntFixFragmentD.swift)

// DenPod companion tests — bug-hunt fix fragment D (slot D).
//
// Regression tests for the findings owned by this lane:
//   BA4   album-level checks group by album title AND artist
//   BA5   a declared track total reveals a missing final track
//   BA-P1 absurd public track/disc inputs are ignored, never iterated
//   BA-P2 finding IDs encode their components unambiguously
//   BA2   disc numbers derive from "CD1"/"Disc 2" path markers when tags are nil
//   V8    X-Ray counts distinct recordings by content hash, not array index
//   C7    leading-dot TimeCapsule ids are refused by write, list, load, delete
//   V3    state-log pin parsing matches the firmware's 64-slot ring semantics
//
// Fixtures are built in memory or under a UUID-named temporary directory and
// cleaned up with defer. No network, no device, fully deterministic.


final class BugHuntFixTestsD: XCTestCase {

    // MARK: - helpers

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func makeTrack(_ id: Int,
                           path: String? = nil,
                           title: String? = nil,
                           artist: String? = "Artist",
                           album: String? = "Album",
                           albumArtist: String? = nil,
                           trackNumber: Int? = nil,
                           trackTotal: Int? = nil,
                           discNumber: Int? = nil,
                           discTotal: Int? = nil,
                           durationMS: Int? = nil,
                           coverHash: ContentHash? = nil,
                           sonicDNA: SonicDNA? = nil) -> ArchaeologyTrackInput {
        ArchaeologyTrackInput(
            contentHash: hash(id),
            path: path ?? String(format: "Music/%03d.flac", id),
            title: title ?? "Track \(id)",
            artist: artist,
            album: album,
            albumArtist: albumArtist,
            trackNumber: trackNumber,
            trackTotal: trackTotal,
            discNumber: discNumber,
            discTotal: discTotal,
            durationMS: durationMS,
            coverHash: coverHash,
            sonicDNA: sonicDNA)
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

    private func findings(in report: ArchaeologyReport,
                          category: ArchaeologyCategory) -> [ArchaeologyFinding] {
        report.findings.filter { $0.category == category }
    }

    // MARK: - BA4: grouping keys on artist as well as album title

    func testSameTitledAlbumsByDifferentArtistsStaySeparate() {
        let coverA = hash(101)
        let coverB = hash(202)
        let tracks = [
            // Artist A's "Greatest Hits" is missing track 2.
            makeTrack(1, path: "Music/A/1.flac", artist: "Artist A",
                      album: "Greatest Hits", trackNumber: 1, coverHash: coverA),
            makeTrack(2, path: "Music/A/3.flac", artist: "Artist A",
                      album: "Greatest Hits", trackNumber: 3, coverHash: coverA),
            // Artist B's equal-titled album is complete, with another cover.
            makeTrack(3, path: "Music/B/1.flac", artist: "Artist B",
                      album: "Greatest Hits", trackNumber: 1, coverHash: coverB),
            makeTrack(4, path: "Music/B/2.flac", artist: "Artist B",
                      album: "Greatest Hits", trackNumber: 2, coverHash: coverB),
        ]

        let report = LibraryArchaeology.scan(tracks)
        let missing = findings(in: report, category: .missingTracks)
        XCTAssertEqual(missing.count, 1)
        XCTAssertEqual(missing[0].affectedPaths, ["Music/A/1.flac", "Music/A/3.flac"])
        XCTAssertTrue(missing[0].explanation.contains("by Artist A"))
        XCTAssertTrue(missing[0].explanation.contains("track 2"))
        // Each artist's album carries exactly one cover, so no cover finding
        // fires; grouping by title alone used to merge both covers into one
        // false "mismatched covers" finding.
        XCTAssertTrue(findings(in: report, category: .mismatchedCovers).isEmpty)
        XCTAssertEqual(report.findings.count, 1)
    }

    func testCompilationWithSharedAlbumArtistStaysOneAlbum() {
        // One album title and one album artist, two different track artists:
        // a compilation must stay a single album.
        let compilation = [
            makeTrack(1, path: "Music/Comp/1.flac", title: "Song One",
                      artist: "Singer One", album: "Now Hits",
                      albumArtist: "Various Artists", trackNumber: 1),
            makeTrack(2, path: "Music/Comp/3.flac", title: "Song Three",
                      artist: "Singer Two", album: "Now Hits",
                      albumArtist: "Various Artists", trackNumber: 3),
        ]
        let report = LibraryArchaeology.scan(compilation)
        let missing = findings(in: report, category: .missingTracks)
        XCTAssertEqual(missing.count, 1)
        XCTAssertEqual(missing[0].affectedPaths,
                       ["Music/Comp/1.flac", "Music/Comp/3.flac"])
        XCTAssertTrue(missing[0].explanation.contains("by Various Artists"))
        XCTAssertTrue(missing[0].explanation.contains("track 2"))

        // Without an album artist the track artist is the grouping key, so
        // the same tracks split into two one-track groups.
        let untagged = compilation.map { track in
            ArchaeologyTrackInput(
                contentHash: track.contentHash, path: track.path,
                title: track.title, artist: track.artist, album: track.album,
                trackNumber: track.trackNumber)
        }
        let splitMissing = findings(in: LibraryArchaeology.scan(untagged),
                                    category: .missingTracks)
        XCTAssertEqual(splitMissing.count, 1)
        XCTAssertEqual(splitMissing[0].affectedPaths, ["Music/Comp/3.flac"])
        XCTAssertFalse(splitMissing[0].explanation.contains("Various Artists"))
    }

    // MARK: - BA5: a declared track total reveals a missing final track

    func testDeclaredTrackTotalRevealsMissingFinalTrack() {
        let withTotal = [
            makeTrack(1, album: "Album", trackNumber: 1, trackTotal: 4),
            makeTrack(2, album: "Album", trackNumber: 2, trackTotal: 4),
        ]
        let missing = findings(in: LibraryArchaeology.scan(withTotal),
                               category: .missingTracks)
        XCTAssertEqual(missing.count, 1)
        XCTAssertTrue(missing[0].explanation.contains("tracks 3, 4"))
        XCTAssertTrue(missing[0].explanation.contains("declares 4 tracks"))

        // Without a declared total the check can only see internal gaps, so a
        // missing final track stays invisible — the documented limitation.
        let withoutTotal = [
            makeTrack(1, album: "Album", trackNumber: 1),
            makeTrack(2, album: "Album", trackNumber: 2),
        ]
        XCTAssertEqual(LibraryArchaeology.scan(withoutTotal)
            .countsByCategory[.missingTracks], 0)

        // A declared total that matches the present tracks finds nothing.
        let complete = [
            makeTrack(1, album: "Album", trackNumber: 1, trackTotal: 2),
            makeTrack(2, album: "Album", trackNumber: 2, trackTotal: 2),
        ]
        XCTAssertEqual(LibraryArchaeology.scan(complete)
            .countsByCategory[.missingTracks], 0)
    }

    // MARK: - BA-P1: absurd public inputs are ignored, not iterated

    func testAbsurdTrackAndDiscInputsAreIgnored() {
        // Every number absurd: the scan stays silent and fast instead of
        // iterating (1...Int.max).
        let absurd = makeTrack(1, album: "Album", trackNumber: Int.max,
                               trackTotal: Int.max, discNumber: Int.max,
                               discTotal: Int.max)
        XCTAssertTrue(LibraryArchaeology.scan([absurd]).findings.isEmpty)

        // Absurd track numbers next to a sane one are ignored, not treated as
        // present, so no giant missing list appears.
        let mixed = [
            makeTrack(1, album: "Album", trackNumber: 1),
            makeTrack(2, album: "Album", trackNumber: Int.max),
            makeTrack(3, album: "Album", trackNumber: 1_000_000),
        ]
        XCTAssertEqual(LibraryArchaeology.scan(mixed)
            .countsByCategory[.missingTracks], 0)

        // An absurd declared disc total opens no (1...Int.max) range either.
        let hugeTotal = [
            makeTrack(1, album: "Album", discNumber: 1, discTotal: Int.max),
            makeTrack(2, album: "Album", discNumber: 1),
        ]
        XCTAssertEqual(LibraryArchaeology.scan(hugeTotal)
            .countsByCategory[.inconsistentDiscNumbering], 0)
    }

    // MARK: - BA-P2: finding IDs never collide on separator-containing paths

    func testFindingIDsStayUniqueWhenPathsContainSeparators() {
        // Under a raw "|" join these two path pairs serialized identically:
        // {"Music/a", "Music/b|Music/c"} and {"Music/a|Music/b", "Music/c"}
        // both joined to "Music/a|Music/b|Music/c".
        let paths = ["Music/a", "Music/b|Music/c", "Music/a|Music/b", "Music/c"]
        let dynamics: [UInt8] = [100, 104, 108, 112]
        let tracks = paths.enumerated().map { pair in
            makeTrack(pair.offset + 1, path: pair.element,
                      title: "Song \(pair.offset + 1)", album: "Same Album",
                      durationMS: 200_000,
                      sonicDNA: makeDNA(hash: UInt64(pair.offset + 1),
                                        dynamics: dynamics[pair.offset]))
        }

        let report = LibraryArchaeology.scan(tracks)
        let duplicates = findings(in: report, category: .duplicateRecordings)
        XCTAssertEqual(duplicates.count, 6) // every pair is a candidate
        let ids = report.findings.map(\.id)
        XCTAssertEqual(Set(ids).count, ids.count, "finding IDs must be unique")
    }

    // MARK: - BA2: disc numbers derive from path markers when tags are nil

    func testDiscNumberDerivedFromPathMarkers() {
        XCTAssertEqual(LibraryArchaeology.discNumberDerived(
            fromPath: "Music/A/Album/CD1/01.flac"), 1)
        XCTAssertEqual(LibraryArchaeology.discNumberDerived(
            fromPath: "Music/A/Album/CD 2/01.flac"), 2)
        XCTAssertEqual(LibraryArchaeology.discNumberDerived(
            fromPath: "Music/A/Album/Disc-3/01.flac"), 3)
        XCTAssertEqual(LibraryArchaeology.discNumberDerived(
            fromPath: "Music/A/Album/disk_4/01.flac"), 4)
        XCTAssertEqual(LibraryArchaeology.discNumberDerived(
            fromPath: "Music/A/Album/CD2.flac"), 2)
        XCTAssertEqual(LibraryArchaeology.discNumberDerived(
            fromPath: "Music/A/Album/CD 10/01.flac"), 10)
        // Ordinary names never invent a disc number.
        XCTAssertNil(LibraryArchaeology.discNumberDerived(
            fromPath: "Music/A/Album/01 - song.flac"))
        XCTAssertNil(LibraryArchaeology.discNumberDerived(
            fromPath: "Music/A/Disco/01.flac"))
        XCTAssertNil(LibraryArchaeology.discNumberDerived(
            fromPath: "Music/A/Album/song.flac"))
        // Conflicting markers are ambiguous, not a guess.
        XCTAssertNil(LibraryArchaeology.discNumberDerived(
            fromPath: "Music/CD1/CD2/01.flac"))
    }

    func testScanDerivesDiscNumbersFromPathMarkersWhenTagsAreAbsent() {
        let marked = [
            makeTrack(1, path: "Music/A/Live/CD1/01.flac", artist: "A",
                      album: "Live", trackNumber: 1),
            makeTrack(2, path: "Music/A/Live/CD1/03.flac", artist: "A",
                      album: "Live", trackNumber: 3),
            makeTrack(3, path: "Music/A/Live/CD3/01.flac", artist: "A",
                      album: "Live", trackNumber: 1),
        ]
        let report = LibraryArchaeology.scan(marked)
        // Discs 1 and 3 derived from the paths, so disc 2 is reported missing
        // even though no track carries a disc tag.
        let discFindings = findings(in: report, category: .inconsistentDiscNumbering)
        XCTAssertEqual(discFindings.count, 1)
        XCTAssertTrue(discFindings[0].explanation.contains("Disc 2 is missing"))
        // And the per-disc missing-track check attributes the gap to disc 1.
        let missing = findings(in: report, category: .missingTracks)
        XCTAssertEqual(missing.count, 1)
        XCTAssertTrue(missing[0].explanation.contains("(disc 1)"))
        XCTAssertTrue(missing[0].explanation.contains("track 2"))

        // The same tracks under plain paths derive nothing.
        let plain = [
            makeTrack(1, path: "Music/A/Live/01a.flac", artist: "A",
                      album: "Live", trackNumber: 1),
            makeTrack(2, path: "Music/A/Live/03.flac", artist: "A",
                      album: "Live", trackNumber: 3),
            makeTrack(3, path: "Music/A/Live/01b.flac", artist: "A",
                      album: "Live", trackNumber: 1),
        ]
        XCTAssertEqual(LibraryArchaeology.scan(plain)
            .countsByCategory[.inconsistentDiscNumbering], 0)
    }

    // MARK: - V8: X-Ray counts distinct recordings by content hash

    func testDuplicateHashRecordsCountOnceForPeople() {
        let records = [
            TrackCreditsRecord(contentHashHex: "h1", title: "One", artist: "A",
                               album: "B", credits: [
                                TrackCredit(person: "Alice", role: .vocals),
                                TrackCredit(person: "Bob", role: .guitar)]),
            // The same recording again: same hash.
            TrackCreditsRecord(contentHashHex: "h1", title: "One (dup)",
                               artist: "A", album: "B", credits: [
                                TrackCredit(person: "Alice", role: .vocals),
                                TrackCredit(person: "Bob", role: .bass)]),
            // Same hash again, different case: still the same recording.
            TrackCreditsRecord(contentHashHex: "H1", title: "One (dup2)",
                               artist: "A", album: "B", credits: [
                                TrackCredit(person: "Alice", role: .engineer)]),
            TrackCreditsRecord(contentHashHex: "h2", title: "Two", artist: "A",
                               album: "B", credits: [
                                TrackCredit(person: "Alice", role: .vocals)]),
        ]
        let people = MusicalXRayIndex(records: records).allPeople()
        let byPerson = Dictionary(uniqueKeysWithValues: people.map { ($0.person, $0) })
        XCTAssertEqual(byPerson["Alice"]?.recordingCount, 2) // h1 and h2, not 4
        XCTAssertEqual(byPerson["Alice"]?.roles, [.vocals, .engineer])
        XCTAssertEqual(byPerson["Bob"]?.recordingCount, 1)
        XCTAssertEqual(byPerson["Bob"]?.roles, [.guitar, .bass])
    }

    func testDuplicateHashRecordsCountOnceForCollaborators() {
        let records = [
            TrackCreditsRecord(contentHashHex: "h1", title: "One", artist: "A",
                               album: "B", credits: [
                                TrackCredit(person: "Alice", role: .vocals),
                                TrackCredit(person: "Bob", role: .guitar)]),
            TrackCreditsRecord(contentHashHex: "h1", title: "One (dup)",
                               artist: "A", album: "B", credits: [
                                TrackCredit(person: "Alice", role: .vocals),
                                TrackCredit(person: "Bob", role: .guitar)]),
            TrackCreditsRecord(contentHashHex: "h2", title: "Two", artist: "A",
                               album: "B", credits: [
                                TrackCredit(person: "Alice", role: .vocals),
                                TrackCredit(person: "Carol", role: .bass)]),
        ]
        let collaborators = MusicalXRayIndex(records: records)
            .collaborators(forPerson: "Alice")
        XCTAssertEqual(collaborators.map(\.person), ["Bob", "Carol"])
        XCTAssertEqual(collaborators.map(\.sharedRecordings), [1, 1])
    }

    func testHashlessRecordsCountAsDistinctRecordings() {
        // A record with no hash cannot be proven to duplicate anything, so it
        // counts as its own recording rather than merging with every other
        // hashless record.
        let records = [
            TrackCreditsRecord(contentHashHex: "", title: "One", artist: "A",
                               album: "B", credits: [
                                TrackCredit(person: "Alice", role: .vocals)]),
            TrackCreditsRecord(contentHashHex: "  ", title: "Two", artist: "A",
                               album: "B", credits: [
                                TrackCredit(person: "Alice", role: .vocals)]),
        ]
        let people = MusicalXRayIndex(records: records).allPeople()
        XCTAssertEqual(people.first { $0.person == "Alice" }?.recordingCount, 2)
    }

    // MARK: - C7: leading-dot TimeCapsule ids are refused everywhere

    func testLeadingDotCapsuleIDsAreRejectedEverywhere() throws {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("BugHuntFixTestsD-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }
        let store = LibraryTimeCapsuleStore(baseURL: directory)

        // Write refuses a leading-dot id (it would name a hidden file the
        // .skipsHiddenFiles listing could never show)...
        XCTAssertThrowsError(try store.capture(
            label: "Hidden", tracks: [], playlists: [], listeningPlayCount: 0,
            notes: [], id: ".hidden", capturedAtUnixSeconds: 1)) {
            XCTAssertEqual($0 as? TimeCapsuleError, .invalidID(".hidden"))
        }
        XCTAssertThrowsError(try store.capture(
            label: "Dot", tracks: [], playlists: [], listeningPlayCount: 0,
            notes: [], id: ".", capturedAtUnixSeconds: 1))
        XCTAssertThrowsError(try store.capture(
            label: "DotDot", tracks: [], playlists: [], listeningPlayCount: 0,
            notes: [], id: "..", capturedAtUnixSeconds: 1))
        // ...and nothing was written, hidden or otherwise.
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: directory.appendingPathComponent(".hidden.json").path))
        XCTAssertTrue(try FileManager.default.contentsOfDirectory(
            atPath: directory.path).isEmpty)

        // Load and delete refuse the same ids, so write, list, load and delete
        // always agree about which capsules exist.
        XCTAssertNil(store.load(id: ".hidden"))
        XCTAssertFalse(store.delete(id: ".hidden"))

        // An ordinary id writes, lists, loads and deletes consistently.
        try store.capture(label: "Visible", tracks: [], playlists: [],
                          listeningPlayCount: 0, notes: [],
                          id: "visible", capturedAtUnixSeconds: 1)
        XCTAssertEqual(store.listSnapshots().map(\.id), ["visible"])
        XCTAssertNotNil(store.load(id: "visible"))
        XCTAssertTrue(store.delete(id: "visible"))
        XCTAssertTrue(store.listSnapshots().isEmpty)
    }

    // MARK: - V3: state-log pins match the firmware's 64-slot ring

    private let pinBankSize = 65536

    private func pinPayload(hash: UInt64, positionMS: UInt32,
                            sequence: UInt32, flags: UInt32 = 0) -> Data {
        var payload = [UInt8](repeating: 0, count: 20)
        RecordBytes.put(hash, into: &payload, at: 0)
        RecordBytes.put(positionMS, into: &payload, at: 8)
        RecordBytes.put(sequence, into: &payload, at: 12)
        RecordBytes.put(flags, into: &payload, at: 16)
        return Data(payload)
    }

    private func pinFrame(key: UInt32, hash: UInt64, positionMS: UInt32,
                          sequence: UInt32, flags: UInt32 = 0,
                          type: UInt16 = 8)
        -> (type: UInt16, key: UInt32, payload: Data) {
        (type: type, key: key,
         payload: pinPayload(hash: hash, positionMS: positionMS,
                             sequence: sequence, flags: flags))
    }

    private func readPins(_ frames: [(type: UInt16, key: UInt32, payload: Data)]) throws
        -> StateLogSnapshot {
        try StateLogReader.read(
            data: StateLogFormatter.encodePartition(bank0Frames: frames,
                                                    bankSize: pinBankSize),
            bankSize: pinBankSize)
    }

    func testPinRecordsWithZeroHashZeroSequenceOrWrongKeyAreIgnored() throws {
        let hashA: UInt64 = 0xAAAA_0000_0000_0001
        let frames = [
            // The one genuine pin: sequence 1 lives in key 0.
            pinFrame(key: 0, hash: hashA, positionMS: 100, sequence: 1),
            // Zero hash: not a pin.
            pinFrame(key: 1, hash: 0, positionMS: 200, sequence: 2),
            // Zero sequence: not a pin (and must not underflow sequence - 1).
            pinFrame(key: 0, hash: 0xBBBB, positionMS: 300, sequence: 0),
            // Key that is not (sequence - 1) mod 64: a foreign record.
            pinFrame(key: 7, hash: 0xCCCC, positionMS: 400, sequence: 3),
            // Key outside the 64-slot ring entirely.
            pinFrame(key: 100, hash: 0xDDDD, positionMS: 500, sequence: 4),
            // A pin-shaped payload under another record type is not a pin.
            pinFrame(key: 4, hash: 0xEEEE, positionMS: 600, sequence: 5, type: 7),
        ]
        let snapshot = try readPins(frames)
        XCTAssertEqual(snapshot.rawRecordCount, 6)
        XCTAssertEqual(snapshot.pins.count, 1)
        XCTAssertEqual(snapshot.pins[0].sequence, 1)
        XCTAssertEqual(snapshot.pins[0].contentHashLow, hashA)
        XCTAssertEqual(snapshot.pins[0].positionMS, 100)
    }

    func testPinSlotNewerSequenceWinsOnOutOfOrderAppends() throws {
        let hashNew: UInt64 = 0x1111_0000_0000_0065
        let hashOld: UInt64 = 0x2222_0000_0000_0001
        let hashEqual: UInt64 = 0x3333_0000_0000_0065
        let frames = [
            // Sequence 65 in key 0 ((65 - 1) mod 64 = 0)...
            pinFrame(key: 0, hash: hashNew, positionMS: 65_000, sequence: 65),
            // ...then an older sequence 1 appended later for the same key:
            // the newer record must keep the slot.
            pinFrame(key: 0, hash: hashOld, positionMS: 1_000, sequence: 1),
            // An equal sequence must not replace either; the firmware replaces
            // only for a strictly newer sequence.
            pinFrame(key: 0, hash: hashEqual, positionMS: 999, sequence: 65),
        ]
        let snapshot = try readPins(frames)
        XCTAssertEqual(snapshot.pins.count, 1)
        XCTAssertEqual(snapshot.pins[0].sequence, 65)
        XCTAssertEqual(snapshot.pins[0].contentHashLow, hashNew)
        XCTAssertEqual(snapshot.pins[0].positionMS, 65_000)
    }

    func testPinLiveWindowMatchesFirmwareLoadPins() throws {
        // Sparse log: sequences 5 and 100 only. The firmware's live window is
        // the min(newest, 64) = 64 most recent sequences (37...100), so the
        // old sequence 5 is not live even though its slot still holds it.
        let sparse = try readPins([
            pinFrame(key: 4, hash: 0xAAAA, positionMS: 50, sequence: 5),
            pinFrame(key: 35, hash: 0xBBBB, positionMS: 100, sequence: 100),
        ])
        XCTAssertEqual(sparse.pins.map(\.sequence), [100])
        XCTAssertEqual(sparse.pins.map(\.contentHashLow), [0xBBBB])

        // A genuine append-ordered log of 70 pins wraps the 64-slot ring: the
        // live set is the newest 64 sequences, 7...70.
        var frames: [(type: UInt16, key: UInt32, payload: Data)] = []
        for sequence in UInt32(1)...70 {
            frames.append(pinFrame(key: (sequence - 1) & 63,
                                   hash: 0x1000 + UInt64(sequence),
                                   positionMS: sequence * 10,
                                   sequence: sequence))
        }
        let wrapped = try readPins(frames)
        XCTAssertEqual(wrapped.pins.count, 64)
        XCTAssertEqual(wrapped.pins.map(\.sequence), Array(UInt32(7)...70))
        XCTAssertEqual(wrapped.pins.first?.contentHashLow, 0x1000 + 7)
        XCTAssertEqual(wrapped.pins.last?.contentHashLow, 0x1000 + 70)
    }
}

// MARK: - Lane E regression tests (merged from BugHuntFixFragmentE.swift)

// DenPod companion tests — bug-hunt fix fragment E.
//
// Regression tests for the fixes in this fragment:
//   * CC6 — a corrupt/existing-but-unreadable scrobble watermark fails
//     closed (throwing readWatermarkChecked, saturating readWatermark,
//     writeWatermark refuses to clobber a corrupt file).
//   * CC7/C2 — every ScrobbleHistoryStore mount access routes through
//     SafeMountPath (symlinked .denpod / final file refused).
//   * CC12 — the store's read-modify-write cycles are serialized by one
//     static lock (concurrent appends / recordSent lose nothing).
//   * CC5 — library-side tombstone APIs keep retirement reachable and
//     fail-closed (verified; the empty-flush early return is app-side).
//   * C6  — LibrarySearch.folded strips control characters, so a folded
//     field can never contain the U+001F field separator and two
//     different field splits cannot share a storage key.
//   * UT1 — formatForDevice replaces tabs/control characters (except
//     newline) with spaces before applying the byte cap.
//   * C2 adoption — writeDeviceSidecar uses the canonical SafeMountPath
//     checks and maps SafeMountPathError to unsafeSidecarPath.


final class BugHuntFixTestsE: XCTestCase {

    // MARK: - fixtures

    private func temporaryDirectory(_ prefix: String) throws -> URL {
        let dir = FileManager.default.temporaryDirectory
            .appendingPathComponent("\(prefix)-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: dir,
                                                withIntermediateDirectories: true)
        return dir
    }

    private func entry(_ sequence: UInt32, artist: String = "A",
                       track: String = "T") -> ScrobbleEntry {
        ScrobbleEntry(artist: artist, track: track,
                      playedAtUnixSeconds: UInt64(sequence), sequence: sequence)
    }

    /// Write raw bytes to one of the store's files, creating `.denpod`.
    private func writeRaw(_ bytes: String, to file: URL) throws {
        try FileManager.default.createDirectory(
            at: file.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data(bytes.utf8).write(to: file)
    }

    // MARK: - CC6: the watermark fails closed

    /// The exact CC6 scenario: the outbox was cleared, the watermark file
    /// exists but is corrupt, and a relaunch must not read it as zero (which
    /// would re-import the whole ring and duplicate outbound scrobbles).
    func testClearedOutboxWithCorruptWatermarkNeverReadsAsZero() throws {
        let dir = try temporaryDirectory("DenPodEWatermarkCorrupt")
        defer { try? FileManager.default.removeItem(at: dir) }

        try ScrobbleHistoryStore.append(entry(1), to: dir)
        try ScrobbleHistoryStore.append(entry(2), to: dir)
        try ScrobbleHistoryStore.writeWatermark(2, to: dir)
        try ScrobbleHistoryStore.clear(at: dir)
        XCTAssertTrue(try ScrobbleHistoryStore.read(from: dir).isEmpty)

        // Corrupt the watermark file in place (torn write, hostile edit).
        try writeRaw("not json", to: ScrobbleHistoryStore.watermarkURL(for: dir))

        // The throwing API surfaces an explicit error.
        XCTAssertThrowsError(try ScrobbleHistoryStore.readWatermarkChecked(from: dir)) { error in
            XCTAssertEqual(error as? ScrobbleHistoryStoreError,
                           .corruptWatermark(path: ScrobbleHistoryStore
                               .watermarkURL(for: dir).standardizedFileURL.path))
        }
        XCTAssertThrowsError(try ScrobbleHistoryStore.readWatermarkChecked(
            from: dir, storedEntries: [entry(5)]))

        // The non-throwing API never treats the corrupt existing file as
        // zero or absent: it saturates instead of failing open.
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: dir), UInt32.max)
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(
            from: dir, storedEntries: [entry(5)]), UInt32.max)
    }

    /// A MISSING watermark file is not an error: the stored entries' own
    /// sequences answer, exactly as before the fix.
    func testMissingWatermarkStillRecoversFromStoredSequences() throws {
        let dir = try temporaryDirectory("DenPodEWatermarkMissing")
        defer { try? FileManager.default.removeItem(at: dir) }

        XCTAssertEqual(try ScrobbleHistoryStore.readWatermarkChecked(from: dir), 0)
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: dir), 0)

        let stored = [entry(9)]
        XCTAssertEqual(try ScrobbleHistoryStore.readWatermarkChecked(
            from: dir, storedEntries: stored), 9)
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(
            from: dir, storedEntries: stored), 9)

        // A valid file still raises the floor and round-trips.
        try ScrobbleHistoryStore.writeWatermark(7, to: dir)
        XCTAssertEqual(try ScrobbleHistoryStore.readWatermarkChecked(from: dir), 7)
        XCTAssertEqual(try ScrobbleHistoryStore.readWatermarkChecked(
            from: dir, storedEntries: stored), 9)
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: dir), 7)
    }

    /// writeWatermark must not silently overwrite a corrupt existing file —
    /// that would destroy the evidence and could persist a saturating value.
    /// Deleting the file is the deliberate repair path.
    func testWriteWatermarkRefusesToClobberCorruptFileAndRepairsAfterDelete() throws {
        let dir = try temporaryDirectory("DenPodEWatermarkClobber")
        defer { try? FileManager.default.removeItem(at: dir) }

        let url = ScrobbleHistoryStore.watermarkURL(for: dir)
        try writeRaw("garbage", to: url)

        XCTAssertThrowsError(try ScrobbleHistoryStore.writeWatermark(9, to: dir)) { error in
            guard case ScrobbleHistoryStoreError.corruptWatermark = error else {
                return XCTFail("expected corruptWatermark, got \(error)")
            }
        }
        // The corrupt bytes are untouched.
        XCTAssertEqual(try Data(contentsOf: url), Data("garbage".utf8))

        // Deliberate repair: delete, then write fresh.
        try FileManager.default.removeItem(at: url)
        try ScrobbleHistoryStore.writeWatermark(9, to: dir)
        XCTAssertEqual(try ScrobbleHistoryStore.readWatermarkChecked(from: dir), 9)
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: dir), 9)

        // Overwriting a VALID existing file still works as before.
        try ScrobbleHistoryStore.writeWatermark(12, to: dir)
        XCTAssertEqual(try ScrobbleHistoryStore.readWatermarkChecked(from: dir), 12)
    }

    // MARK: - CC7/C2: every mount access routes through SafeMountPath

    /// A `.denpod` parent symlink escapes the volume: every read, write and
    /// clear must refuse before touching the outside directory.
    func testScrobbleStoreRefusesSymlinkedDenpodDirectory() throws {
        let root = try temporaryDirectory("DenPodESymlinkDenpod")
        defer { try? FileManager.default.removeItem(at: root) }
        let mount = root.appendingPathComponent("mount", isDirectory: true)
        let outside = root.appendingPathComponent("outside", isDirectory: true)
        try FileManager.default.createDirectory(at: mount, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: outside, withIntermediateDirectories: true)
        try FileManager.default.createSymbolicLink(
            at: mount.appendingPathComponent(ScrobbleHistoryStore.directoryName,
                                             isDirectory: true),
            withDestinationURL: outside)

        XCTAssertThrowsError(try ScrobbleHistoryStore.read(from: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.write([entry(1)], to: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.append(entry(1), to: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.removeSent([entry(1)], from: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.clear(at: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.readSentIdentities(from: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.recordSent([entry(1)], to: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.retireSent([entry(1).identity], from: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.readWatermarkChecked(from: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.writeWatermark(3, to: mount))
        // The non-throwing watermark read fails closed, not open.
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: mount), UInt32.max)

        // Nothing was read through or written to the escape target.
        XCTAssertTrue(try FileManager.default.contentsOfDirectory(atPath: outside.path).isEmpty)
    }

    /// A symlinked final file is refused for both reads and writes, and the
    /// symlink's victim is never touched.
    func testScrobbleStoreRefusesSymlinkedFinalFile() throws {
        let root = try temporaryDirectory("DenPodESymlinkFile")
        defer { try? FileManager.default.removeItem(at: root) }
        let mount = root.appendingPathComponent("mount", isDirectory: true)
        let denpod = mount.appendingPathComponent(ScrobbleHistoryStore.directoryName,
                                                  isDirectory: true)
        try FileManager.default.createDirectory(at: denpod, withIntermediateDirectories: true)
        let victim = root.appendingPathComponent("victim.json")
        try Data("do not touch".utf8).write(to: victim)
        try FileManager.default.createSymbolicLink(
            at: ScrobbleHistoryStore.fileURL(for: mount),
            withDestinationURL: victim)
        try FileManager.default.createSymbolicLink(
            at: ScrobbleHistoryStore.watermarkURL(for: mount),
            withDestinationURL: victim)

        XCTAssertThrowsError(try ScrobbleHistoryStore.read(from: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.write([entry(1)], to: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.append(entry(1), to: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.clear(at: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.readWatermarkChecked(from: mount))
        XCTAssertThrowsError(try ScrobbleHistoryStore.writeWatermark(4, to: mount))
        XCTAssertEqual(ScrobbleHistoryStore.readWatermark(from: mount), UInt32.max)
        XCTAssertEqual(try Data(contentsOf: victim), Data("do not touch".utf8))
    }

    /// Over-refusal guard: a clean mount still round-trips every file,
    /// including the new throwing watermark API and the tombstones.
    func testScrobbleStoreRoundTripsOnACleanMount() throws {
        let dir = try temporaryDirectory("DenPodECleanMount")
        defer { try? FileManager.default.removeItem(at: dir) }

        let e1 = entry(1, artist: "Boards of Canada", track: "Dawn Chorus")
        let e2 = entry(2, artist: "Talk Talk", track: "Eden")
        try ScrobbleHistoryStore.append(e1, to: dir)
        try ScrobbleHistoryStore.append(e2, to: dir)
        XCTAssertEqual(try ScrobbleHistoryStore.read(from: dir), [e1, e2])

        try ScrobbleHistoryStore.writeWatermark(2, to: dir)
        XCTAssertEqual(try ScrobbleHistoryStore.readWatermarkChecked(from: dir), 2)

        try ScrobbleHistoryStore.recordSent([e1], to: dir)
        XCTAssertEqual(try ScrobbleHistoryStore.readSentIdentities(from: dir), [e1.identity])
        let remaining = try ScrobbleHistoryStore.removeSent([e1], from: dir)
        XCTAssertEqual(remaining, [e2])
        try ScrobbleHistoryStore.retireSent([e1.identity], from: dir)
        XCTAssertTrue(try ScrobbleHistoryStore.readSentIdentities(from: dir).isEmpty)

        try ScrobbleHistoryStore.clear(at: dir)
        XCTAssertTrue(try ScrobbleHistoryStore.read(from: dir).isEmpty)
    }

    // MARK: - CC12: read-modify-write cycles are serialized

    private final class ErrorBox: @unchecked Sendable {
        private let lock = NSLock()
        private var errors: [Error] = []
        func record(_ error: Error) {
            lock.lock()
            errors.append(error)
            lock.unlock()
        }
        var count: Int {
            lock.lock()
            defer { lock.unlock() }
            return errors.count
        }
    }

    /// Concurrent appends must all survive: without serialization the
    /// unlocked read-modify-write cycle drops entries written between
    /// another caller's read and write.
    func testConcurrentAppendsLoseNothing() throws {
        let dir = try temporaryDirectory("DenPodEConcurrentAppend")
        defer { try? FileManager.default.removeItem(at: dir) }

        // Precomputed so the concurrent closure captures only Sendable
        // values, never the test case.
        let entries = (0..<64).map {
            entry(UInt32($0 + 1), artist: "Artist\($0)", track: "Track\($0)")
        }
        let box = ErrorBox()
        DispatchQueue.concurrentPerform(iterations: entries.count) { index in
            do {
                try ScrobbleHistoryStore.append(entries[index], to: dir)
            } catch {
                box.record(error)
            }
        }
        XCTAssertEqual(box.count, 0)

        let stored = try ScrobbleHistoryStore.read(from: dir)
        XCTAssertEqual(stored.count, 64)
        XCTAssertEqual(Set(stored.compactMap(\.sequence)),
                       Set((1...64).map { UInt32($0) }))
    }

    /// Concurrent tombstone merges must all survive for the same reason.
    func testConcurrentRecordSentMergesLoseNothing() throws {
        let dir = try temporaryDirectory("DenPodEConcurrentSent")
        defer { try? FileManager.default.removeItem(at: dir) }

        let entries = (0..<32).map {
            entry(UInt32($0 + 1), artist: "Artist\($0)", track: "Track\($0)")
        }
        let box = ErrorBox()
        DispatchQueue.concurrentPerform(iterations: entries.count) { index in
            do {
                try ScrobbleHistoryStore.recordSent([entries[index]], to: dir)
            } catch {
                box.record(error)
            }
        }
        XCTAssertEqual(box.count, 0)

        let identities = try ScrobbleHistoryStore.readSentIdentities(from: dir)
        XCTAssertEqual(identities.count, 32)
    }

    // MARK: - CC5: tombstone retirement stays reachable (library side)

    /// Retiring exactly the confirmed-gone identities keeps the record
    /// bounded and stops a stale tombstone from suppressing a genuinely new
    /// play with the same identity; the APIs are public and fail-closed.
    func testRetireSentForgetsOnlyConfirmedIdentities() throws {
        let dir = try temporaryDirectory("DenPodERetireSent")
        defer { try? FileManager.default.removeItem(at: dir) }

        let old = entry(1, artist: "A", track: "Old")
        let newer = entry(2, artist: "A", track: "New")
        try ScrobbleHistoryStore.recordSent([old, newer], to: dir)
        XCTAssertEqual(try ScrobbleHistoryStore.readSentIdentities(from: dir),
                       [old.identity, newer.identity])

        // The old play's cleanup is confirmed: retire exactly its identity.
        try ScrobbleHistoryStore.retireSent([old.identity], from: dir)
        XCTAssertEqual(try ScrobbleHistoryStore.readSentIdentities(from: dir),
                       [newer.identity])

        // A genuinely new play reusing the old identity is no longer
        // suppressed: the tombstone is gone from the record a flush reads.
        XCTAssertFalse(try ScrobbleHistoryStore.readSentIdentities(from: dir)
            .contains(old.identity))

        try ScrobbleHistoryStore.retireSent([newer.identity], from: dir)
        XCTAssertTrue(try ScrobbleHistoryStore.readSentIdentities(from: dir).isEmpty)

        // Retiring nothing is a no-op, and a corrupt tombstone file still
        // throws rather than reading as empty (fail-closed, CC5/CC7).
        try ScrobbleHistoryStore.retireSent([], from: dir)
        try writeRaw("not json", to: ScrobbleHistoryStore.sentURL(for: dir))
        XCTAssertThrowsError(try ScrobbleHistoryStore.readSentIdentities(from: dir))
        XCTAssertThrowsError(try ScrobbleHistoryStore.retireSent([old.identity], from: dir))
    }

    // MARK: - C6: the U+001F separator cannot collide after folding

    func testFoldedStripsControlCharacters() {
        XCTAssertEqual(LibrarySearch.folded("a\u{1F}b"), "ab")
        XCTAssertEqual(LibrarySearch.folded("a\u{0}b\u{7F}c"), "abc")
        XCTAssertEqual(LibrarySearch.folded("kind\u{1F}of\u{8}blue"), "kindofblue")
        // Whitespace handling is unchanged.
        XCTAssertEqual(LibrarySearch.folded("  Kind   of\tBlue "), "kind of blue")
        // No folded output ever contains the field separator.
        for nasty in ["\u{1F}", "a\u{1F}", "\u{1F}a", "a\u{1F}b\u{1F}c", "\u{0}\u{1F}\u{7F}"] {
            XCTAssertFalse(LibrarySearch.folded(nasty).contains(LibrarySearch.fieldSeparator))
        }
    }

    /// The register's collision: an artist/title pair whose folded fields
    /// contain the separator used to produce the same storage key as a
    /// different field split. After the fix the keys differ.
    func testStorageKeyFieldSplitsCannotCollide() {
        let embedded = LinerNoteSubject.album(artist: "a\u{1F}b", title: "c")
        let split = LinerNoteSubject.album(artist: "a", title: "b\u{1F}c")
        XCTAssertNotEqual(embedded.storageKey, split.storageKey)

        // Neither folded field contains the separator, so the join is
        // unambiguous for any input.
        for subject in [embedded, split] {
            guard case .album(let artist, let title) = subject else {
                return XCTFail("expected an album subject")
            }
            XCTAssertFalse(LibrarySearch.folded(artist).contains(LibrarySearch.fieldSeparator))
            XCTAssertFalse(LibrarySearch.folded(title).contains(LibrarySearch.fieldSeparator))
        }
    }

    /// The key scheme is deliberately stable: metadata without control
    /// characters folds to exactly the bytes it folded to before the fix,
    /// so existing notes keep their keys and filenames.
    func testStorageKeyStableForOrdinaryMetadata() {
        XCTAssertEqual(
            LinerNoteSubject.album(artist: "Beyoncé", title: "Halo").storageKey,
            "album\u{1F}beyonce\u{1F}halo")
        XCTAssertEqual(
            LinerNoteSubject.album(artist: "  Talk Talk ", title: "SPIRIT OF EDEN").storageKey,
            "album\u{1F}talk talk\u{1F}spirit of eden")
        XCTAssertEqual(
            LinerNoteSubject.track(contentHashHex: "AB").storageKey,
            LinerNoteSubject.track(contentHashHex: "ab").storageKey)
    }

    /// Search-side twin of C6: a query token can never span a field boundary
    /// through an embedded separator, because no folded field contains one.
    func testHaystackBoundariesStayUnambiguousWithEmbeddedSeparators() {
        let stack = LibrarySearch.haystack(title: "cd", artist: "a\u{1F}b",
                                           album: nil, filename: nil)
        // folded artist is "ab"; the join still separates title and artist.
        XCTAssertFalse(LibrarySearch.matches(query: "cdab", haystack: stack))
        XCTAssertTrue(LibrarySearch.matches(query: "cd ab", haystack: stack))
        XCTAssertFalse(stack.contains("a\u{1F}b"))
    }

    // MARK: - UT1: device text carries no raw control bytes

    func testFormatForDeviceReplacesTabsAndControlCharacters() {
        let note = PersonalLinerNote(
            subject: .album(artist: "A", title: "T"),
            story: "line1\tline2\u{0}end")
        XCTAssertEqual(
            String(data: PersonalLinerNotesStore.formatForDevice(note),
                   encoding: .utf8),
            "line1 line2 end")

        // Newlines are kept — they are the note's line structure.
        let multiline = PersonalLinerNote(
            subject: .album(artist: "A", title: "T"),
            story: "a\nb\tc\rd")
        XCTAssertEqual(
            String(data: PersonalLinerNotesStore.formatForDevice(multiline),
                   encoding: .utf8),
            "a\nb c d")
    }

    /// Every emitted byte is printable or a newline: the device atlas starts
    /// at 0x20, so nothing can render as the "?" fallback glyph.
    func testFormatForDeviceEmitsNoControlBytesExceptNewline() {
        let story = (0..<32).map { String(UnicodeScalar(UInt32($0))!) }.joined()
            + "plain text\u{7F}\u{85}"
        let note = PersonalLinerNote(subject: .album(artist: "A", title: "T"),
                                     story: story)
        let data = PersonalLinerNotesStore.formatForDevice(note, maxBytes: 4096)
        for byte in data {
            XCTAssertTrue(byte >= 0x20 || byte == 0x0A,
                          "byte \(byte) must not reach the device")
        }
        XCTAssertNotNil(String(data: data, encoding: .utf8))
    }

    /// Sanitization happens BEFORE the byte cap is applied, and truncation
    /// still walks whole characters.
    func testFormatForDeviceSanitizesBeforeTruncating() {
        let note = PersonalLinerNote(
            subject: .album(artist: "A", title: "T"),
            story: String(repeating: "a\t", count: 100)) // 200 raw bytes
        let data = PersonalLinerNotesStore.formatForDevice(note, maxBytes: 10)
        XCTAssertEqual(data.count, 10)
        // "a\t" sanitizes to "a " (2 bytes); 10 bytes is exactly five pairs,
        // so the truncated text ends on the sanitized space.
        XCTAssertEqual(String(data: data, encoding: .utf8), "a a a a a ")

        // Multi-byte characters still truncate on character boundaries.
        let unicode = PersonalLinerNote(
            subject: .album(artist: "A", title: "T"),
            story: "é\t😀ab")
        XCTAssertEqual(
            String(data: PersonalLinerNotesStore.formatForDevice(unicode,
                                                                 maxBytes: 4),
                   encoding: .utf8), "é ")
        XCTAssertNotNil(String(data: PersonalLinerNotesStore.formatForDevice(
            unicode, maxBytes: 7), encoding: .utf8))
    }

    /// Ordinary stories format byte-for-byte as before the fix.
    func testFormatForDeviceLeavesOrdinaryTextUntouched() {
        let story = "A story with é, 日本語 and 😀.\nSecond line."
        let note = PersonalLinerNote(subject: .album(artist: "A", title: "T"),
                                     story: story)
        XCTAssertEqual(String(data: PersonalLinerNotesStore.formatForDevice(note),
                              encoding: .utf8), story)
    }

    // MARK: - C2 adoption: writeDeviceSidecar uses the canonical check

    /// The symlink refusals surface as `unsafeSidecarPath` (the
    /// SafeMountPathError mapping), not as a generic write failure.
    func testWriteDeviceSidecarMapsUnsafePathsToUnsafeSidecarPath() throws {
        let root = try temporaryDirectory("DenPodESidecarMapping")
        defer { try? FileManager.default.removeItem(at: root) }
        let mount = root.appendingPathComponent("mount", isDirectory: true)
        let outside = root.appendingPathComponent("outside", isDirectory: true)
        try FileManager.default.createDirectory(at: mount, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: outside, withIntermediateDirectories: true)
        let store = PersonalLinerNotesStore(
            baseURL: root.appendingPathComponent("notes", isDirectory: true))
        let note = PersonalLinerNote(subject: .album(artist: "A", title: "T"),
                                     story: "Escape")

        // A symlinked Covers directory.
        try FileManager.default.createSymbolicLink(
            at: mount.appendingPathComponent("Covers", isDirectory: true),
            withDestinationURL: outside)
        do {
            try store.writeDeviceSidecar(forHash: 42, note: note, to: mount)
            XCTFail("a symlinked Covers directory must be refused")
        } catch let error as PersonalLinerNotesError {
            guard case .unsafeSidecarPath = error else {
                return XCTFail("expected unsafeSidecarPath, got \(error)")
            }
        }
        XCTAssertTrue(try FileManager.default.contentsOfDirectory(
            atPath: outside.path).isEmpty)

        // A symlinked destination file inside a real Covers directory.
        try FileManager.default.removeItem(
            at: mount.appendingPathComponent("Covers", isDirectory: true))
        let covers = mount.appendingPathComponent("Covers", isDirectory: true)
        try FileManager.default.createDirectory(at: covers,
                                                withIntermediateDirectories: true)
        let victim = root.appendingPathComponent("victim.txt")
        try Data("do not touch".utf8).write(to: victim)
        try FileManager.default.createSymbolicLink(
            at: covers.appendingPathComponent(String(format: "%016llx.txt", UInt64(7))),
            withDestinationURL: victim)
        do {
            try store.writeDeviceSidecar(forHash: 7, note: note, to: mount)
            XCTFail("a symlinked destination must be refused")
        } catch let error as PersonalLinerNotesError {
            guard case .unsafeSidecarPath = error else {
                return XCTFail("expected unsafeSidecarPath, got \(error)")
            }
        }
        XCTAssertEqual(try Data(contentsOf: victim), Data("do not touch".utf8))
    }

    /// The canonical check still writes cleanly on an ordinary mount, and
    /// the payload is the sanitized device text (UT1 applied on the way out).
    func testWriteDeviceSidecarWritesSanitizedPayloadOnCleanMount() throws {
        let root = try temporaryDirectory("DenPodESidecarClean")
        defer { try? FileManager.default.removeItem(at: root) }
        let mount = root.appendingPathComponent("mount", isDirectory: true)
        try FileManager.default.createDirectory(at: mount,
                                                withIntermediateDirectories: true)
        let store = PersonalLinerNotesStore(
            baseURL: root.appendingPathComponent("notes", isDirectory: true))
        let note = PersonalLinerNote(subject: .album(artist: "A", title: "T"),
                                     story: "rainy\tafternoon\nsecond line")
        try store.writeDeviceSidecar(forHash: 0x0123456789abcdef, note: note,
                                     to: mount)

        let written = try Data(contentsOf: PersonalLinerNotesStore.sidecarURL(
            forHash: 0x0123456789abcdef, mount: mount))
        XCTAssertEqual(String(data: written, encoding: .utf8),
                       "rainy afternoon\nsecond line")
        XCTAssertEqual(written, PersonalLinerNotesStore.formatForDevice(note))
    }
}

// MARK: - Lane F regression tests (merged from BugHuntFixFragmentF.swift)

// Regression tests for the historical read-only bug hunt, fix lane F
// (companion library layer): C2 (MoodCompass `.denpod` parent-symlink
// escape), CC7 (DeviceBootstrap device.json / empty-index containment),
// AE2 (ID3v2.2 tag-header size read as plain BE32 instead of syncsafe),
// and the C2/CC7 SafeMountPath adoption across the lane's sidecar readers
// and writers (DenPodCoverWriter, DeviceSettingsStore, FirmwareUpdatePackage
// staging, DenPodIndexWriter/DenPodIndexReader).
//
// Every fixture is a temporary directory with a UUID name, removed in
// tearDown; nothing touches the network or the repository.


final class BugHuntFixTestsF: XCTestCase {

    private var root: URL!
    private var mount: URL!
    private var outside: URL!

    override func setUpWithError() throws {
        root = FileManager.default.temporaryDirectory
            .appendingPathComponent("BugHuntFixTestsF-\(UUID().uuidString)",
                                    isDirectory: true)
        mount = root.appendingPathComponent("mount", isDirectory: true)
        outside = root.appendingPathComponent("outside", isDirectory: true)
        try FileManager.default.createDirectory(at: mount,
                                                withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: outside,
                                                withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let root { try? FileManager.default.removeItem(at: root) }
        root = nil
        mount = nil
        outside = nil
    }

    // MARK: - helpers

    private func symlink(_ link: URL, to destination: URL) throws {
        try FileManager.default.createSymbolicLink(at: link,
                                                   withDestinationURL: destination)
    }

    /// A `.denpod` inside the mount that is a symlink to a directory OUTSIDE
    /// the mount — the C2/CC7 escape shape.
    private func plantSymlinkedDenpod() throws -> URL {
        let escaped = outside.appendingPathComponent("escaped", isDirectory: true)
        try FileManager.default.createDirectory(at: escaped,
                                                withIntermediateDirectories: true)
        try symlink(mount.appendingPathComponent(".denpod", isDirectory: true),
                    to: escaped)
        return escaped
    }

    private var sampleTable: MoodCompassTable {
        MoodCompassTable(entries: [
            MoodEntry(hash: 11, coordinate: MoodCoordinate(valence: 40, arousal: 60)),
            MoodEntry(hash: 12, coordinate: MoodCoordinate(valence: -40, arousal: -60)),
        ])
    }

    private var sampleCoverImages: DenPodCoverImages {
        DenPodCoverImages(
            cover68: Data(repeating: 0x11, count: DenPodCoverWriter.bytes68),
            cover112: Data(repeating: 0x22, count: DenPodCoverWriter.bytes112))
    }

    private func syncsafeBytes(_ value: Int) -> [UInt8] {
        [UInt8((value >> 21) & 0x7F), UInt8((value >> 14) & 0x7F),
         UInt8((value >> 7) & 0x7F), UInt8(value & 0x7F)]
    }

    // MARK: - C2: MoodCompassTable

    func testMoodCompassWriteRefusesASymlinkedDenpodParent() throws {
        let escaped = try plantSymlinkedDenpod()

        XCTAssertThrowsError(try sampleTable.write(to: mount)) { error in
            guard case SafeMountPathError.symlinkComponent = error else {
                return XCTFail("expected symlinkComponent, got \(error)")
            }
        }
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: escaped.appendingPathComponent("mood-compass.bin").path),
            "nothing may be written through the symlinked .denpod")
    }

    func testMoodCompassLoadReturnsNilForASymlinkedDenpodParent() throws {
        // A valid table sits outside the mount; the symlinked `.denpod` must
        // not be followed to read it.
        let escaped = try plantSymlinkedDenpod()
        try sampleTable.encoded.write(
            to: escaped.appendingPathComponent("mood-compass.bin"))

        XCTAssertNil(MoodCompassTable.load(from: mount))
    }

    func testMoodCompassLoadReturnsNilForASymlinkedTableFile() throws {
        let denpod = mount.appendingPathComponent(".denpod", isDirectory: true)
        try FileManager.default.createDirectory(at: denpod,
                                                withIntermediateDirectories: true)
        let outsideFile = outside.appendingPathComponent("mood-compass.bin")
        try sampleTable.encoded.write(to: outsideFile)
        try symlink(denpod.appendingPathComponent("mood-compass.bin"), to: outsideFile)

        XCTAssertNil(MoodCompassTable.load(from: mount))
    }

    func testMoodCompassWriteRefusesASymlinkedTableFile() throws {
        let denpod = mount.appendingPathComponent(".denpod", isDirectory: true)
        try FileManager.default.createDirectory(at: denpod,
                                                withIntermediateDirectories: true)
        let outsideFile = outside.appendingPathComponent("mood-compass.bin")
        try Data("stale".utf8).write(to: outsideFile)
        try symlink(denpod.appendingPathComponent("mood-compass.bin"), to: outsideFile)

        XCTAssertThrowsError(try sampleTable.write(to: mount)) { error in
            guard case SafeMountPathError.symlinkTarget = error else {
                return XCTFail("expected symlinkTarget, got \(error)")
            }
        }
        XCTAssertEqual(try Data(contentsOf: outsideFile), Data("stale".utf8),
                       "the symlink target outside the mount is untouched")
    }

    func testMoodCompassLoadRefusesAnOversizedFile() throws {
        let denpod = mount.appendingPathComponent(".denpod", isDirectory: true)
        try FileManager.default.createDirectory(at: denpod,
                                                withIntermediateDirectories: true)
        try Data(repeating: 0, count: MoodCompassTable.maximumFileBytes + 1)
            .write(to: denpod.appendingPathComponent("mood-compass.bin"))

        XCTAssertNil(MoodCompassTable.load(from: mount),
                     "a file over the cap is refused before it is loaded")
    }

    func testMoodCompassRoundTripStillWorksOnACleanMount() throws {
        XCTAssertNil(MoodCompassTable.load(from: mount))
        try sampleTable.write(to: mount)
        XCTAssertEqual(MoodCompassTable.load(from: mount), sampleTable)
    }

    // MARK: - CC7: DeviceBootstrap

    func testDeviceJSONWriteRefusesASymlinkedDenpodDirectory() throws {
        let escaped = try plantSymlinkedDenpod()

        XCTAssertThrowsError(try DeviceBootstrap.writeDeviceJSON(
            at: mount, deviceName: "DenPod", version: "1.0",
            bootloader: "1.0", boardID: 6)) { error in
            guard case SafeMountPathError.symlinkTarget = error else {
                return XCTFail("expected symlinkTarget, got \(error)")
            }
        }
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: escaped.appendingPathComponent("device.json").path),
            "no device.json is written through the symlinked .denpod")
    }

    func testDeviceJSONReadReturnsNilForASymlinkedDenpodDirectory() throws {
        let escaped = try plantSymlinkedDenpod()
        let record = DeviceJSONFile(name: "DenPod", version: "1.0", board: 6)
        try JSONEncoder().encode(record).write(
            to: escaped.appendingPathComponent("device.json"))

        XCTAssertNil(DeviceBootstrap.readDeviceJSON(at: mount))
    }

    func testDeviceJSONLegacyRegularFileMarkerStillReadsAndWrites() throws {
        // The old spelling: `.denpod` is a regular FILE holding the JSON. It
        // keeps working — only a symlinked marker is refused.
        let marker = mount.appendingPathComponent(".denpod")
        let record = DeviceJSONFile(name: "Legacy", version: "0.9", board: 6)
        try JSONEncoder().encode(record).write(to: marker)

        XCTAssertEqual(DeviceBootstrap.readDeviceJSON(at: mount), record)

        try DeviceBootstrap.writeDeviceJSON(at: mount, deviceName: "Legacy",
                                            version: "1.0", bootloader: nil,
                                            boardID: 6)
        let updated = DeviceBootstrap.readDeviceJSON(at: mount)
        XCTAssertEqual(updated?.version, "1.0")
        XCTAssertEqual(updated?.name, "Legacy",
                       "the merge preserves fields the new record does not know")
        let values = try marker.resourceValues(forKeys: [.isRegularFileKey])
        XCTAssertEqual(values.isRegularFile, true,
                       "the legacy spelling still writes the marker file itself")
    }

    func testDeviceJSONLegacySymlinkMarkerIsNotFollowed() throws {
        // `.denpod` is a symlink to a FILE outside the mount holding valid
        // JSON: the legacy regular-file spelling must not be followed through
        // the symlink, in either direction.
        let outsideFile = outside.appendingPathComponent("marker.json")
        let record = DeviceJSONFile(name: "Escape", version: "1.0", board: 6)
        let encoded = try JSONEncoder().encode(record)
        try encoded.write(to: outsideFile)
        try symlink(mount.appendingPathComponent(".denpod"), to: outsideFile)

        XCTAssertNil(DeviceBootstrap.readDeviceJSON(at: mount))
        XCTAssertThrowsError(try DeviceBootstrap.writeDeviceJSON(
            at: mount, deviceName: "DenPod", version: "1.0",
            bootloader: nil, boardID: 6)) { error in
            guard case SafeMountPathError.symlinkTarget = error else {
                return XCTFail("expected symlinkTarget, got \(error)")
            }
        }
        XCTAssertEqual(try Data(contentsOf: outsideFile), encoded,
                       "the file outside the mount is untouched")
    }

    func testEnsureEmptyIndexRefusesASymlinkedIndexFile() throws {
        let outsideIndex = outside.appendingPathComponent("denpod-index")
        try Data("outside bytes".utf8).write(to: outsideIndex)
        try symlink(mount.appendingPathComponent(DenPodIndexWriter.fileName),
                    to: outsideIndex)

        XCTAssertThrowsError(try DeviceBootstrap.ensureEmptyIndex(at: mount)) { error in
            guard case SafeMountPathError.symlinkTarget = error else {
                return XCTFail("expected symlinkTarget, got \(error)")
            }
        }
        XCTAssertEqual(try Data(contentsOf: outsideIndex), Data("outside bytes".utf8),
                       "the file outside the mount is untouched")
    }

    func testBootstrapPairStillWorksOnACleanMount() throws {
        try DeviceBootstrap.writeBootstrapFiles(at: mount, deviceName: "DenPod",
                                                version: "1.0", bootloader: "1.0",
                                                boardID: 6)
        XCTAssertEqual(DeviceBootstrap.readDeviceJSON(at: mount)?.name, "DenPod")
        XCTAssertEqual(
            try DenPodIndexWriter.readTracks(at: DeviceBootstrap.indexURL(at: mount)),
            [])
    }

    // MARK: - C2/CC7 class: the index writer and reader

    func testIndexWriteRefusesASymlinkedIndexFile() throws {
        let outsideIndex = outside.appendingPathComponent("denpod-index")
        try Data("outside bytes".utf8).write(to: outsideIndex)
        let indexURL = mount.appendingPathComponent(DenPodIndexWriter.fileName)
        try symlink(indexURL, to: outsideIndex)

        XCTAssertThrowsError(try DenPodIndexWriter.write([], to: indexURL)) { error in
            guard case SafeMountPathError.symlinkTarget = error else {
                return XCTFail("expected symlinkTarget, got \(error)")
            }
        }
        XCTAssertEqual(try Data(contentsOf: outsideIndex), Data("outside bytes".utf8))
    }

    func testIndexReadRefusesASymlinkedIndexFile() throws {
        // A valid index outside the mount, reached through a symlink at the
        // mount's root: the reader must refuse it, not map it.
        let outsideIndex = outside.appendingPathComponent("denpod-index")
        _ = try DenPodIndexWriter.write([], to: outsideIndex)
        let indexURL = mount.appendingPathComponent(DenPodIndexWriter.fileName)
        try symlink(indexURL, to: outsideIndex)

        XCTAssertThrowsError(try DenPodIndexWriter.readTracks(at: indexURL)) { error in
            guard case SafeMountPathError.symlinkTarget = error else {
                return XCTFail("expected symlinkTarget, got \(error)")
            }
        }
    }

    func testIndexWriteAndReadStillWorkOnACleanMount() throws {
        let hash = ContentHash(String(repeating: "a", count: 64))!
        let track = DenPodIndexTrack(contentHash: hash, path: "Music/a.flac",
                                     lengthBytes: 1234)
        let indexURL = mount.appendingPathComponent(DenPodIndexWriter.fileName)
        _ = try DenPodIndexWriter.write([track], to: indexURL)
        XCTAssertEqual(try DenPodIndexWriter.readTracks(at: indexURL).map(\.path),
                       ["Music/a.flac"])
    }

    // MARK: - C2/CC7 class: DenPodCoverWriter

    func testCoverWriteRefusesASymlinkedCoversDirectory() throws {
        let escaped = outside.appendingPathComponent("escaped", isDirectory: true)
        try FileManager.default.createDirectory(at: escaped,
                                                withIntermediateDirectories: true)
        try symlink(mount.appendingPathComponent("Covers", isDirectory: true),
                    to: escaped)

        XCTAssertThrowsError(try DenPodCoverWriter.write(sampleCoverImages,
                                                         hash64: 1, to: mount)) { error in
            guard case DenPodCoverWriter.CoverError.writeFailed = error else {
                return XCTFail("expected writeFailed, got \(error)")
            }
        }
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(atPath: escaped.path),
                       [],
                       "no cover is written through the symlinked Covers directory")
    }

    func testCoverWriteRefusesASymlinkedCoverFile() throws {
        let covers = mount.appendingPathComponent("Covers", isDirectory: true)
        try FileManager.default.createDirectory(at: covers,
                                                withIntermediateDirectories: true)
        let name = DenPodCoverWriter.fileName(hash64: 1,
                                              size: DenPodCoverWriter.size68)
        let outsideFile = outside.appendingPathComponent(name)
        let stale = Data(repeating: 0xAA, count: DenPodCoverWriter.bytes68)
        try stale.write(to: outsideFile)
        try symlink(covers.appendingPathComponent(name), to: outsideFile)

        XCTAssertThrowsError(try DenPodCoverWriter.write(sampleCoverImages,
                                                         hash64: 1, to: mount)) { error in
            guard case DenPodCoverWriter.CoverError.writeFailed = error else {
                return XCTFail("expected writeFailed, got \(error)")
            }
        }
        XCTAssertEqual(try Data(contentsOf: outsideFile), stale,
                       "the file outside the mount is untouched")
    }

    func testCoverWriteStillWorksOnACleanMount() throws {
        let urls = try DenPodCoverWriter.write(sampleCoverImages, hash64: 1, to: mount)
        XCTAssertEqual(urls.count, 2)
        XCTAssertEqual(try Data(contentsOf: urls[0]), sampleCoverImages.cover68)
        XCTAssertEqual(try Data(contentsOf: urls[1]), sampleCoverImages.cover112)
    }

    // MARK: - C2/CC7 class: DeviceSettingsStore

    func testSettingsWriteRefusesASymlinkedDenpodDirectory() throws {
        let escaped = try plantSymlinkedDenpod()

        XCTAssertThrowsError(try DeviceSettingsStore.write(DeviceSettings(), to: mount)) {
            error in
            guard case SafeMountPathError.symlinkComponent = error else {
                return XCTFail("expected symlinkComponent, got \(error)")
            }
        }
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: escaped.appendingPathComponent("settings.bin").path))
        XCTAssertFalse(FileManager.default.fileExists(
            atPath: escaped.appendingPathComponent("settings.json").path))
    }

    func testSettingsReadRefusesASymlinkedDenpodDirectory() throws {
        // Valid settings outside the mount, reached through a symlinked
        // `.denpod`: the read must throw, not follow the link and not report
        // "no settings".
        let escaped = outside.appendingPathComponent("escaped", isDirectory: true)
        try FileManager.default.createDirectory(at: escaped,
                                                withIntermediateDirectories: true)
        try DeviceSettingsStore.write(DeviceSettings(accentIndex: 2), to: escaped)
        try symlink(mount.appendingPathComponent(".denpod", isDirectory: true),
                    to: escaped)

        XCTAssertThrowsError(try DeviceSettingsStore.read(from: mount)) { error in
            guard case SafeMountPathError.symlinkComponent = error else {
                return XCTFail("expected symlinkComponent, got \(error)")
            }
        }
    }

    func testSettingsWriteRefusesASymlinkedSettingsFile() throws {
        let denpod = mount.appendingPathComponent(".denpod", isDirectory: true)
        try FileManager.default.createDirectory(at: denpod,
                                                withIntermediateDirectories: true)
        let outsideFile = outside.appendingPathComponent("settings.bin")
        try Data("stale".utf8).write(to: outsideFile)
        try symlink(denpod.appendingPathComponent("settings.bin"), to: outsideFile)

        XCTAssertThrowsError(try DeviceSettingsStore.write(DeviceSettings(), to: mount)) {
            error in
            guard case SafeMountPathError.symlinkTarget = error else {
                return XCTFail("expected symlinkTarget, got \(error)")
            }
        }
        XCTAssertEqual(try Data(contentsOf: outsideFile), Data("stale".utf8),
                       "the file outside the mount is untouched")
    }

    func testSettingsRoundTripStillWorksOnACleanMount() throws {
        let settings = DeviceSettings(accentIndex: 3, volume255: 42)
        try DeviceSettingsStore.write(settings, to: mount)
        XCTAssertEqual(try DeviceSettingsStore.read(from: mount), settings)
    }

    // MARK: - C2/CC7 class: FirmwareUpdatePackage staging

    private let boardID: UInt32 = 6
    private let loadAddress: UInt32 = 0x0800_0000
    private let keyID: UInt16 = 0x64B1
    private var payload: [UInt8] { (0..<1500).map { UInt8($0 & 0xFF) } }
    private var payloadHash: ContentHash { UpdateFixtures.contentHash(of: payload) }
    private var signature: Ed25519Signature { UpdateFixtures.ed25519() }

    private func slotRecord(slot: BootSlot) -> BootManifestRecord {
        BootManifestRecord(slot: slot, boardID: boardID, loadAddress: loadAddress,
                           imageLength: UInt32(payload.count),
                           imageSector: slot == .zero
                               ? FirmwareUpdatePackage.slotZeroImageSector
                               : FirmwareUpdatePackage.slotOneImageSector,
                           keyID: keyID, imageSHA256: payloadHash,
                           signature: signature)
    }

    /// A minimal valid DENPUPD1 package, built the same way
    /// `FirmwareUpdatePackageTests` builds its fixtures.
    private func packageBytes() -> [UInt8] {
        var header = [UInt8](repeating: 0, count: 512)
        RecordBytes.put(magic: "DENPUPD1", into: &header, at: 0)
        RecordBytes.put(UInt16(1), into: &header, at: 8)
        RecordBytes.put(UInt16(0), into: &header, at: 10)
        RecordBytes.put(boardID, into: &header, at: 12)
        RecordBytes.put(loadAddress, into: &header, at: 16)
        RecordBytes.put(UInt32(payload.count), into: &header, at: 20)
        RecordBytes.put(keyID, into: &header, at: 24)
        RecordBytes.put(UInt16(0), into: &header, at: 26)
        header.replaceSubrange(28..<60, with: Array(hex: payloadHash.hex))
        UpdateFixtures.reseal(&header)
        return header
            + slotRecord(slot: .zero).encoded()
            + slotRecord(slot: .one).encoded()
            + payload
    }

    func testFirmwareStageRefusesASymlinkedDenpodDirectory() throws {
        let packageURL = root.appendingPathComponent("package.denpod")
        try Data(packageBytes()).write(to: packageURL)
        let escaped = try plantSymlinkedDenpod()

        XCTAssertThrowsError(try FirmwareUpdatePackage.stage(from: packageURL,
                                                             toVolume: mount)) { error in
            guard case SafeMountPathError.symlinkComponent = error else {
                return XCTFail("expected symlinkComponent, got \(error)")
            }
        }
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(atPath: escaped.path),
                       [],
                       "no package byte is staged through the symlinked .denpod")
    }

    func testFirmwareStageStillWorksOnACleanMount() throws {
        let bytes = packageBytes()
        let packageURL = root.appendingPathComponent("package.denpod")
        try Data(bytes).write(to: packageURL)

        let staged = try FirmwareUpdatePackage.stage(from: packageURL, toVolume: mount)
        XCTAssertEqual(staged.destinationURL,
                       mount.appendingPathComponent(".denpod/update.denpod"))
        XCTAssertEqual(try Data(contentsOf: staged.destinationURL), Data(bytes))
    }

    // MARK: - AE2: ID3v2 tag-header size is syncsafe, high bit zero

    /// A v2.2 tag whose declared size needs two syncsafe bytes (200): read as
    /// plain big-endian the same four bytes claim 328, which pushes the frame
    /// walk past the tag into the bytes that follow it.
    private func v22TagWithTrailingFakeFrame(fakeID: String,
                                             fakeText: String) -> Data {
        var body: [UInt8] = []
        // One real TRK frame: track 7.
        let trkPayload: [UInt8] = [3] + Array("7".utf8)
        body += Array("TRK".utf8)
        body += [0, 0, UInt8(trkPayload.count)]
        body += trkPayload
        // Filler frames tiling the rest of the 200-byte body exactly.
        let fillerPayload = [UInt8](repeating: 0, count: 26)
        for _ in 0..<6 {
            body += Array("ZZZ".utf8)
            body += [0, 0, UInt8(fillerPayload.count)]
            body += fillerPayload
        }
        precondition(body.count == 200)
        // The bytes after the tag (the "audio"): a fake frame a too-long walk
        // would accept.
        let fakePayload: [UInt8] = [3] + Array(fakeText.utf8)
        var trail: [UInt8] = []
        trail += Array(fakeID.utf8)
        trail += [0, 0, UInt8(fakePayload.count)]
        trail += fakePayload

        let header: [UInt8] = [0x49, 0x44, 0x33, 2, 0, 0] + syncsafeBytes(body.count)
        return Data(header + body + trail)
    }

    func testID3v22TagHeaderSizeIsSyncsafeSoTheNumberWalkStaysInsideTheTag() {
        // The fake TPA frame after the tag claims disc 3; only a walk that
        // overruns the declared tag size can reach it.
        let data = v22TagWithTrailingFakeFrame(fakeID: "TPA", fakeText: "3")

        let numbers = DenPodIndexWriter.numbers(in: data)
        XCTAssertEqual(numbers.track, 7,
                       "the real TRK frame inside the tag is still read")
        XCTAssertEqual(numbers.disc, 0,
                       "the fake TPA frame after the tag must not be reached")
    }

    func testID3v22TagHeaderSizeIsSyncsafeSoTheAlbumArtistWalkStaysInsideTheTag() {
        // No TP2 inside the tag; a fake TP2 after it claims an album artist.
        let data = v22TagWithTrailingFakeFrame(fakeID: "TP2", fakeText: "Fake")

        XCTAssertEqual(DenPodIndexWriter.albumArtist(in: data), "",
                       "the fake TP2 frame after the tag must not be reached")
    }

    func testID3TagHeaderSizeWithAHighBitSetIsRefused() {
        // v2.2: the first size byte carries its high bit. Plain-BE32 reading
        // would claim ~2 GB and walk to the end of the data; syncsafe reading
        // refuses the header outright.
        var body: [UInt8] = []
        let payload: [UInt8] = [3] + Array("5".utf8)
        body += Array("TRK".utf8)
        body += [0, 0, UInt8(payload.count)]
        body += payload
        let header: [UInt8] = [0x49, 0x44, 0x33, 2, 0, 0,
                               0x80, 0, 0, UInt8(body.count)]
        let data = Data(header + body)
        XCTAssertEqual(DenPodIndexWriter.numbers(in: data), .none)
        XCTAssertEqual(DenPodIndexWriter.albumArtist(in: data), "")

        // v2.3: the tag-header size is syncsafe there too, high bit zero.
        var body3: [UInt8] = []
        let payload3: [UInt8] = [3] + Array("5".utf8)
        body3 += Array("TRCK".utf8)
        body3 += [0, 0, 0, UInt8(payload3.count)]
        body3 += [0, 0]
        body3 += payload3
        let header3: [UInt8] = [0x49, 0x44, 0x33, 3, 0, 0,
                                0x80, 0, 0, UInt8(body3.count)]
        let data3 = Data(header3 + body3)
        XCTAssertEqual(DenPodIndexWriter.numbers(in: data3), .none)
    }

    func testID3v22LargeSyncsafeTagStillReadsItsOwnFrames() {
        // Positive control: a 200-byte v2.2 tag (size >= 128, so syncsafe and
        // big-endian readings diverge) with no trailing bytes still yields its
        // own track number.
        let data = v22TagWithTrailingFakeFrame(fakeID: "TPA", fakeText: "3")
        let tagOnly = Data(data.prefix(10 + 200))
        let numbers = DenPodIndexWriter.numbers(in: tagOnly)
        XCTAssertEqual(numbers.track, 7)
        XCTAssertEqual(numbers.disc, 0)
    }
}
