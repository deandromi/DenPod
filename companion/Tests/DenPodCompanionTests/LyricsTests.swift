// DenPod companion — lyrics supply, against the firmware parser's caps.
//
// The device side of this contract is `den_library_bridge_parse_lrc`: 96
// lines, 95 usable bytes a line, the first 8192 bytes of the file. Every case
// below is one of those numbers or one sentence of §7.7/§4.4: the companion
// normalises to what the device can show and names what it gave up, the plan
// carries the `.lrc` beside its track and fits its bytes, and the executor
// leaves exactly the sidecar the plan named on the volume. A second plan
// after a real run is empty, which is the idempotence §7.7's incremental
// sync promises.

import XCTest
@testable import DenPodCompanion

final class LyricsTests: XCTestCase {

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
        let preparation = DenPodLyrics.prepare(text: text)
        return preparation.supply!
    }

    private func lines(of preparation: LyricsPreparation) -> [String] {
        String(decoding: preparation.normalizedData!, as: UTF8.self)
            .split(separator: "\n", omittingEmptySubsequences: true)
            .map(String.init)
    }

    // MARK: - the device path

    func testDevicePathReplacesTheExtension() {
        XCTAssertEqual(DenPodLyrics.devicePath(forTrackPath: "Music/a.flac"),
                       "Music/a.lrc")
        XCTAssertEqual(DenPodLyrics.devicePath(forTrackPath: "Music/a.b.mp3"),
                       "Music/a.b.lrc")
    }

    func testDevicePathAppendsWhenTheFileNameHasNoExtension() {
        XCTAssertEqual(DenPodLyrics.devicePath(forTrackPath: "Music/song"),
                       "Music/song.lrc")
        // A dot in a folder is not the file's extension — the firmware looks
        // for the last dot after the last slash, and so does this.
        XCTAssertEqual(DenPodLyrics.devicePath(forTrackPath: "My.Music/song"),
                       "My.Music/song.lrc")
    }

    // MARK: - normalising to the firmware's parse

    func testTimedLinesAreSortedAndSerialisedInMilliseconds() {
        let preparation = DenPodLyrics.prepare(text: """
            [00:05.00]second
            [00:01.50]first
            """)

        XCTAssertEqual(preparation.warnings, [])
        XCTAssertEqual(lines(of: preparation),
                       ["[00:01.500]first", "[00:05.000]second"])
    }

    func testFractionDigitsMeanWhatTheFirmwareMeans() {
        // `lb_parse_lrc_tag`: one digit is tenths, two hundredths, three
        // milliseconds — and a fourth digit makes the fraction zero, a quirk
        // the normalised file must not inherit by re-emitting four digits.
        let preparation = DenPodLyrics.prepare(text: """
            [00:01.5]a
            [00:02.50]b
            [00:03.500]c
            [00:04.5000]d
            """)

        XCTAssertEqual(lines(of: preparation), [
            "[00:01.500]a", "[00:02.500]b", "[00:03.500]c", "[00:04.000]d",
        ])
    }

    func testSeveralTagsShareOneTextAndAFifthTagBecomesText() {
        // The firmware reads at most four tags a line; what follows is text,
        // brackets and all. Mirrored, so the prediction is the device's show.
        let preparation = DenPodLyrics.prepare(text: """
            [00:01.00][00:05.00]hey
            [00:02.00][00:03.00][00:04.00][00:06.00][00:09.00]again
            """)

        // The assertions that matter, stated plainly:
        let produced = lines(of: preparation)
        XCTAssertEqual(Set(produced), [
            "[00:01.000]hey", "[00:05.000]hey",
            "[00:02.000][00:09.00]again", "[00:03.000][00:09.00]again",
            "[00:04.000][00:09.00]again", "[00:06.000][00:09.00]again",
        ])
        XCTAssertEqual(produced.count, 6)
    }

    func testMetadataAndUntimedLinesAreNotLyrics() {
        let preparation = DenPodLyrics.prepare(text: """
            [ti:A Title]
            [ar:An Artist]
            just some words with no stamp
            [00:01.00]sung
            [00:02.00]   
            """)

        XCTAssertEqual(lines(of: preparation), ["[00:01.000]sung"])
    }

    func testPlainTextHasNoTimedLinesToSupply() {
        let preparation = DenPodLyrics.prepare(text: "la la la\nla la la")

        XCTAssertNil(preparation.normalizedData)
        XCTAssertNil(preparation.supply)
        XCTAssertEqual(preparation.warnings, [.noTimedLines])
    }

    func testABomIsStrippedBeforeParsing() {
        var data = Data([0xEF, 0xBB, 0xBF])
        data.append(Data("[00:01.00]sung".utf8))

        let preparation = DenPodLyrics.prepare(data: data)

        XCTAssertEqual(lines(of: preparation), ["[00:01.000]sung"])
    }

    func testNonUTF8BytesAreReadAsLatin1AndSaidSo() {
        var data = Data("[00:01.00]caf".utf8)
        data.append(0xE9)   // é in Latin-1, invalid UTF-8 alone

        let preparation = DenPodLyrics.prepare(data: data)
        let produced = String(decoding: preparation.normalizedData!,
                              as: UTF8.self)

        XCTAssertEqual(produced, "[00:01.000]café\n")
        XCTAssertEqual(preparation.warnings, [.nonUTF8DecodedAsLatin1])
    }

    func testOffsetIsBakedInBecauseTheDeviceIgnoresTheTag() {
        let preparation = DenPodLyrics.prepare(text: """
            [offset:-500]
            [00:01.00]a
            [00:00.25]b
            """)

        // 250ms − 500ms clamps at zero rather than wrapping into a negative
        // stamp the formatter would print as a huge minute count, and the
        // clamp is named: the line did not keep the second it was written at.
        XCTAssertEqual(lines(of: preparation),
                       ["[00:00.000]b", "[00:00.500]a"])
        XCTAssertEqual(preparation.warnings,
                       [.offsetApplied(milliseconds: -500),
                        .timestampsClamped(count: 1)])
    }

    // MARK: - timestamps the device's 32-bit range cannot hold

    func testATimestampAtTheUInt32BoundaryIsKeptExactly() {
        // 71582:47.295 is exactly UInt32.max milliseconds: the largest stamp
        // the device can hold, and it must survive without a clamp.
        let preparation = DenPodLyrics.prepare(text: "[71582:47.295]edge")

        XCTAssertEqual(lines(of: preparation), ["[71582:47.295]edge"])
        XCTAssertEqual(preparation.warnings, [])
    }

    func testATimestampPastTheBoundaryClampsInsteadOfTrapping() {
        // The firmware computes `((mins * 60u) + secs) * 1000u` in wrapping
        // uint32_t, so the device would show `[71583:00]` at the start of the
        // song. The normaliser clamps to the largest stamp instead and says
        // so: a line never moves before the second it was written at.
        for (text, expected) in [
            ("[71582:47.296]over", "[71582:47.295]over"),
            ("[71583:00]past", "[71582:47.295]past"),
            ("[999999:59.999]far", "[71582:47.295]far"),
        ] {
            let preparation = DenPodLyrics.prepare(text: text)

            XCTAssertEqual(lines(of: preparation), [expected])
            XCTAssertEqual(preparation.warnings,
                           [.timestampsClamped(count: 1)])
        }
    }

    func testAHugeOffsetSaturatesInsteadOfTrapping() {
        // `[offset:9223372036854775807]` + a timed line used to trap in the
        // Int64 sum. It saturates now, clamps into the device's range, and
        // both the offset and the clamp are named.
        let positive = DenPodLyrics.prepare(text: """
            [offset:9223372036854775807]
            [00:01.00]a
            """)

        XCTAssertEqual(lines(of: positive), ["[71582:47.295]a"])
        XCTAssertEqual(positive.warnings, [
            .offsetApplied(milliseconds: Int.max),
            .timestampsClamped(count: 1),
        ])

        let negative = DenPodLyrics.prepare(text: """
            [offset:-9223372036854775807]
            [00:01.00]a
            """)

        XCTAssertEqual(lines(of: negative), ["[00:00.000]a"])
        XCTAssertEqual(negative.warnings, [
            .offsetApplied(milliseconds: -Int.max),
            .timestampsClamped(count: 1),
        ])
    }

    func testAnOffsetPastTheBoundaryClamps() {
        // A huge but Int64-representable offset: the sum does not overflow,
        // the device's range does, and the clamp is still named.
        let preparation = DenPodLyrics.prepare(text: """
            [offset:5000000000]
            [00:01.00]a
            """)

        XCTAssertEqual(lines(of: preparation), ["[71582:47.295]a"])
        XCTAssertEqual(preparation.warnings, [
            .offsetApplied(milliseconds: 5_000_000_000),
            .timestampsClamped(count: 1),
        ])
    }

    // MARK: - the caps, each named when it bites

    private func stamped(_ index: Int, _ text: String) -> String {
        String(format: "[%02d:%02d.00]%@", index / 60, index % 60, text)
    }

    func testLinesBeyondTheCapAreDroppedEarliestFirstAndCounted() {
        let count = DenPodLyrics.maxLines + 8
        let text = (0..<count).reversed().map { index in
            stamped(index, "line\(index)")
        }.joined(separator: "\n")

        let preparation = DenPodLyrics.prepare(text: text)
        let produced = lines(of: preparation)
        let last = DenPodLyrics.maxLines - 1
        let lastMinutes = last / 60
        let lastSeconds = last % 60

        XCTAssertEqual(produced.count, DenPodLyrics.maxLines)
        XCTAssertEqual(produced.first, "[00:00.000]line0")
        XCTAssertEqual(produced.last,
                       String(format: "[%02d:%02d.000]line%d",
                              lastMinutes, lastSeconds, last))
        XCTAssertEqual(preparation.warnings,
                       [.linesDroppedBeyondCap(dropped: 8)])
    }

    func testEqualTimestampsKeepTheirOriginalOrderPastTheCap() {
        // More lines than the 96-line cap, all at one timestamp. Swift's
        // sorted(by:) is not stable, so the order among equals is pinned by
        // the original offset: the cap keeps the earliest 96, which among
        // equal stamps means the first 96 in file order — exactly, not
        // whichever order the sort happened to leave them in.
        let count = DenPodLyrics.maxLines + 4
        let text = (0..<count).map { index in
            String(format: "[00:01.00]line%03d", index)
        }.joined(separator: "\n")

        let preparation = DenPodLyrics.prepare(text: text)
        let produced = lines(of: preparation)

        XCTAssertEqual(produced.count, DenPodLyrics.maxLines)
        XCTAssertEqual(produced, (0..<DenPodLyrics.maxLines).map { index in
            String(format: "[00:01.000]line%03d", index)
        })
        XCTAssertEqual(preparation.warnings,
                       [.linesDroppedBeyondCap(dropped: count - DenPodLyrics.maxLines)])
    }

    func testALongLineIsShortenedBetweenCharactersAndCounted() {
        // 60 × é at two UTF-8 bytes each: 95 bytes holds 47 whole characters
        // (94 bytes), never half of the 48th — the device would cut bytes.
        let text = "[00:01.00]" + String(repeating: "é", count: 60)

        let preparation = DenPodLyrics.prepare(text: text)
        let produced = lines(of: preparation)

        XCTAssertEqual(produced, ["[00:01.000]"
                                  + String(repeating: "é", count: 47)])
        XCTAssertLessThanOrEqual(
            produced[0].drop(while: { $0 != "]" }).dropFirst().utf8.count,
            DenPodLyrics.maxTextBytesPerLine)
        XCTAssertEqual(preparation.warnings, [.linesTruncated(count: 1)])
    }

    func testALineBetweenTheOldAndNewCapsIsKeptWhole() {
        // 90 ASCII bytes passed the old 63-byte cap untouched under the new
        // 95-byte cap and warns about nothing.
        let text = "[00:01.00]" + String(repeating: "a", count: 90)

        let preparation = DenPodLyrics.prepare(text: text)
        let produced = lines(of: preparation)

        XCTAssertEqual(produced, ["[00:01.000]"
                                  + String(repeating: "a", count: 90)])
        XCTAssertEqual(preparation.warnings, [])
    }

    func testTheScratchLimitDropsWholeLinesFromTheTail() {
        // 96 lines of ~105 bytes serialised is past the 8192-byte scratch the
        // device reads; the tail is dropped whole, never cut mid-line, and
        // the count of the lost lines is the warning.
        let filler = String(repeating: "x", count: 90)
        let text = (1...DenPodLyrics.maxLines).map { index in
            stamped(index, "\(index)\(filler)")
        }.joined(separator: "\n")

        let preparation = DenPodLyrics.prepare(text: text)
        let produced = lines(of: preparation)
        let bytes = preparation.normalizedData!

        XCTAssertLessThanOrEqual(bytes.count, DenPodLyrics.maxScratchBytes)
        XCTAssertEqual(bytes.last, 0x0A)   // ends on a line boundary
        XCTAssertLessThan(produced.count, DenPodLyrics.maxLines)
        XCTAssertGreaterThan(produced.count, 0)
        XCTAssertEqual(preparation.warnings, [
            .scratchLimitReached(droppedLines:
                DenPodLyrics.maxLines - produced.count),
        ])
        // Every surviving line is complete and inside the line cap.
        for line in produced {
            XCTAssertLessThanOrEqual(line.utf8.count,
                                     DenPodLyrics.maxTextBytesPerLine + 13)
        }
    }

    func testLongSongBeyondOldCapsSuppliesEveryLine() {
        // 80 lines and more than 2 KiB of normalised text: every line is
        // supplied, in order, with no cap warning — the shape of a normal
        // song that the old 32-line / 2 KiB caps cut short.
        let count = 80
        let text = (0..<count).map { index in
            stamped(index, String(format:
                "Verse %02d keeps every word through the whole song", index))
        }.joined(separator: "\n")

        let preparation = DenPodLyrics.prepare(text: text)
        let produced = lines(of: preparation)
        let bytes = preparation.normalizedData!

        XCTAssertGreaterThan(bytes.count, 2048)
        XCTAssertLessThanOrEqual(bytes.count, DenPodLyrics.maxScratchBytes)
        XCTAssertEqual(produced.count, count)
        XCTAssertEqual(produced.first,
                       "[00:00.000]Verse 00 keeps every word through the whole song")
        XCTAssertEqual(produced.last,
                       "[01:19.000]Verse 79 keeps every word through the whole song")
        XCTAssertEqual(preparation.warnings, [])
        XCTAssertEqual(bytes.last, 0x0A)
    }

    func testASupplyNamesItsOwnBytes() {
        let prepared = supply("[00:01.00]sung")

        XCTAssertEqual(prepared.contentHash,
                       ContentHash.of(data: prepared.normalizedData))
        XCTAssertEqual(prepared.bytes,
                       UInt64(prepared.normalizedData.count))
    }

    func testWarningMessagesNameThePathAndTheLoss() {
        let record = LyricsWarningRecord(
            trackHash: hash(1), lyricsPath: "Music/a.lrc",
            warning: .linesDroppedBeyondCap(dropped: 8))

        XCTAssertTrue(record.message.contains("Music/a.lrc"))
        XCTAssertTrue(record.message.contains("8"))
        XCTAssertTrue(record.message.contains("96"))

        let clamped = LyricsWarningRecord(
            trackHash: hash(1), lyricsPath: "Music/b.lrc",
            warning: .timestampsClamped(count: 2))
        XCTAssertTrue(clamped.message.contains("Music/b.lrc"))
        XCTAssertTrue(clamped.message.contains("2"))
    }

    // MARK: - finding the sidecar

    func testSidecarDiscoveryIsCaseInsensitiveOnTheExtension() throws {
        let directory = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-lyrics-\(UUID().uuidString)",
                                    isDirectory: true)
        try FileManager.default.createDirectory(at: directory,
                                                withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }
        try Data("audio".utf8).write(to: directory.appendingPathComponent("Song.flac"))
        try Data("[00:01.00]x".utf8).write(to: directory.appendingPathComponent("Song.LRC"))
        try Data("[00:01.00]other".utf8).write(to: directory.appendingPathComponent("Other.lrc"))

        let found = DenPodLyrics.sidecarURL(
            forAudioURL: directory.appendingPathComponent("Song.flac"))

        XCTAssertEqual(found?.lastPathComponent, "Song.LRC")
        XCTAssertTrue(
            DenPodLyrics.sidecarURL(
                forAudioURL: directory.appendingPathComponent("Missing.flac"))
                == nil)
    }

    // MARK: - embedded lyrics

    private func be32(_ value: UInt32) -> [UInt8] {
        [UInt8((value >> 24) & 0xFF), UInt8((value >> 16) & 0xFF),
         UInt8((value >> 8) & 0xFF), UInt8(value & 0xFF)]
    }

    private func syncsafe(_ value: Int) -> [UInt8] {
        [UInt8((value >> 21) & 0x7F), UInt8((value >> 14) & 0x7F),
         UInt8((value >> 7) & 0x7F), UInt8(value & 0x7F)]
    }

    private func le32(_ value: UInt32) -> [UInt8] {
        [UInt8(value), UInt8(value >> 8), UInt8(value >> 16),
         UInt8(value >> 24)]
    }

    private func atom(_ type: [UInt8], _ payload: [UInt8]) -> [UInt8] {
        be32(UInt32(8 + payload.count)) + type + payload
    }

    func testEmbeddedID3USLTIsRead() {
        // ID3v2.3: UTF-8 text encoding (3), language "eng", empty descriptor.
        var body: [UInt8] = [3] + Array("eng".utf8) + [0]
        body += Array("[00:01.00]embedded".utf8)
        // v2.3 frame sizes are plain big-endian…
        let frame: [UInt8] = Array("USLT".utf8) + be32(UInt32(body.count))
            + [0, 0] + body
        // …while the v2.3 tag-header size is syncsafe (ID3v2.3.0 §3.1), the
        // same layout the firmware's reader and test_rg.c use.
        let data: [UInt8] = Array("ID3".utf8) + [3, 0, 0]
            + syncsafe(frame.count) + frame

        let text = DenPodLyrics.embeddedLyrics(in: Data(data))

        XCTAssertEqual(text, "[00:01.00]embedded")
        let preparation = DenPodLyrics.prepare(text: text!)
        XCTAssertEqual(lines(of: preparation), ["[00:01.000]embedded"])
    }

    func testEmbeddedID3v24TagSizeIsSyncsafe() {
        // v2.4 keeps the syncsafe tag size (and frame size) the v2.3 fix
        // must not have changed.
        var body: [UInt8] = [3] + Array("eng".utf8) + [0]
        body += Array("[00:01.00]v24".utf8)
        let frame: [UInt8] = Array("USLT".utf8) + syncsafe(body.count)
            + [0, 0] + body
        let data: [UInt8] = Array("ID3".utf8) + [4, 0, 0]
            + syncsafe(frame.count) + frame

        XCTAssertEqual(DenPodLyrics.embeddedLyrics(in: Data(data)),
                       "[00:01.00]v24")
    }

    func testID3v23FramesPast128BytesAreFound() {
        // A compliant v2.3 tag over 127 bytes: the tag-header size is
        // syncsafe (so 193 encodes as 00 00 01 41) and the frame sizes stay
        // plain big-endian. The 150-byte TIT2 before the USLT puts the
        // lyrics frame past the first syncsafe byte, which is where a wrong
        // header reading used to cut `end` short or push it past the tag.
        let title = Array(repeating: UInt8(0x54), count: 150)
        let tit2: [UInt8] = Array("TIT2".utf8) + be32(UInt32(title.count))
            + [0, 0] + title
        var body: [UInt8] = [3] + Array("eng".utf8) + [0]
        body += Array("[00:01.00]embedded".utf8)
        let uslt: [UInt8] = Array("USLT".utf8) + be32(UInt32(body.count))
            + [0, 0] + body
        let frames = tit2 + uslt
        let data: [UInt8] = Array("ID3".utf8) + [3, 0, 0]
            + syncsafe(frames.count) + frames

        XCTAssertEqual(DenPodLyrics.embeddedLyrics(in: Data(data)),
                       "[00:01.00]embedded")
    }

    func testID3v23TagBoundaryRejectsATrailingFakeUSLT() {
        // Bytes past the declared tag end that merely look like a USLT frame
        // belong to the audio, not the tag, and must not be walked — the
        // same boundary tests/host/audio/test_rg.c enforces for the
        // firmware's TXXX walk. Reading the v2.3 header size as plain
        // big-endian overestimates it (BE32 of syncsafe bytes is never
        // smaller) and used to extend the walk into the trailing fake.
        let title = Array(repeating: UInt8(0x54), count: 150)
        let tit2: [UInt8] = Array("TIT2".utf8) + be32(UInt32(title.count))
            + [0, 0] + title

        var realBody: [UInt8] = [3] + Array("eng".utf8) + [0]
        realBody += Array("[00:01.00]real".utf8)
        let realUSLT: [UInt8] = Array("USLT".utf8) + be32(UInt32(realBody.count))
            + [0, 0] + realBody

        var fakeBody: [UInt8] = [3] + Array("eng".utf8) + [0]
        fakeBody += Array("[00:09.00]fake".utf8)
        let fakeUSLT: [UInt8] = Array("USLT".utf8) + be32(UInt32(fakeBody.count))
            + [0, 0] + fakeBody

        // A real USLT inside the declared tag wins; the trailing fake is
        // never reached.
        let realFrames = tit2 + realUSLT
        var withReal: [UInt8] = Array("ID3".utf8) + [3, 0, 0]
            + syncsafe(realFrames.count) + realFrames
        withReal += fakeUSLT
        XCTAssertEqual(DenPodLyrics.embeddedLyrics(in: Data(withReal)),
                       "[00:01.00]real")

        // With no USLT inside the declared tag, the trailing fake is not
        // lyrics either: the walk stops at the declared boundary.
        var withoutReal: [UInt8] = Array("ID3".utf8) + [3, 0, 0]
            + syncsafe(tit2.count) + tit2
        withoutReal += fakeUSLT
        XCTAssertNil(DenPodLyrics.embeddedLyrics(in: Data(withoutReal)))
    }

    func testEmbeddedFLACVorbisLyricsAreRead() {
        var comment: [UInt8] = le32(0)          // vendor string, empty
        let entry = Array("LYRICS=[00:02.00]flac side".utf8)
        comment += le32(1)                       // one entry
        comment += le32(UInt32(entry.count)) + entry
        var data: [UInt8] = Array("fLaC".utf8)
        data += [0x84]                           // last block, type 4
        data += [UInt8((comment.count >> 16) & 0xFF),
                 UInt8((comment.count >> 8) & 0xFF),
                 UInt8(comment.count & 0xFF)]
        data += comment

        XCTAssertEqual(DenPodLyrics.embeddedLyrics(in: Data(data)),
                       "[00:02.00]flac side")
    }

    func testEmbeddedMP4LyricsAtomIsRead() {
        let text = Array("[00:03.00]mp4 side".utf8)
        let dataAtom = atom(Array("data".utf8),
                            be32(1) + be32(0) + text)
        let lyrAtom = atom([0xA9, 0x6C, 0x79, 0x72], dataAtom)
        let ilst = atom(Array("ilst".utf8), lyrAtom)
        let meta = atom(Array("meta".utf8), [0, 0, 0, 0] + ilst)
        let udta = atom(Array("udta".utf8), meta)
        let moov = atom(Array("moov".utf8), udta)
        var data: [UInt8] = atom(Array("ftyp".utf8),
                                 Array("M4A ".utf8) + be32(0))
        data += moov

        XCTAssertEqual(DenPodLyrics.embeddedLyrics(in: Data(data)),
                       "[00:03.00]mp4 side")
    }

    func testMalformedEmbeddedTagsAnswerNilNotACrash() {
        XCTAssertNil(DenPodLyrics.embeddedLyrics(in: Data()))
        XCTAssertNil(DenPodLyrics.embeddedLyrics(in: Data([0x49, 0x44, 0x33])))
        XCTAssertNil(DenPodLyrics.embeddedLyrics(
            in: Data([0x66, 0x4C, 0x61, 0x43, 0x84, 0xFF])))
        XCTAssertNil(DenPodLyrics.embeddedLyrics(in: Data("not audio at all".utf8)))
        // A USLT frame whose declared size runs past the tag.
        var data: [UInt8] = Array("ID3".utf8) + [3, 0, 0] + syncsafe(20)
        data += Array("USLT".utf8) + be32(999) + [0, 0, 3]
        XCTAssertNil(DenPodLyrics.embeddedLyrics(in: Data(data)))
    }

    // MARK: - the plan

    private func snapshot(_ entries: [DeviceEntry] = [],
                          lyrics: [LyricsDeviceEntry] = [],
                          free: UInt64 = 1_000_000) -> DeviceSnapshot
    {
        DeviceSnapshot(entries: entries, freeBytes: free,
                       lyricsEntries: lyrics)
    }

    func testNewTrackWithLyricsIsCopiedWithItsSidecarAndFitted() {
        let lyrics = supply("[00:01.00]sung")
        let plan = SyncPlanner.plan(
            library: [track(1, path: "Music/a.flac", bytes: 4_000)],
            device: snapshot(),
            lyricsByTrack: [hash(1): lyrics])

        XCTAssertEqual(plan.items.map(\.path),
                       ["Music/a.flac", "Music/a.lrc"])
        XCTAssertEqual(plan.items[1].action, .copy)
        XCTAssertEqual(plan.items[1].sourceHash, lyrics.contentHash)
        XCTAssertEqual(plan.items[1].bytes, lyrics.bytes)
        XCTAssertEqual(plan.requiredBytes, 4_000 + lyrics.bytes)
        XCTAssertEqual(plan.pendingCount, 2)
    }

    func testLyricsBytesCountTowardTheFit() {
        let lyrics = supply("[00:01.00]sung")
        let plan = SyncPlanner.plan(
            library: [track(1, path: "Music/a.flac", bytes: 4_000)],
            device: snapshot(free: 4_000),
            lyricsByTrack: [hash(1): lyrics])

        XCTAssertEqual(plan.fit, .exceeds(bytes: lyrics.bytes))
    }

    func testTrackAlreadyOnDeviceStillGainsItsMissingLyrics() {
        let lyrics = supply("[00:01.00]sung")
        let device = snapshot([DeviceEntry(sourceHash: hash(1),
                                           path: "Music/a.flac", bytes: 4_000)])
        let plan = SyncPlanner.plan(library: [track(1, path: "Music/a.flac")],
                                     device: device,
                                     lyricsByTrack: [hash(1): lyrics])

        XCTAssertEqual(plan.items.count, 1)
        XCTAssertEqual(plan.items[0].path, "Music/a.lrc")
        XCTAssertEqual(plan.items[0].action, .copy)
    }

    func testLyricsTheDeviceAlreadyHoldsNeedNoLine() {
        let lyrics = supply("[00:01.00]sung")
        let device = snapshot(
            [DeviceEntry(sourceHash: hash(1), path: "Music/a.flac", bytes: 1)],
            lyrics: [LyricsDeviceEntry(sourceHash: lyrics.contentHash,
                                       path: "Music/a.lrc",
                                       bytes: lyrics.bytes)])
        let plan = SyncPlanner.plan(library: [track(1, path: "Music/a.flac")],
                                     device: device,
                                     lyricsByTrack: [hash(1): lyrics])

        XCTAssertTrue(plan.isEmpty)
    }

    func testStaleLyricsOnTheDeviceAreReplacedByName() {
        let lyrics = supply("[00:01.00]sung")
        let device = snapshot(
            [DeviceEntry(sourceHash: hash(1), path: "Music/a.flac", bytes: 1)],
            lyrics: [LyricsDeviceEntry(sourceHash: hash(99),
                                       path: "Music/a.lrc", bytes: 12)])
        let plan = SyncPlanner.plan(library: [track(1, path: "Music/a.flac")],
                                     device: device,
                                     lyricsByTrack: [hash(1): lyrics])

        XCTAssertEqual(plan.items.count, 1)
        XCTAssertEqual(plan.items[0].path, "Music/a.lrc")
        XCTAssertEqual(plan.items[0].sourceHash, lyrics.contentHash)
    }

    func testARenamingTracksLyricsMoveWithItNotCopied() {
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
        XCTAssertEqual(plan.items[0].action, .rename(from: "Music/old.flac"))
        XCTAssertEqual(plan.requiredBytes, 0)
    }

    func testTwoTracksOneStemShareOneSidecarByRefusal() {
        // `song.flac` and `song.mp3` derive the same `song.lrc`; the volume
        // holds one file there, so the later line is refused by name while
        // the earlier keeps the path — never a silent overwrite.
        let first = supply("[00:01.00]first")
        let second = supply("[00:02.00]second")
        let plan = SyncPlanner.plan(
            library: [track(1, path: "Music/song.flac"),
                      track(2, path: "Music/song.mp3")],
            device: snapshot(),
            lyricsByTrack: [hash(1): first, hash(2): second])

        XCTAssertEqual(plan.items.filter { $0.path == "Music/song.lrc" }.count, 1)
        XCTAssertEqual(plan.items.first { $0.path == "Music/song.lrc" }?.sourceHash,
                       first.contentHash)
        XCTAssertEqual(plan.refusals, [
            .transferOntoHeldPath(heldPath: "Music/song.lrc",
                                  path: "Music/song.lrc"),
        ])
    }

    func testUnwantedLyricsAreRemovedInMirrorModeOnly() {
        let kept = supply("[00:01.00]sung")
        let device = snapshot(
            [DeviceEntry(sourceHash: hash(1), path: "Music/a.flac", bytes: 1)],
            lyrics: [
                LyricsDeviceEntry(sourceHash: kept.contentHash,
                                  path: "Music/a.lrc", bytes: kept.bytes),
                LyricsDeviceEntry(sourceHash: hash(77),
                                  path: "Music/gone.lrc", bytes: 50),
            ])

        let mirror = SyncPlanner.plan(
            library: [track(1, path: "Music/a.flac")], device: device,
            lyricsByTrack: [hash(1): kept])
        XCTAssertEqual(mirror.items.map(\.path), ["Music/gone.lrc"])
        XCTAssertEqual(mirror.items[0].action, .remove)
        XCTAssertEqual(mirror.freedBytes, 50)

        let additive = SyncPlanner.plan(
            library: [track(1, path: "Music/a.flac")], device: device,
            removeUnlistedDeviceEntries: false,
            lyricsByTrack: [hash(1): kept])
        XCTAssertTrue(additive.isEmpty)
    }

    func testPlanCarriesTheNormalisationWarnings() {
        let text = (0..<(DenPodLyrics.maxLines + 8)).map { index in
            stamped(index, "x")
        }.joined(separator: "\n")
        let prepared = DenPodLyrics.prepare(text: text)
        let plan = SyncPlanner.plan(
            library: [track(1, path: "Music/a.flac")], device: snapshot(),
            lyricsByTrack: [hash(1): prepared.supply!])

        XCTAssertEqual(plan.lyricsWarnings, [
            LyricsWarningRecord(trackHash: hash(1),
                                lyricsPath: "Music/a.lrc",
                                warning: .linesDroppedBeyondCap(dropped: 8)),
        ])
    }

    func testNoLyricsSupplyLeavesThePlanUnchanged() {
        let plan = SyncPlanner.plan(library: [track(1, path: "Music/a.flac")],
                                     device: snapshot())
        XCTAssertEqual(plan.items.count, 1)
        XCTAssertTrue(plan.lyricsWarnings.isEmpty)
    }

    // MARK: - the executor, on a real volume

    func testSyncWritesTheSidecarBesideItsTrackAndReplansEmpty() throws {
        let sandbox = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-lyrics-exec-\(UUID().uuidString)",
                                    isDirectory: true)
        let volume = sandbox.appendingPathComponent("music", isDirectory: true)
        let library = sandbox.appendingPathComponent("library", isDirectory: true)
        try FileManager.default.createDirectory(at: volume, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: library, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: sandbox) }

        // The Mac side: an audio file and the prepared lyrics file.
        let audioData = Data(repeating: 0xAB, count: 4_096)
        let audioFile = library.appendingPathComponent("a.flac")
        try audioData.write(to: audioFile)
        let audioHash = try ContentHash.of(fileAt: audioFile)
        let lyrics = supply("[00:01.00]sung\n[00:02.00]along")
        let lyricsFile = library.appendingPathComponent("a.lrc")
        try lyrics.normalizedData.write(to: lyricsFile)

        let track = Track(contentHash: audioHash, path: "Music/a.flac",
                          bytes: UInt64(audioData.count), format: .flac,
                          sampleRate: 44_100, bitDepth: 16)
        let plan = SyncPlanner.plan(library: [track], device: snapshot(),
                                     lyricsByTrack: [audioHash: lyrics])
        let uploads = PreparedUploads([
            audioHash: SyncUpload(file: audioFile, hash: audioHash),
            lyrics.contentHash: SyncUpload(file: lyricsFile,
                                           hash: lyrics.contentHash),
        ])
        let report = SyncExecutor(volume: volume, uploads: uploads).execute(plan)

        XCTAssertTrue(report.isComplete, "\(report.failures)")
        // Exactly the two named files, byte for byte.
        XCTAssertEqual(try Data(contentsOf: volume.appendingPathComponent("Music/a.lrc")),
                       lyrics.normalizedData)
        XCTAssertEqual(try Data(contentsOf: volume.appendingPathComponent("Music/a.flac")),
                       audioData)

        // The next plan, from what the run measured, is empty: the sidecar
        // is recognised as the device's own copy, not sent again.
        let next = report.deviceSnapshot(keeping: [], freeBytes: 1_000_000)
        XCTAssertEqual(next.lyricsEntries.map(\.path), ["Music/a.lrc"])
        XCTAssertEqual(next.lyricsEntries.first?.sourceHash, lyrics.contentHash)
        XCTAssertEqual(next.entries.map(\.path), ["Music/a.flac"])
        let second = SyncPlanner.plan(library: [track], device: next,
                                       lyricsByTrack: [audioHash: lyrics])
        XCTAssertTrue(second.isEmpty, "\(second.items)")
    }

    func testSyncRemovesLyricsWhoseTrackLeftTheLibrary() throws {
        let sandbox = FileManager.default.temporaryDirectory
            .appendingPathComponent("denpod-lyrics-rm-\(UUID().uuidString)",
                                    isDirectory: true)
        let volume = sandbox.appendingPathComponent("music", isDirectory: true)
        try FileManager.default.createDirectory(at: volume, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: sandbox) }

        let lyrics = supply("[00:01.00]sung")
        let device = snapshot(
            [DeviceEntry(sourceHash: hash(1), path: "Music/a.flac", bytes: 10)],
            lyrics: [LyricsDeviceEntry(sourceHash: lyrics.contentHash,
                                       path: "Music/a.lrc", bytes: lyrics.bytes)])
        // Mirror mode, empty library: both files were named, both go.
        let plan = SyncPlanner.plan(library: [], device: device)
        let audioURL = volume.appendingPathComponent("Music/a.flac")
        let lyricsURL = volume.appendingPathComponent("Music/a.lrc")
        try FileManager.default.createDirectory(
            at: volume.appendingPathComponent("Music", isDirectory: true),
            withIntermediateDirectories: true)
        try Data(repeating: 1, count: 10).write(to: audioURL)
        // The executor hashes what is on the disk against the item; make the
        // on-disk hashes the ones the snapshot claims.
        let realAudio = try ContentHash.of(fileAt: audioURL)
        let realLyricsPlan = SyncPlanner.plan(
            library: [],
            device: snapshot(
                [DeviceEntry(sourceHash: realAudio, path: "Music/a.flac",
                             bytes: 10)],
                lyrics: [LyricsDeviceEntry(
                    sourceHash: lyrics.contentHash, path: "Music/a.lrc",
                    bytes: lyrics.bytes)]))
        try lyrics.normalizedData.write(to: lyricsURL)

        let report = SyncExecutor(volume: volume,
                                  uploads: PreparedUploads([:]))
            .execute(realLyricsPlan)

        XCTAssertTrue(report.isComplete, "\(report.failures)")
        XCTAssertFalse(FileManager.default.fileExists(atPath: lyricsURL.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: audioURL.path))
        _ = plan
    }
}
