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

    /// §11.3's six formats, and the six it refuses.
    func testFormatDecidesWhetherThereIsADecoder() {
        for format in [AudioFormat.flac, .alac, .wav, .aiff, .mp3, .aacLC] {
            XCTAssertTrue(format.deviceDecodable, format.name)
        }
        for format in [AudioFormat.vorbis, .opus, .heAAC, .wma, .ape, .dsd, .unknown] {
            XCTAssertFalse(format.deviceDecodable, format.name)
        }
        XCTAssertEqual(track(1, path: "Music/a.opus", format: .opus).transformation,
                       .convert(to: .alac))
    }

    /// §11.5: "Everything above 48 kHz is converted to 48 kHz by the companion."
    func testRateAboveFortyEightIsReducedAndNothingElse() {
        let t = track(1, path: "Music/a.flac", format: .flac, rate: 96_000, depth: 16)
        XCTAssertEqual(t.transformation, .reduce(rate: 48_000, depth: nil))
    }

    /// 32 kHz plays, on the codec's 8 MHz master clock (§11.5).
    func testThirtyTwoPlaysAsItIs() {
        let t = track(1, path: "Music/a.flac", format: .flac, rate: 32_000, depth: 16)
        XCTAssertEqual(t.transformation, .none)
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
            .convert(to: .alac),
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
            case .copy, .reduce, .convert:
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
