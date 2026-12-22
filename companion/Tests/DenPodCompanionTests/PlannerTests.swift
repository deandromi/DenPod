// DenPod companion — the plan, against the sentences in §7.7.
//
// Every case here is one sentence of the document or one arithmetic consequence
// of it, and the case names say which: a rename is not a transfer, what does not
// fit is a number before the transfer, the playable files go first. A test that
// restated the implementation instead would pass while the sentence was wrong.

import XCTest
@testable import DenPodCompanion

final class PlannerTests: XCTestCase {

    // MARK: - helpers

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    private func track(_ value: Int, path: String, bytes: UInt64 = 1_000,
                       format: AudioFormat = .flac, rate: UInt32 = 44_100,
                       depth: UInt16 = 16) -> Track {
        Track(contentHash: hash(value), path: path, bytes: bytes, format: format,
              sampleRate: rate, bitDepth: depth)
    }

    private func entry(_ value: Int, path: String, bytes: UInt64 = 1_000)
        -> DeviceEntry
    {
        DeviceEntry(sourceHash: hash(value), path: path, bytes: bytes)
    }

    private func snapshot(_ entries: [DeviceEntry], free: UInt64 = 1_000_000)
        -> DeviceSnapshot
    {
        DeviceSnapshot(entries: entries, freeBytes: free)
    }

    // MARK: - identity

    func testDeviceThatMatchesTheLibraryNeedsNothing() {
        let library = [track(1, path: "Music/a.flac"), track(2, path: "Music/b.flac")]
        let device = snapshot([entry(1, path: "Music/a.flac"),
                               entry(2, path: "Music/b.flac")])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertTrue(plan.isEmpty)
        XCTAssertEqual(plan.pendingCount, 0)
        XCTAssertEqual(plan.fit, .fits(spareBytes: 1_000_000))
    }

    func testNewTrackIsACopyAndCostsItsSize() {
        let plan = SyncPlanner.plan(library: [track(1, path: "Music/a.flac",
                                                   bytes: 4_000)],
                                    device: snapshot([]))

        XCTAssertEqual(plan.items.count, 1)
        XCTAssertEqual(plan.items[0].action, .copy)
        XCTAssertEqual(plan.items[0].bytes, 4_000)
        XCTAssertEqual(plan.requiredBytes, 4_000)
    }

    /// §7.7: "a renamed file is not a new transfer."
    func testRenameIsNotATransfer() {
        let library = [track(1, path: "Music/renamed.flac")]
        let device = snapshot([entry(1, path: "Music/original.flac", bytes: 9_999)])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.items.count, 1)
        XCTAssertEqual(plan.items[0].action, .rename(from: "Music/original.flac"))
        XCTAssertEqual(plan.items[0].path, "Music/renamed.flac")
        XCTAssertTrue(plan.transfers.isEmpty)
        XCTAssertEqual(plan.requiredBytes, 0)
        XCTAssertEqual(plan.freedBytes, 0)
    }

    /// A renaming plan costs no space, so it fits even on a full volume.
    func testRenameFitsOnAFullDevice() {
        let library = [track(1, path: "Music/b.flac")]
        let device = snapshot([entry(1, path: "Music/a.flac")], free: 0)

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.fit, .fits(spareBytes: 0))
    }

    // MARK: - a rename the volume cannot make

    /// §9.4's music volume is HFS+, which resolves case-insensitively, so
    /// `Music/A.flac` and `Music/a.flac` are one file. The executor refuses that
    /// move as `destinationOccupied`; the planner must not emit it, because a
    /// failure for a track that is already on the device is a lie in §7.7's
    /// failure list.
    func testACaseOnlyRenameIsRefusedWithANamedReason() {
        let library = [track(1, path: "Music/a.flac")]
        let device = snapshot([entry(1, path: "Music/A.flac")])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertTrue(plan.items.isEmpty)
        XCTAssertEqual(plan.refusals, [
            .caseOnlyRename(heldPath: "Music/A.flac", path: "Music/a.flac"),
        ])
        XCTAssertEqual(plan.pendingCount, 0)
    }

    /// The fold is on the whole path, not the file name: HFS+ folds a folder's
    /// case as well, and resolving the destination walks every component.
    func testACaseOnlyRenameInsideAFolderIsRefused() {
        let library = [track(1, path: "Music/Album/song.flac")]
        let device = snapshot([entry(1, path: "Music/album/song.flac")])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertTrue(plan.items.isEmpty)
        XCTAssertEqual(plan.refusals, [
            .caseOnlyRename(heldPath: "Music/album/song.flac",
                            path: "Music/Album/song.flac"),
        ])
    }

    /// A refusal is one line, not the plan: the rest of the library still goes
    /// across. A refusal that swallowed the plan would be worse than the failure
    /// it replaces.
    func testARefusedCaseOnlyRenameDoesNotStopTheRestOfThePlan() {
        let library = [track(1, path: "Music/a.flac"),
                       track(2, path: "Music/b.flac", bytes: 2_000)]
        let device = snapshot([entry(1, path: "Music/A.flac")])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.items.map(\.path), ["Music/b.flac"])
        XCTAssertEqual(plan.items.map(\.action), [.copy])
        XCTAssertEqual(plan.refusals.count, 1)
        XCTAssertEqual(plan.requiredBytes, 2_000)
    }

    /// The refusal is case only. Two spellings that differ in more than case are a
    /// real rename, and refusing them would leave the device holding a path the
    /// library does not name — one narrower reason must not become a blanket one.
    func testADifferentNameIsStillARename() {
        let library = [track(1, path: "Music/Album/a.flac")]
        let device = snapshot([entry(1, path: "Music/album/b.flac")])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertTrue(plan.refusals.isEmpty)
        XCTAssertEqual(plan.items.map(\.action),
                       [.rename(from: "Music/album/b.flac")])
    }

    /// The device keeps the case it has, so the next sync asks the same thing and
    /// gets the same refusal. Nothing oscillates, and nothing fails.
    func testARefusedCaseOnlyRenameRepeatsInsteadOfBecomingWork() {
        let library = [track(1, path: "Music/a.flac")]
        let device = snapshot([entry(1, path: "Music/A.flac")])

        let first = SyncPlanner.plan(library: library, device: device)
        let second = SyncPlanner.plan(library: library, device: device)

        XCTAssertTrue(second.items.isEmpty)
        XCTAssertEqual(second.refusals, first.refusals)
    }

    // MARK: - a write the volume would fold onto a path the plan holds

    /// §7.7's order runs every transfer before every rename, so the device file a
    /// rename is about to move is still there when the copies write. §9.4's volume
    /// folds case, so a copy to `Music/a.flac` writes the file held at
    /// `Music/A.flac` and truncates it; the rename then reads content that is not
    /// the track it was told to move. The truncation was a successful write, so
    /// nothing fails until afterwards, by which time the bytes are gone. The copy
    /// is refused, by name, and the rest of the plan is untouched.
    func testACopyOntoACaseVariantOfARenameHeldPathIsRefused() {
        let library = [track(1, path: "Music/moved.flac"),
                       track(2, path: "Music/a.flac", bytes: 2_000)]
        let device = snapshot([entry(1, path: "Music/A.flac", bytes: 3_000)])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.refusals, [
            .transferOntoHeldPath(heldPath: "Music/A.flac",
                                  path: "Music/a.flac"),
        ])
        // The content the rename carries is still moved, and the refused copy is
        // not work: one refused line is not a refused plan.
        XCTAssertEqual(plan.items.map(\.action), [.rename(from: "Music/A.flac")])
        XCTAssertEqual(plan.items.map(\.path), ["Music/moved.flac"])
        XCTAssertEqual(plan.pendingCount, 1)
        XCTAssertEqual(plan.requiredBytes, 0)
    }

    func testARefusedCopyDoesNotStopTheRestOfThePlan() {
        let library = [track(1, path: "Music/moved.flac"),
                       track(2, path: "Music/a.flac", bytes: 2_000),
                       track(3, path: "Music/b.flac", bytes: 500)]
        let device = snapshot([entry(1, path: "Music/A.flac", bytes: 3_000)])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.items.map(\.action), [
            .copy,
            .rename(from: "Music/A.flac"),
        ])
        XCTAssertEqual(plan.items.map(\.path), ["Music/b.flac", "Music/moved.flac"])
        XCTAssertEqual(plan.refusals.count, 1)
        XCTAssertEqual(plan.pendingCount, 2)
        XCTAssertEqual(plan.requiredBytes, 500)
    }

    /// A conversion's destination is a write like a copy's, so the same fold
    /// refuses it. Its output size is not known yet, and the refusal keeps that
    /// unknown out of the fit: the line is not work, so it is not a number.
    func testAConversionOntoACaseVariantOfARenameHeldPathIsRefused() {
        let library = [track(1, path: "Music/moved.wma"),
                       track(2, path: "Music/track.wma", format: .wma)]
        let device = snapshot([entry(1, path: "Music/Track.wma")])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.refusals, [
            .transferOntoHeldPath(heldPath: "Music/Track.wma",
                                  path: "Music/track.wma"),
        ])
        XCTAssertEqual(plan.items.map(\.action), [.rename(from: "Music/Track.wma")])
        XCTAssertEqual(plan.unknownSizes, 0)
        XCTAssertEqual(plan.pendingCount, 1)
    }

    /// The fold does not have to change anything. A person can move the old file
    /// to a new name and put different content at the same path; the copy would
    /// truncate exactly the file the rename is about to move.
    func testACopyOntoTheRenameHeldPathItselfIsRefused() {
        let library = [track(1, path: "Music/moved.flac"),
                       track(2, path: "Music/A.flac", bytes: 2_000)]
        let device = snapshot([entry(1, path: "Music/A.flac", bytes: 3_000)])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.refusals, [
            .transferOntoHeldPath(heldPath: "Music/A.flac",
                                  path: "Music/A.flac"),
        ])
        XCTAssertEqual(plan.items.map(\.action), [.rename(from: "Music/A.flac")])
    }

    /// The rule is about what the plan holds, not about the word "rename": an
    /// entry a library track keeps at its own spelling is held just as firmly, and
    /// a copy the volume folds onto it would truncate it. Two library paths that
    /// fold together need a case-sensitive Mac volume to exist at all, which is
    /// why the rename corner is the reachable one; this case pins the rule all the
    /// same.
    func testACopyOntoACaseVariantOfAKeptEntryIsRefused() {
        let library = [track(1, path: "Music/Album/A.flac"),
                       track(2, path: "Music/album/a.flac", bytes: 2_000)]
        let device = snapshot([entry(1, path: "Music/Album/A.flac", bytes: 3_000)])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.refusals, [
            .transferOntoHeldPath(heldPath: "Music/Album/A.flac",
                                  path: "Music/album/a.flac"),
        ])
        XCTAssertTrue(plan.items.isEmpty)
        XCTAssertEqual(plan.pendingCount, 0)
    }

    /// The rule is about the order, not about the fold. A removal runs before the
    /// transfers and vacates its path, so a copy onto a case-variant of a removal's
    /// path is safe and stays in the plan: that order is what frees the space the
    /// copy then spends (§7.7).
    func testACopyOntoACaseVariantOfARemovalsPathIsAllowed() {
        let library = [track(2, path: "Music/a.flac", bytes: 400)]
        let device = snapshot([entry(9, path: "Music/A.flac", bytes: 1_000)])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertTrue(plan.refusals.isEmpty)
        XCTAssertEqual(plan.items.map(\.action), [.remove, .copy])
        XCTAssertEqual(plan.items.map(\.path), ["Music/A.flac", "Music/a.flac"])
        XCTAssertEqual(plan.freedBytes, 1_000)
        XCTAssertEqual(plan.requiredBytes, 400)
        XCTAssertEqual(plan.fit, .fits(spareBytes: 1_000_600))
    }

    /// Two copies whose destinations the volume resolves as one file cannot both
    /// exist: the later one truncates what the earlier one wrote, and the report
    /// would claim both. The earlier line keeps the path and the later one is
    /// refused, because the order is what it is and a refusal is named.
    func testTwoCopiesOntoOneFoldedDestinationRefuseTheLater() {
        let library = [track(1, path: "Music/a.flac", bytes: 1_000),
                       track(2, path: "Music/A.flac", bytes: 2_000)]
        let device = snapshot([])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.refusals, [
            .transferOntoHeldPath(heldPath: "Music/a.flac",
                                  path: "Music/A.flac"),
        ])
        XCTAssertEqual(plan.items.map(\.path), ["Music/a.flac"])
        XCTAssertEqual(plan.pendingCount, 1)
        XCTAssertEqual(plan.requiredBytes, 1_000)
    }

    /// The refusal costs one sync, not the line: unlike a case-only rename, the
    /// obstacle is a file this plan moves away. Once the rename has run, the held
    /// path is free and the next plan sends the copy it refused.
    func testTheRefusedCopyIsSentOnceTheRenameHasMovedTheHeldFile() {
        let library = [track(1, path: "Music/moved.flac"),
                       track(2, path: "Music/a.flac", bytes: 2_000)]
        let first = SyncPlanner.plan(
            library: library,
            device: snapshot([entry(1, path: "Music/A.flac")]))

        XCTAssertEqual(first.refusals.count, 1)

        // The device after that plan ran: the rename happened, the copy did not,
        // so nothing is at the old spelling.
        let after = snapshot([entry(1, path: "Music/moved.flac", bytes: 1_000)])
        let second = SyncPlanner.plan(library: library, device: after)

        XCTAssertTrue(second.refusals.isEmpty)
        XCTAssertEqual(second.items.map(\.action), [.copy])
        XCTAssertEqual(second.items.map(\.path), ["Music/a.flac"])
    }

    // MARK: - a rename the volume would fold onto a path the plan holds

    /// The same fold, on the other line. Every transfer runs before every rename,
    /// so by the time the rename moves, the copy's file is at its destination; a
    /// rename whose destination folds onto that path fails as
    /// `destinationOccupied` — and fails again on every plan, because the copy is
    /// still there. The earlier line keeps the path and the rename is refused by
    /// name.
    func testARenameOntoACaseVariantOfACopysDestinationIsRefused() {
        let library = [track(1, path: "Music/New/track.flac"),
                       track(2, path: "Music/new/track.flac", bytes: 2_000)]
        let device = snapshot([entry(1, path: "Music/old/track.flac", bytes: 3_000)])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.refusals, [
            .renameOntoHeldPath(heldPath: "Music/new/track.flac",
                                path: "Music/New/track.flac"),
        ])
        XCTAssertEqual(plan.items.map(\.action), [.copy])
        XCTAssertEqual(plan.items.map(\.path), ["Music/new/track.flac"])
        XCTAssertEqual(plan.pendingCount, 1)
        XCTAssertEqual(plan.requiredBytes, 2_000)
    }

    /// The fold is symmetric, and so is the refusal: whichever spelling the copy
    /// writes, the rename asking for the other one is the line that gives way.
    func testTheRenameGivesWayInEitherSpelling() {
        let library = [track(1, path: "Music/new/track.flac"),
                       track(2, path: "Music/New/track.flac", bytes: 2_000)]
        let device = snapshot([entry(1, path: "Music/old/track.flac", bytes: 3_000)])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.refusals, [
            .renameOntoHeldPath(heldPath: "Music/New/track.flac",
                                path: "Music/new/track.flac"),
        ])
        XCTAssertEqual(plan.items.map(\.action), [.copy])
        XCTAssertEqual(plan.items.map(\.path), ["Music/New/track.flac"])
    }

    /// The collision does not have to be a fold: a copy written exactly where the
    /// rename is going is the same occupied destination. The rule is about the
    /// path the plan holds, not about the two spellings differing.
    func testARenameOntoACopysExactDestinationIsRefused() {
        let library = [track(1, path: "Music/new/track.flac"),
                       track(2, path: "Music/new/track.flac", bytes: 2_000)]
        let device = snapshot([entry(1, path: "Music/old/track.flac", bytes: 3_000)])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.refusals, [
            .renameOntoHeldPath(heldPath: "Music/new/track.flac",
                                path: "Music/new/track.flac"),
        ])
        XCTAssertEqual(plan.items.map(\.action), [.copy])
        XCTAssertEqual(plan.items.map(\.path), ["Music/new/track.flac"])
    }

    func testTrackTheLibraryLostIsRemovedAndGivesItsSpaceBack() {
        let device = snapshot([entry(7, path: "Music/old.flac", bytes: 5_000)],
                              free: 100)

        let plan = SyncPlanner.plan(library: [], device: device)

        XCTAssertEqual(plan.items.count, 1)
        XCTAssertEqual(plan.items[0].action, .remove)
        XCTAssertEqual(plan.items[0].path, "Music/old.flac")
        XCTAssertEqual(plan.freedBytes, 5_000)
        XCTAssertEqual(plan.fit, .fits(spareBytes: 5_100))
    }

    /// A second device file claiming the same source is a leftover, and the
    /// device may not hold two of one track (§7.3's one library).
    func testDuplicateDeviceEntriesOneIsKeptAndOneRemoved() {
        let library = [track(1, path: "Music/a.flac")]
        let device = snapshot([entry(1, path: "Music/a.flac"),
                               entry(1, path: "Music/a copy.flac", bytes: 800)])

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.items.count, 1)
        XCTAssertEqual(plan.items[0].action, .remove)
        XCTAssertEqual(plan.items[0].path, "Music/a copy.flac")
        XCTAssertEqual(plan.freedBytes, 800)
    }

    // MARK: - transformation

    func testPlayableFileNeedsNoTransformation() {
        let t = track(1, path: "Music/a.flac", format: .flac, rate: 44_100, depth: 16)
        XCTAssertEqual(t.transformation, .none)
    }

    // MARK: - the blanket AAC 320 switch

    /// §7.7's blanket switch, named on the line: every playable source —
    /// FLAC, WAV, AIFF, MP3 and ALAC (and AAC-LC itself) — becomes a
    /// `.convertToAAC320` item whose destination is the `.m4a` path, never
    /// a copy, a reduction, or the plain lossless `.convert`.
    func testBlanketAAC320PlansAAC320ConversionsForPlayableFormats() {
        let cases: [(format: AudioFormat, ext: String)] = [
            (.flac, "flac"), (.wav, "wav"), (.aiff, "aiff"),
            (.mp3, "mp3"), (.alac, "m4a"), (.aacLC, "m4a"),
        ]
        for (index, testCase) in cases.enumerated() {
            let source = track(index + 1, path: "Music/Song.\(testCase.ext)",
                               format: testCase.format)
            let plan = SyncPlanner.plan(library: [source],
                                        device: snapshot([]),
                                        convertAllToAAC320: true)
            XCTAssertEqual(plan.items.map(\.action), [.convertToAAC320],
                           testCase.format.name)
            XCTAssertEqual(plan.items.first?.path, "Music/Song.m4a",
                           testCase.format.name)
            XCTAssertEqual(plan.items.first?.isBlanketAAC320, true,
                           testCase.format.name)
            XCTAssertTrue(plan.refusals.isEmpty, testCase.format.name)
        }
    }

    func testBlanketAAC320ReplacesAHeldTrackWhoseDeliveredFormatIsNotProven() {
        let source = track(1, path: "Music/a.flac", format: .flac)
        let held = DeviceEntry(sourceHash: hash(1), path: "Music/a.flac",
                               bytes: 1_000, format: .flac)
        let plan = SyncPlanner.plan(
            library: [source], device: snapshot([held]),
            transformedBytes: [hash(1): 500], convertAllToAAC320: true)

        XCTAssertEqual(plan.items.map(\.action), [.remove, .convertToAAC320])
        XCTAssertEqual(plan.items.map(\.path), ["Music/a.flac", "Music/a.m4a"])
        XCTAssertEqual(plan.freedBytes, 1_000)
        XCTAssertEqual(plan.requiredBytes, 500)
    }

    func testBlanketAAC320SkipsOnlyAHeldTrackWithProvenAAC320Delivery() {
        let source = track(1, path: "Music/a.flac", format: .flac)
        let held = DeviceEntry(sourceHash: hash(1), path: "Music/a.m4a",
                               bytes: 500, format: .aacLC,
                               bitrateKilobits: 320)
        let plan = SyncPlanner.plan(library: [source], device: snapshot([held]),
                                    convertAllToAAC320: true)
        XCTAssertTrue(plan.isEmpty)
    }

    func testBlanketAAC320DoesNotAssumeAnUnknownBitrateIsAlready320() {
        let source = track(1, path: "Music/a.flac", format: .flac)
        let held = DeviceEntry(sourceHash: hash(1), path: "Music/a.m4a",
                               bytes: 500, format: .aacLC)
        let plan = SyncPlanner.plan(library: [source], device: snapshot([held]),
                                    convertAllToAAC320: true)
        XCTAssertEqual(plan.items.map(\.action), [.remove, .convertToAAC320])
        XCTAssertEqual(plan.items.map(\.path), ["Music/a.m4a", "Music/a.m4a"])
    }

    /// Without the switch the same files plan exactly as before: a playable
    /// file is a copy, a 24-bit one a reduction, a refused container a
    /// plain `.convert` that keeps the plan's path.
    func testWithoutBlanketAAC320PlayableFilesAreNotRewrittenToM4A() {
        let playable = track(1, path: "Music/a.flac", format: .flac)
        let deep = track(2, path: "Music/b.flac", format: .flac, depth: 24)
        let refused = track(3, path: "Music/c.opus", format: .opus)
        let plan = SyncPlanner.plan(library: [playable, deep, refused],
                                    device: snapshot([]))
        XCTAssertEqual(plan.items.map(\.action),
                       [.copy, .reduce(rate: nil, depth: 16), .convert])
        XCTAssertEqual(plan.items.map(\.path),
                       ["Music/a.flac", "Music/b.flac", "Music/c.opus"])
    }

    /// Two blanket files sharing one stem rewrite to one `.m4a` destination:
    /// the first is admitted and the second is refused by name, so the
    /// collision is a named refusal the footer can show — never a silent
    /// overwrite of the first file's bytes.
    func testBlanketAAC320SameStemCollisionIsRefusedByName() {
        let flac = track(1, path: "Music/Song.flac", format: .flac)
        let mp3 = track(2, path: "Music/Song.mp3", format: .mp3)
        let plan = SyncPlanner.plan(library: [flac, mp3],
                                    device: snapshot([]),
                                    convertAllToAAC320: true)
        XCTAssertEqual(plan.items.map(\.action), [.convertToAAC320])
        XCTAssertEqual(plan.refusals,
                       [.transferOntoHeldPath(heldPath: "Music/Song.m4a",
                                              path: "Music/Song.m4a")])
        XCTAssertEqual(plan.refusals.first?.summary,
                       "Music/Song.m4a would overwrite Music/Song.m4a")
        XCTAssertEqual(plan.pendingCount, 1)
    }

    /// §11.3's six formats, and the six it refuses.
    func testFormatDecidesWhetherThereIsADecoder() {
        for format in [AudioFormat.flac, .alac, .wav, .aiff, .mp3, .aacLC] {
            XCTAssertTrue(format.deviceDecodable, format.name)
        }
        for format in [AudioFormat.vorbis, .opus, .heAAC, .wma, .ape, .dsd, .unknown] {
            XCTAssertFalse(format.deviceDecodable, format.name)
        }
        XCTAssertEqual(track(1, path: "Music/a.opus", format: .opus).transformation,
                       .convert)
    }

    /// §11.5: "Everything above 48 kHz is converted to 48 kHz by the companion."
    func testRateAboveFortyEightIsReducedAndNothingElse() {
        let t = track(1, path: "Music/a.flac", format: .flac, rate: 96_000, depth: 16)
        XCTAssertEqual(t.transformation, .reduce(rate: 48_000, depth: nil))
    }

    /// §11.5: exactly 32, 44.1 and 48 kHz play natively. A 24-bit 32 kHz file
    /// still reduces to 16-bit without resampling. Every other rate — below
    /// 32 kHz, above 48 kHz, or an unsupported rate between the three such as
    /// 33, 37.8 or 40 kHz — is normalised up to 48 kHz, which preserves the
    /// source's full bandwidth instead of sending a rate the device cannot play.
    func testThirtyTwoIsNativeWhileOtherRatesNormaliseToFortyEight() {
        let native = track(1, path: "Music/a.flac", format: .flac, rate: 32_000, depth: 16)
        XCTAssertEqual(native.transformation, .none)
        let deep = track(1, path: "Music/a.flac", format: .flac, rate: 32_000, depth: 24)
        XCTAssertEqual(deep.transformation, .reduce(rate: nil, depth: 16))
        let low = track(1, path: "Music/a.flac", format: .flac, rate: 22_050, depth: 16)
        XCTAssertEqual(low.transformation, .reduce(rate: 48_000, depth: nil))
        let lower = track(1, path: "Music/a.flac", format: .flac, rate: 16_000, depth: 16)
        XCTAssertEqual(lower.transformation, .reduce(rate: 48_000, depth: nil))
        for rate in [UInt32(33_000), 37_800, 40_000] {
            let unsupported = track(1, path: "Music/a.flac", format: .flac,
                                    rate: rate, depth: 16)
            XCTAssertEqual(unsupported.transformation,
                           .reduce(rate: 48_000, depth: nil), "\(rate)")
        }
    }

    /// §11.6: "A 24-bit file is converted to 16-bit at sync."
    func testDepthAboveSixteenIsReduced() {
        let t = track(1, path: "Music/a.flac", format: .flac, rate: 44_100, depth: 24)
        XCTAssertEqual(t.transformation, .reduce(rate: nil, depth: 16))
    }

    func testDepthAndRateTogether() {
        let t = track(1, path: "Music/a.flac", format: .flac, rate: 192_000, depth: 24)
        XCTAssertEqual(t.transformation, .reduce(rate: 48_000, depth: 16))
    }

    func testReductionWithoutAKnownSizeIsNotGuessed() {
        let library = [track(1, path: "Music/a.flac", bytes: 90_000_000,
                             rate: 192_000, depth: 24)]
        let plan = SyncPlanner.plan(library: library, device: snapshot([]))

        XCTAssertEqual(plan.items.count, 1)
        XCTAssertEqual(plan.items[0].action, .reduce(rate: 48_000, depth: 16))
        XCTAssertNil(plan.items[0].bytes)
        XCTAssertEqual(plan.unknownSizes, 1)
        XCTAssertEqual(plan.fit, .unknown(spareBytes: 1_000_000, unknownSizes: 1))
    }

    /// A known overflow is a fact even when another line's size is unknown: the
    /// bytes the plan can count already exceed the volume, so the excess it can
    /// prove is the answer, and `.unknown` is not. The order is load-bearing —
    /// `SyncExecutor` refuses only `.exceeds`, so `.unknown` here would let it
    /// start a plan whose known part does not fit and discover the shortfall
    /// halfway through, which is the one thing §7.7 says a sync never does.
    func testAKnownOverflowIsAnExcessEvenWithAnUnknownSize() {
        let library = [track(1, path: "Music/a.flac", bytes: 200),
                       track(2, path: "Music/b.flac", bytes: 90_000_000,
                             rate: 192_000, depth: 24)]
        let plan = SyncPlanner.plan(library: library,
                                    device: snapshot([], free: 100))

        XCTAssertEqual(plan.requiredBytes, 200)
        XCTAssertEqual(plan.unknownSizes, 1)
        XCTAssertEqual(plan.fit, .exceeds(bytes: 100))
        XCTAssertFalse(plan.fit.doesFit)
    }

    func testReductionWithAKnownSizeCountsIt() {
        let library = [track(1, path: "Music/a.flac", bytes: 90_000_000,
                             rate: 192_000, depth: 24)]
        let plan = SyncPlanner.plan(library: library, device: snapshot([], free: 50_000),
                                    transformedBytes: [hash(1): 40_000])

        XCTAssertEqual(plan.requiredBytes, 40_000)
        XCTAssertEqual(plan.unknownSizes, 0)
        XCTAssertEqual(plan.fit, .fits(spareBytes: 10_000))
    }

    // MARK: - order

    /// §7.7: "Playable files go first; the queue is then topped up as
    /// conversions finish."
    func testPlayableFilesGoFirst() {
        let library = [
            track(1, path: "Music/opus.opus", format: .opus),
            track(2, path: "Music/deep.flac", rate: 192_000, depth: 24),
            track(3, path: "Music/plain.flac"),
        ]

        let plan = SyncPlanner.plan(library: library, device: snapshot([]))

        XCTAssertEqual(plan.items.map(\.action), [
            .copy,
            .reduce(rate: 48_000, depth: 16),
            .convert,
        ])
        XCTAssertEqual(plan.items.map(\.path), [
            "Music/plain.flac", "Music/deep.flac", "Music/opus.opus",
        ])
    }

    func testOrderInsideAGroupIsTheLibrarysOrder() {
        let library = [track(1, path: "Music/b.flac"),
                       track(2, path: "Music/a.flac")]
        let plan = SyncPlanner.plan(library: library, device: snapshot([]))
        XCTAssertEqual(plan.items.map(\.path), ["Music/b.flac", "Music/a.flac"])
    }

    // MARK: - space

    /// §7.7: "If it does not fit, the app says so before the transfer with a
    /// number — 'this is 14 GB too much'."
    func testTooMuchIsANumberBeforeTheTransfer() {
        let library = [track(1, path: "Music/a.flac", bytes: 200),
                       track(2, path: "Music/b.flac", bytes: 200)]
        let plan = SyncPlanner.plan(library: library,
                                    device: snapshot([], free: 350))

        XCTAssertEqual(plan.fit, .exceeds(bytes: 50))
        XCTAssertFalse(plan.fit.doesFit)
    }

    func testFreedSpaceCountsBeforeTheTransfersDo() {
        let library = [track(1, path: "Music/a.flac", bytes: 300)]
        let device = snapshot([entry(9, path: "Music/gone.flac", bytes: 100)],
                              free: 250)

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.requiredBytes, 300)
        XCTAssertEqual(plan.freedBytes, 100)
        XCTAssertEqual(plan.fit, .fits(spareBytes: 50))
    }

    /// The fit is a subtraction across the whole plan, so it is only true if the
    /// plan's order matches it: `fit` counts `freedBytes`, and a byte is free only
    /// once the removal that gives it back has run. This plan fits on paper and
    /// would have hit a full disk on its first copy under the old order — the
    /// removal now comes first, and it pays for both copies.
    func testARemovalRunsBeforeTheCopyThatSpendsItsSpace() {
        let library = [track(1, path: "Music/new1.flac", bytes: 300),
                       track(2, path: "Music/new2.flac", bytes: 300)]
        let device = snapshot([entry(9, path: "Music/gone.flac", bytes: 500)],
                              free: 100)

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.fit, .fits(spareBytes: 0))
        XCTAssertEqual(plan.items.map(\.action), [
            .remove,
            .copy,
            .copy,
        ])
        XCTAssertEqual(plan.items.map(\.path), [
            "Music/gone.flac", "Music/new1.flac", "Music/new2.flac",
        ])
    }

    /// The same claim as a property rather than an example: walk the plan in the
    /// order it will run, credit every removal with the bytes it gives back, and
    /// check that no transfer ever starts with less room than it needs — and that
    /// the room left at the end is the number `fit` put in front of the person.
    /// This is §7.7's "never discovers it halfway through", as arithmetic.
    func testNoTransferStartsWithLessRoomThanItNeeds() {
        let library = [track(1, path: "Music/a.flac", bytes: 3_000),
                       track(2, path: "Music/b.flac", bytes: 2_000)]
        let removed = [entry(8, path: "Music/old1.flac", bytes: 4_000),
                       entry(9, path: "Music/old2.flac", bytes: 2_500)]
        let plan = SyncPlanner.plan(library: library,
                                    device: snapshot(removed, free: 1_000))

        var room = plan.freeBytes
        for item in plan.items {
            switch item.action {
            case .remove:
                let gave = removed.first { $0.path == item.path }?.bytes ?? 0
                room += gave
            case .rename:
                break
            case .copy, .reduce, .convert, .convertToAAC320:
                guard let bytes = item.bytes else {
                    return XCTFail("\(item.path) has no size in a known-size plan")
                }
                XCTAssertGreaterThanOrEqual(room, bytes,
                    "\(item.path) starts with \(room) bytes free and needs \(bytes)")
                room -= bytes
            }
        }

        XCTAssertEqual(room, 2_500)
        XCTAssertEqual(plan.fit, .fits(spareBytes: 2_500))
    }

    /// Ordering does not launder a plan that does not fit: the number is still the
    /// number, and it is the excess, not the total (§7.7: "14 GB too much").
    func testAPlanThatDoesNotFitStillSaysByHowMuch() {
        let library = [track(1, path: "Music/a.flac", bytes: 500)]
        let device = snapshot([entry(9, path: "Music/gone.flac", bytes: 200)],
                              free: 100)

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.fit, .exceeds(bytes: 200))
        XCTAssertFalse(plan.fit.doesFit)
    }

    /// A rename moves no data, so it pays for nothing and spends nothing: it stays
    /// at the end, with the other lines that do not transfer.
    func testRenamesSitAfterTheRemovalsAndTheTransfers() {
        let library = [track(1, path: "Music/moved.flac"),
                       track(2, path: "Music/new.flac", bytes: 200)]
        let device = snapshot([entry(1, path: "Music/original.flac"),
                               entry(9, path: "Music/gone.flac", bytes: 200)],
                              free: 0)

        let plan = SyncPlanner.plan(library: library, device: device)

        XCTAssertEqual(plan.items.map(\.action), [
            .remove,
            .copy,
            .rename(from: "Music/original.flac"),
        ])
        XCTAssertEqual(plan.fit, .fits(spareBytes: 0))
    }

    // MARK: - idempotence

    /// The plan of a library against a device that already holds its result is
    /// empty. This is what makes a second sync in a row free, and what makes an
    /// interrupted one resume rather than start over (§7.7).
    func testSecondSyncOfTheSameLibraryIsEmpty() {
        let library = [track(1, path: "Music/a.flac", bytes: 1_000),
                       track(2, path: "Music/b.flac", bytes: 2_000,
                             rate: 192_000, depth: 24),
                       track(3, path: "Music/c.opus", format: .opus)]
        let first = SyncPlanner.plan(library: library, device: snapshot([]),
                                     transformedBytes: [hash(2): 1_500,
                                                         hash(3): 900])
        XCTAssertEqual(first.items.count, 3)

        // The device after a completed sync: every source hash present, at the
        // path the plan named.
        let after = snapshot(first.items.map {
            DeviceEntry(sourceHash: $0.sourceHash, path: $0.path,
                        bytes: $0.bytes ?? 0)
        })

        let second = SyncPlanner.plan(library: library, device: after,
                                      transformedBytes: [hash(2): 1_500,
                                                          hash(3): 900])
        XCTAssertTrue(second.isEmpty)
        XCTAssertEqual(second.pendingCount, 0)
    }

    func testAdditiveModePreservesUnlistedDeviceEntriesAndProtectsTheirPaths() {
        let existing = entry(1, path: "Music/Existing.flac", bytes: 4_000)
        let dupA = entry(2, path: "Music/DupA.flac", bytes: 1_000)
        let dupB = entry(2, path: "Music/DupB.flac", bytes: 1_000)

        // Empty staging against existing tracks schedules 0 removals.
        let emptySessionPlan = SyncPlanner.plan(
            library: [],
            device: snapshot([existing], free: 10_000),
            removeUnlistedDeviceEntries: false)
        XCTAssertTrue(emptySessionPlan.items.isEmpty)
        XCTAssertEqual(emptySessionPlan.pendingCount, 0)
        XCTAssertEqual(emptySessionPlan.freedBytes, 0)

        // New track at a distinct path copies cleanly without removing `existing`;
        // colliding case-insensitively onto `existing` is refused rather than overwritten.
        let added = track(3, path: "Music/Added.flac", bytes: 1_500)
        let colliding = track(4, path: "Music/existing.flac", bytes: 900)
        let partialSessionPlan = SyncPlanner.plan(
            library: [added, colliding],
            device: snapshot([existing, dupA, dupB], free: 10_000),
            removeUnlistedDeviceEntries: false)

        XCTAssertEqual(partialSessionPlan.items.map(\.action), [.remove, .copy])
        XCTAssertEqual(partialSessionPlan.items[0].path, "Music/DupB.flac")
        XCTAssertEqual(partialSessionPlan.items[1].path, "Music/Added.flac")
        XCTAssertEqual(partialSessionPlan.refusals, [
            .transferOntoHeldPath(heldPath: "Music/Existing.flac",
                                  path: "Music/existing.flac"),
        ])
    }

    // MARK: - the hash

    func testContentHashRefusesAnythingThatIsNotSixtyFourLowercaseHex() {
        XCTAssertNotNil(ContentHash(String(repeating: "a", count: 64)))
        XCTAssertNotNil(ContentHash(String(repeating: "0", count: 64)))
        XCTAssertNil(ContentHash(String(repeating: "a", count: 63)))
        XCTAssertNil(ContentHash(String(repeating: "a", count: 65)))
        XCTAssertNil(ContentHash(String(repeating: "A", count: 64)))
        XCTAssertNil(ContentHash(String(repeating: "g", count: 64)))
    }
}
