import Foundation
import XCTest
@testable import DenPodCompanion

/// Tests for the Tag & Cover Editor and the Archaeology auto-fixer. Every
/// fixture is a real minimal container built byte-by-byte here, and every
/// audio-integrity assertion re-parses the written file with an independent
/// test-side parser — never with the editor's own code — so the byte-for-byte
/// guarantees are checked against the format, not against the implementation.
final class TagEditorTests: XCTestCase {

    private var tempDir: URL!

    override func setUpWithError() throws {
        tempDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("TagEditorTests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tempDir, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        try? FileManager.default.removeItem(at: tempDir)
    }

    // MARK: - byte builders

    private func be16(_ v: Int) -> [UInt8] { [UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)] }
    private func be24(_ v: Int) -> [UInt8] {
        [UInt8((v >> 16) & 0xFF), UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)]
    }
    private func be32(_ v: Int) -> [UInt8] {
        [UInt8((v >> 24) & 0xFF), UInt8((v >> 16) & 0xFF),
         UInt8((v >> 8) & 0xFF), UInt8(v & 0xFF)]
    }
    private func be64(_ v: UInt64) -> [UInt8] {
        be32(Int((v >> 32) & 0xFFFF_FFFF)) + be32(Int(v & 0xFFFF_FFFF))
    }
    private func le16(_ v: Int) -> [UInt8] { [UInt8(v & 0xFF), UInt8((v >> 8) & 0xFF)] }
    private func le32(_ v: Int) -> [UInt8] {
        [UInt8(v & 0xFF), UInt8((v >> 8) & 0xFF),
         UInt8((v >> 16) & 0xFF), UInt8((v >> 24) & 0xFF)]
    }
    private func syncsafe(_ v: Int) -> [UInt8] {
        [UInt8((v >> 21) & 0x7F), UInt8((v >> 14) & 0x7F),
         UInt8((v >> 7) & 0x7F), UInt8(v & 0x7F)]
    }
    private func ascii(_ s: String) -> [UInt8] { Array(s.utf8) }
    private func fourCC(_ s: String) -> [UInt8] {
        s.unicodeScalars.map { UInt8(truncatingIfNeeded: $0.value) }
    }
    private func cat(_ parts: Data...) -> Data {
        var out = Data()
        for part in parts { out.append(part) }
        return out
    }

    /// Deterministic pseudo-audio bytes.
    private func audioBytes(_ count: Int, seed: Int = 11) -> Data {
        Data((0..<count).map { UInt8(truncatingIfNeeded: $0 &* 37 &+ seed) })
    }

    private func jpegBytes(_ seed: Int = 21) -> Data {
        cat(Data([0xFF, 0xD8, 0xFF, 0xE0]), audioBytes(60, seed: seed), Data([0xFF, 0xD9]))
    }

    private func pngBytes(_ seed: Int = 22) -> Data {
        cat(Data([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A]),
            audioBytes(48, seed: seed))
    }

    private func write(_ data: Data, _ name: String) throws -> URL {
        let url = tempDir.appendingPathComponent(name)
        try data.write(to: url)
        return url
    }

    private func hash(_ value: Int) -> ContentHash {
        ContentHash(String(format: "%064x", value))!
    }

    // MARK: - FLAC fixture

    private func flacBlock(type: UInt8, payload: Data, isLast: Bool) -> Data {
        var block = Data([type | (isLast ? 0x80 : 0x00)])
        block.append(contentsOf: be24(payload.count))
        block.append(payload)
        return block
    }

    private func flacPicture(mime: String, image: Data) -> Data {
        var payload = Data()
        payload.append(contentsOf: be32(3))                    // front cover
        let mimeBytes = Array(mime.utf8)
        payload.append(contentsOf: be32(mimeBytes.count))
        payload.append(contentsOf: mimeBytes)
        payload.append(contentsOf: be32(0))                    // description
        payload.append(contentsOf: be32(0))                    // width
        payload.append(contentsOf: be32(0))                    // height
        payload.append(contentsOf: be32(0))                    // depth
        payload.append(contentsOf: be32(0))                    // colours
        payload.append(contentsOf: be32(image.count))
        payload.append(image)
        return payload
    }

    private func makeFLAC(comments: [(String, String)]? = nil,
                          cover: Data? = nil, coverMime: String = "image/jpeg",
                          audio: Data? = nil) -> Data {
        let comments = comments ?? [("TITLE", "Old Title"), ("ARTIST", "Old Artist"),
                                    ("ALBUM", "Old Album"), ("TRACKNUMBER", "1/10"),
                                    ("DISCNUMBER", "1/2"), ("DATE", "2020")]
        var data = Data(ascii("fLaC"))
        // STREAMINFO: 34 bytes, semi-valid (4096-block, 44.1 kHz stereo 16-bit).
        var streaminfo = Data()
        streaminfo.append(contentsOf: be16(4096))
        streaminfo.append(contentsOf: be16(4096))
        streaminfo.append(contentsOf: be24(0))
        streaminfo.append(contentsOf: be24(0))
        let packed: UInt64 = (UInt64(44100) << 44) | (UInt64(1) << 41)
            | (UInt64(15) << 36) | UInt64(1000)
        streaminfo.append(contentsOf: be64(packed))
        streaminfo.append(contentsOf: Data(repeating: 0, count: 16))
        data.append(flacBlock(type: 0, payload: streaminfo, isLast: false))
        // VORBIS_COMMENT
        var vorbis = Data()
        let vendor = Array("DenPodTests".utf8)
        vorbis.append(contentsOf: le32(vendor.count))
        vorbis.append(contentsOf: vendor)
        vorbis.append(contentsOf: le32(comments.count))
        for (key, value) in comments {
            let entry = Array("\(key)=\(value)".utf8)
            vorbis.append(contentsOf: le32(entry.count))
            vorbis.append(contentsOf: entry)
        }
        data.append(flacBlock(type: 4, payload: vorbis, isLast: cover == nil))
        if let cover {
            data.append(flacBlock(type: 6, payload: flacPicture(mime: coverMime, image: cover),
                                  isLast: true))
        }
        data.append(audio ?? audioBytes(512, seed: 7))
        return data
    }

    // MARK: - MP3 / ID3 fixture

    private func id3Frame(_ id: String, _ payload: Data) -> Data {
        var frame = Data(fourCC(id))
        frame.append(contentsOf: syncsafe(payload.count))
        frame.append(contentsOf: [0x00, 0x00])
        frame.append(payload)
        return frame
    }

    private func id3TextFrame(_ id: String, _ text: String) -> Data {
        id3Frame(id, cat(Data([0x03]), Data(text.utf8)))
    }

    private func id3APICFrame(mime: String, image: Data) -> Data {
        id3Frame("APIC", cat(Data([0x03]), Data(mime.utf8), Data([0x00, 0x03, 0x00]), image))
    }

    private func id3v24Tag(frames: [Data]) -> Data {
        var body = Data()
        for frame in frames { body.append(frame) }
        return cat(Data(ascii("ID3") + [0x04, 0x00, 0x00]), Data(syncsafe(body.count)), body)
    }

    private var defaultMP3Frames: [Data] {
        [id3TextFrame("TIT2", "Old Title"), id3TextFrame("TPE1", "Old Artist"),
         id3TextFrame("TALB", "Old Album"), id3TextFrame("TRCK", "1/10"),
         id3TextFrame("TPOS", "1/2"), id3TextFrame("TDRC", "2020")]
    }

    private func mpegAudio() -> Data {
        cat(Data([0xFF, 0xFB, 0x90, 0x00]), audioBytes(508, seed: 3))
    }

    private func makeMP3(frames: [Data]? = nil, audio: Data? = nil,
                         trailingID3v1: Bool = false) -> Data {
        var data = Data()
        if let frames { data.append(id3v24Tag(frames: frames)) }
        data.append(audio ?? mpegAudio())
        if trailingID3v1 {
            data.append(cat(Data(ascii("TAG")), Data(repeating: 0x41, count: 125)))
        }
        return data
    }

    // MARK: - M4A fixture

    private func mp4Atom(_ type: String, _ payload: Data) -> Data {
        cat(Data(be32(8 + payload.count)), Data(fourCC(type)), payload)
    }

    private func mp4TextItem(_ type: String, _ text: String) -> Data {
        let data = cat(Data(be32(1)), Data(be32(0)), Data(text.utf8))
        return mp4Atom(type, mp4Atom("data", data))
    }

    private func mp4TrknItem(number: Int, total: Int) -> Data {
        let tuple = cat(Data([0x00, 0x00]), Data(be16(number)), Data(be16(total)),
                        Data([0x00, 0x00]))
        let data = cat(Data(be32(0)), Data(be32(0)), tuple)
        return mp4Atom("trkn", mp4Atom("data", data))
    }

    private var defaultIlstItems: [Data] {
        [mp4TextItem("©nam", "Old Title"), mp4TextItem("©ART", "Old Artist"),
         mp4TrknItem(number: 1, total: 10)]
    }

    /// A minimal M4A: ftyp, moov (trak/stco + udta/meta/hdlr/ilst), mdat.
    /// `moovFirst` chooses the atom order; the stco entry always points at the
    /// mdat payload's absolute offset.
    private func makeM4A(moovFirst: Bool, ilstItems: [Data]? = nil,
                         audio: Data? = nil) -> Data {
        let audioData = audio ?? audioBytes(300, seed: 5)
        let ftyp = mp4Atom("ftyp", cat(Data(ascii("M4A ")), Data(be32(0)),
                                       Data(ascii("M4A mp42"))))
        let mdat = mp4Atom("mdat", audioData)

        func buildMoov(chunkOffset: Int) -> Data {
            let stco = mp4Atom("stco", cat(Data(be32(0)), Data(be32(1)),
                                           Data(be32(chunkOffset))))
            let trak = mp4Atom("trak", mp4Atom("mdia", mp4Atom("minf",
                         mp4Atom("stbl", stco))))
            var udtaPayload = Data()
            if let ilstItems {
                var hdlr = Data()
                hdlr.append(contentsOf: be32(0))
                hdlr.append(contentsOf: be32(0))
                hdlr.append(contentsOf: fourCC("mdir"))
                hdlr.append(contentsOf: Data(repeating: 0, count: 12))
                hdlr.append(0x00)
                var metaPayload = Data([0x00, 0x00, 0x00, 0x00])
                metaPayload.append(mp4Atom("hdlr", hdlr))
                var ilstPayload = Data()
                for item in ilstItems { ilstPayload.append(item) }
                metaPayload.append(mp4Atom("ilst", ilstPayload))
                udtaPayload.append(mp4Atom("meta", metaPayload))
            }
            let udta = mp4Atom("udta", udtaPayload)
            return mp4Atom("moov", cat(trak, udta))
        }

        let placeholder = buildMoov(chunkOffset: 0)
        let chunkOffset = moovFirst
            ? ftyp.count + placeholder.count + 8
            : ftyp.count + 8
        let moov = buildMoov(chunkOffset: chunkOffset)
        precondition(moov.count == placeholder.count)
        return moovFirst ? cat(ftyp, moov, mdat) : cat(ftyp, mdat, moov)
    }

    // MARK: - WAV / AIFF fixtures

    private func riffChunk(_ id: String, _ payload: Data, bigEndian: Bool = false) -> Data {
        var chunk = Data(ascii(id))
        chunk.append(contentsOf: bigEndian ? be32(payload.count) : le32(payload.count))
        chunk.append(payload)
        if payload.count % 2 == 1 { chunk.append(0x00) }
        return chunk
    }

    private func makeWAV(info: [(String, String)] = [("INAM", "Old Title"),
                                                     ("IART", "Old Artist"), ("ITRK", "1")],
                         id3Tag: Data? = nil, audio: Data? = nil) -> Data {
        var body = Data(ascii("WAVE"))
        var fmt = Data()
        fmt.append(contentsOf: le16(1))          // PCM
        fmt.append(contentsOf: le16(2))          // channels
        fmt.append(contentsOf: le32(44100))
        fmt.append(contentsOf: le32(176400))
        fmt.append(contentsOf: le16(4))
        fmt.append(contentsOf: le16(16))
        body.append(riffChunk("fmt ", fmt))
        var listPayload = Data(ascii("INFO"))
        for (id, value) in info {
            listPayload.append(riffChunk(id, cat(Data(value.utf8), Data([0x00]))))
        }
        body.append(riffChunk("LIST", listPayload))
        if let id3Tag { body.append(riffChunk("id3 ", id3Tag)) }
        body.append(riffChunk("data", audio ?? audioBytes(400, seed: 9)))
        return cat(Data(ascii("RIFF")), Data(le32(body.count)), body)
    }

    private func makeAIFF(id3Tag: Data? = nil, audio: Data? = nil) -> Data {
        var body = Data(ascii("AIFF"))
        var comm = Data()
        comm.append(contentsOf: be16(2))          // channels
        comm.append(contentsOf: be32(100))        // sample frames
        comm.append(contentsOf: be16(16))         // sample size
        comm.append(contentsOf: [0x40, 0x0E, 0xAC, 0x44, 0x00, 0x00,
                                 0x00, 0x00, 0x00, 0x00])   // 44100.0 in 80-bit extended
        body.append(riffChunk("COMM", comm, bigEndian: true))
        var ssnd = Data()
        ssnd.append(contentsOf: be32(0))          // offset
        ssnd.append(contentsOf: be32(0))          // block size
        ssnd.append(audio ?? audioBytes(360, seed: 13))
        body.append(riffChunk("SSND", ssnd, bigEndian: true))
        if let id3Tag { body.append(riffChunk("ID3 ", id3Tag, bigEndian: true)) }
        return cat(Data(ascii("FORM")), Data(be32(body.count)), body)
    }

    // MARK: - independent test-side parsers

    /// The audio range of a FLAC file: everything after the last metadata block.
    private func flacAudioRange(_ data: Data) -> Range<Int> {
        var cursor = 4
        while true {
            let header = data[cursor]
            let isLast = header & 0x80 != 0
            let length = Int(data[cursor + 1]) << 16 | Int(data[cursor + 2]) << 8
                | Int(data[cursor + 3])
            cursor += 4 + length
            if isLast { return cursor..<data.count }
        }
    }

    /// The audio range of an MP3 file: everything after the ID3v2 tag (which
    /// includes any trailing ID3v1 tag).
    private func mp3AudioRange(_ data: Data) -> Range<Int> {
        if data.count >= 10, data[0] == 0x49, data[1] == 0x44, data[2] == 0x33 {
            let size = (Int(data[6]) << 21) | (Int(data[7]) << 14)
                | (Int(data[8]) << 7) | Int(data[9])
            return (10 + size)..<data.count
        }
        return 0..<data.count
    }

    /// The ID3v2.4 frames of an MP3 file as (id, payload) pairs.
    private func mp3Frames(_ data: Data) -> [(id: String, payload: Data)] {
        let tagSize = (Int(data[6]) << 21) | (Int(data[7]) << 14)
            | (Int(data[8]) << 7) | Int(data[9])
        let end = 10 + tagSize
        var cursor = 10
        var frames: [(String, Data)] = []
        while cursor + 10 <= end {
            if data[cursor] == 0 { break }                 // padding
            let id = String(decoding: data[cursor..<(cursor + 4)], as: UTF8.self)
            let size = (Int(data[cursor + 4]) << 21) | (Int(data[cursor + 5]) << 14)
                | (Int(data[cursor + 6]) << 7) | Int(data[cursor + 7])
            frames.append((id, Data(data[(cursor + 10)..<(cursor + 10 + size)])))
            cursor += 10 + size
        }
        return frames
    }

    /// Top-level MP4 atoms as (type, full range). Fixtures use 8-byte headers.
    private func mp4Atoms(_ data: Data, in range: Range<Int>) -> [(type: String, range: Range<Int>)] {
        var atoms: [(String, Range<Int>)] = []
        var cursor = range.lowerBound
        while cursor + 8 <= range.upperBound {
            let size = Int(data[cursor]) << 24 | Int(data[cursor + 1]) << 16
                | Int(data[cursor + 2]) << 8 | Int(data[cursor + 3])
            let type = String(decoding: data[(cursor + 4)..<(cursor + 8)], as: UTF8.self)
            atoms.append((type, cursor..<(cursor + size)))
            cursor += size
        }
        return atoms
    }

    private func mp4FindAtom(_ data: Data, type: String, in range: Range<Int>) -> Range<Int>? {
        mp4Atoms(data, in: range).first { $0.type == type }?.range
    }

    private func mp4Children(_ atom: Range<Int>) -> Range<Int> {
        (atom.lowerBound + 8)..<atom.upperBound
    }

    /// The stco entries of the fixture's single trak.
    private func mp4STCOEntries(_ data: Data) -> [UInt32] {
        guard let moov = mp4FindAtom(data, type: "moov", in: 0..<data.count),
              let trak = mp4FindAtom(data, type: "trak", in: mp4Children(moov)),
              let mdia = mp4FindAtom(data, type: "mdia", in: mp4Children(trak)),
              let minf = mp4FindAtom(data, type: "minf", in: mp4Children(mdia)),
              let stbl = mp4FindAtom(data, type: "stbl", in: mp4Children(minf)),
              let stco = mp4FindAtom(data, type: "stco", in: mp4Children(stbl)) else {
            return []
        }
        let base = stco.lowerBound + 8
        let count = Int(data[base + 4]) << 24 | Int(data[base + 5]) << 16
            | Int(data[base + 6]) << 8 | Int(data[base + 7])
        var entries: [UInt32] = []
        for index in 0..<count {
            let offset = base + 8 + index * 4
            entries.append(UInt32(data[offset]) << 24 | UInt32(data[offset + 1]) << 16
                | UInt32(data[offset + 2]) << 8 | UInt32(data[offset + 3]))
        }
        return entries
    }

    /// The payload range of a RIFF/FORM chunk by id.
    private func chunkPayload(_ data: Data, id: String, bigEndian: Bool) -> Range<Int>? {
        let declared: Int
        if bigEndian {
            declared = Int(data[4]) << 24 | Int(data[5]) << 16 | Int(data[6]) << 8 | Int(data[7])
        } else {
            declared = Int(data[4]) | Int(data[5]) << 8 | Int(data[6]) << 16 | Int(data[7]) << 24
        }
        let formEnd = 8 + declared
        var cursor = 12
        while cursor + 8 <= formEnd {
            let chunkID = String(decoding: data[cursor..<(cursor + 4)], as: UTF8.self)
            let size: Int
            if bigEndian {
                size = Int(data[cursor + 4]) << 24 | Int(data[cursor + 5]) << 16
                    | Int(data[cursor + 6]) << 8 | Int(data[cursor + 7])
            } else {
                size = Int(data[cursor + 4]) | Int(data[cursor + 5]) << 8
                    | Int(data[cursor + 6]) << 16 | Int(data[cursor + 7]) << 24
            }
            if chunkID == id { return (cursor + 8)..<(cursor + 8 + size) }
            cursor += 8 + size + (size % 2)
        }
        return nil
    }

    // MARK: - FLAC

    func testFLACRoundTripAndAudioIntegrity() throws {
        let original = makeFLAC()
        let url = try write(original, "track.flac")
        let audioBefore = original[flacAudioRange(original)]

        let before = try TagEditor.readTags(from: url)
        XCTAssertEqual(before.format, .flac)
        XCTAssertEqual(before.title, "Old Title")
        XCTAssertEqual(before.artist, "Old Artist")
        XCTAssertEqual(before.album, "Old Album")
        XCTAssertEqual(before.trackNumber, 1)
        XCTAssertEqual(before.trackTotal, 10)
        XCTAssertEqual(before.discNumber, 1)
        XCTAssertEqual(before.discTotal, 2)
        XCTAssertEqual(before.year, 2020)

        let result = try TagEditor.apply(
            TrackTagPatch(title: "New Title", artist: "New Artist", album: "New Album",
                          albumArtist: "Album Artist", genre: "Jazz", year: 2024,
                          trackNumber: 3, trackTotal: 12, discNumber: 2, discTotal: 3,
                          composer: "Composer X", comment: "A comment"),
            to: url)
        XCTAssertEqual(result.format, .flac)
        XCTAssertTrue(result.verifiedReadback)
        XCTAssertEqual(result.preservedAudioBytes, audioBefore.count)

        let written = try Data(contentsOf: url)
        XCTAssertEqual(result.bytesWritten, written.count)
        XCTAssertEqual(written[flacAudioRange(written)], audioBefore,
                       "every FLAC audio frame byte must survive the edit")

        let after = try TagEditor.readTags(from: url)
        XCTAssertEqual(after.title, "New Title")
        XCTAssertEqual(after.artist, "New Artist")
        XCTAssertEqual(after.album, "New Album")
        XCTAssertEqual(after.albumArtist, "Album Artist")
        XCTAssertEqual(after.genre, "Jazz")
        XCTAssertEqual(after.year, 2024)
        XCTAssertEqual(after.trackNumber, 3)
        XCTAssertEqual(after.trackTotal, 12)
        XCTAssertEqual(after.discNumber, 2)
        XCTAssertEqual(after.discTotal, 3)
        XCTAssertEqual(after.composer, "Composer X")
        XCTAssertEqual(after.comment, "A comment")
    }

    func testFLACCoverEmbedReplaceRemove() throws {
        let jpeg = jpegBytes()
        let png = pngBytes()
        let url = try write(makeFLAC(), "cover.flac")
        let audioBefore = try Data(contentsOf: url)[flacAudioRange(try Data(contentsOf: url))]

        // Embed (MIME sniffed from the JPEG magic bytes).
        try TagEditor.apply(TrackTagPatch(coverImageData: jpeg), to: url)
        var snapshot = try TagEditor.readTags(from: url)
        XCTAssertEqual(snapshot.coverImageData, jpeg)
        XCTAssertEqual(snapshot.coverMimeType, "image/jpeg")

        // Replace with a PNG, MIME explicit.
        try TagEditor.apply(TrackTagPatch(coverImageData: png, coverMimeType: "image/png"), to: url)
        snapshot = try TagEditor.readTags(from: url)
        XCTAssertEqual(snapshot.coverImageData, png)
        XCTAssertEqual(snapshot.coverMimeType, "image/png")

        // Remove.
        try TagEditor.apply(TrackTagPatch(removeCover: true), to: url)
        snapshot = try TagEditor.readTags(from: url)
        XCTAssertNil(snapshot.coverImageData)
        XCTAssertNil(snapshot.coverMimeType)

        let written = try Data(contentsOf: url)
        XCTAssertEqual(written[flacAudioRange(written)], audioBefore,
                       "audio must survive cover embed, replace and remove")
        // The title tag was never touched and still reads back.
        XCTAssertEqual(snapshot.title, "Old Title")
    }

    func testFLACUntouchedFieldsKeepOriginalBytes() throws {
        let original = makeFLAC(comments: [("TITLE", "Old"),
                                           ("DATE", "2024-05-01T00:00:00Z"),
                                           ("X_CUSTOM", "keep me")])
        let url = try write(original, "hybrid.flac")
        try TagEditor.apply(TrackTagPatch(title: "New"), to: url)
        let written = try Data(contentsOf: url)
        let text = String(decoding: written, as: UTF8.self)
        XCTAssertTrue(text.contains("DATE=2024-05-01T00:00:00Z"),
                      "an untouched field must keep its original representation")
        XCTAssertTrue(text.contains("X_CUSTOM=keep me"),
                      "an unmanaged comment must survive verbatim")
        let after = try TagEditor.readTags(from: url)
        XCTAssertEqual(after.title, "New")
        XCTAssertEqual(after.year, 2024)
    }

    func testFLACCreditsRoundTrip() throws {
        let credits = [
            TrackCredit(person: "Tony Levin", role: .bass, detail: "Chapman Stick"),
            TrackCredit(person: "Brian Eno", role: .producer),
            TrackCredit(person: "John Doe", role: .composer),
            TrackCredit(person: "Jane Roe", role: .other, detail: "Arranger"),
        ]
        let url = try write(makeFLAC(), "credits.flac")
        try TagEditor.apply(TrackTagPatch(credits: credits), to: url)
        let after = try TagEditor.readTags(from: url)
        XCTAssertEqual(after.credits, credits)
        // Clearing works too.
        try TagEditor.apply(TrackTagPatch(credits: []), to: url)
        XCTAssertEqual(try TagEditor.readTags(from: url).credits, [])
    }

    // MARK: - MP3

    func testMP3RoundTripAndTrailingTagsPreserved() throws {
        let original = makeMP3(frames: defaultMP3Frames, trailingID3v1: true)
        let url = try write(original, "track.mp3")
        let audioBefore = original[mp3AudioRange(original)]

        let result = try TagEditor.apply(
            TrackTagPatch(title: "New Title", year: 2025, trackNumber: 7, trackTotal: 9,
                          comment: "hello"),
            to: url)
        let written = try Data(contentsOf: url)
        XCTAssertEqual(written[mp3AudioRange(written)], audioBefore,
                       "MPEG frames and the trailing ID3v1 tag must survive byte-for-byte")
        XCTAssertEqual(result.preservedAudioBytes, audioBefore.count)
        XCTAssertEqual(String(decoding: written.suffix(128).prefix(3), as: UTF8.self), "TAG",
                       "the ID3v1 trailer must still be there")

        let after = try TagEditor.readTags(from: url)
        XCTAssertEqual(after.format, .mp3)
        XCTAssertEqual(after.title, "New Title")
        XCTAssertEqual(after.trackNumber, 7)
        XCTAssertEqual(after.trackTotal, 9)
        XCTAssertEqual(after.year, 2025)
        XCTAssertEqual(after.comment, "hello")
        XCTAssertEqual(after.artist, "Old Artist", "untouched frames stay verbatim")
        XCTAssertEqual(after.album, "Old Album")
        XCTAssertEqual(after.discNumber, 1)
        XCTAssertEqual(after.discTotal, 2)
    }

    func testMP3PrependsTagToTaglessFile() throws {
        let audio = mpegAudio()
        let url = try write(audio, "bare.mp3")
        let before = try TagEditor.readTags(from: url)
        XCTAssertEqual(before.format, .mp3)
        XCTAssertNil(before.title)

        try TagEditor.apply(TrackTagPatch(title: "Added", artist: "Someone"), to: url)
        let written = try Data(contentsOf: url)
        XCTAssertEqual(written.suffix(audio.count), audio,
                       "the audio payload must be untouched at the tail")
        let after = try TagEditor.readTags(from: url)
        XCTAssertEqual(after.title, "Added")
        XCTAssertEqual(after.artist, "Someone")
    }

    func testMP3CreditsRoundTripAndMusicalXRayReadsThem() throws {
        let credits = [
            TrackCredit(person: "Tony Levin", role: .bass, detail: "Chapman Stick"),
            TrackCredit(person: "Brian Eno", role: .producer),
            TrackCredit(person: "John Doe", role: .composer),
        ]
        let url = try write(makeMP3(frames: defaultMP3Frames), "credits.mp3")
        try TagEditor.apply(TrackTagPatch(credits: credits), to: url)
        XCTAssertEqual(try TagEditor.readTags(from: url).credits, credits)

        // Musical X-Ray's own parser reads the written TIPL frame back.
        let written = try Data(contentsOf: url)
        guard let tipl = mp3Frames(written).first(where: { $0.id == "TIPL" }) else {
            return XCTFail("expected a TIPL frame")
        }
        XCTAssertEqual(tipl.payload.first, 0x03)
        let text = String(decoding: tipl.payload.dropFirst(), as: UTF8.self)
        let pairs = text.components(separatedBy: "\u{0}").filter { !$0.isEmpty }
        let parsed = MusicalXRayIndex.parseID3InvolvedPeople(rawPairs: pairs)
        XCTAssertEqual(parsed.map(\.person), ["Tony Levin", "Brian Eno", "John Doe"])
        XCTAssertEqual(parsed.map(\.role), [.bass, .producer, .composer])
    }

    func testMP3CoverRoundTrip() throws {
        let jpeg = jpegBytes()
        let url = try write(makeMP3(frames: defaultMP3Frames), "cover.mp3")
        let audioBefore = try Data(contentsOf: url)[mp3AudioRange(try Data(contentsOf: url))]
        try TagEditor.apply(TrackTagPatch(coverImageData: jpeg), to: url)
        let after = try TagEditor.readTags(from: url)
        XCTAssertEqual(after.coverImageData, jpeg)
        XCTAssertEqual(after.coverMimeType, "image/jpeg")
        let written = try Data(contentsOf: url)
        XCTAssertEqual(written[mp3AudioRange(written)], audioBefore)
        try TagEditor.apply(TrackTagPatch(removeCover: true), to: url)
        XCTAssertNil(try TagEditor.readTags(from: url).coverImageData)
    }

    // MARK: - M4A

    func testM4AMoovBeforeMdatShiftsChunkOffsets() throws {
        let original = makeM4A(moovFirst: true, ilstItems: defaultIlstItems)
        let url = try write(original, "album.m4a")
        let mdatBefore = mp4FindAtom(original, type: "mdat", in: 0..<original.count)!
        let audioBefore = original[(mdatBefore.lowerBound + 8)..<mdatBefore.upperBound]
        let moovBefore = mp4FindAtom(original, type: "moov", in: 0..<original.count)!
        let stcoBefore = mp4STCOEntries(original)
        XCTAssertEqual(stcoBefore.count, 1)
        XCTAssertEqual(Int(stcoBefore[0]), mdatBefore.lowerBound + 8,
                       "the fixture's stco entry points at the mdat payload")

        let jpeg = jpegBytes()
        let longTitle = "A Much Longer Title That Grows The Moov Atom Considerably"
        let result = try TagEditor.apply(
            TrackTagPatch(title: longTitle, coverImageData: jpeg), to: url)

        let written = try Data(contentsOf: url)
        let mdatAfter = mp4FindAtom(written, type: "mdat", in: 0..<written.count)!
        let moovAfter = mp4FindAtom(written, type: "moov", in: 0..<written.count)!
        let delta = moovAfter.count - moovBefore.count
        XCTAssertGreaterThan(delta, 0, "the patch grows the moov")
        XCTAssertEqual(written[(mdatAfter.lowerBound + 8)..<mdatAfter.upperBound], audioBefore,
                       "mdat bytes must be 100% identical")
        XCTAssertEqual(result.preservedAudioBytes, audioBefore.count)
        XCTAssertEqual(mdatAfter.lowerBound - mdatBefore.lowerBound, delta,
                       "mdat moves by exactly the moov delta")
        let stcoAfter = mp4STCOEntries(written)
        XCTAssertEqual(Int(stcoAfter[0]), Int(stcoBefore[0]) + delta,
                       "the chunk offset shifts by the moov delta")
        XCTAssertEqual(Int(stcoAfter[0]), mdatAfter.lowerBound + 8,
                       "and still points at the mdat payload")

        let after = try TagEditor.readTags(from: url)
        XCTAssertEqual(after.format, .mp4)
        XCTAssertEqual(after.title, longTitle)
        XCTAssertEqual(after.coverImageData, jpeg)
        XCTAssertEqual(after.trackNumber, 1, "untouched trkn survives")
        XCTAssertEqual(after.trackTotal, 10)
    }

    func testM4AMdatBeforeMoovNeedsNoShift() throws {
        let original = makeM4A(moovFirst: false, ilstItems: defaultIlstItems)
        let url = try write(original, "album2.m4a")
        let mdatBefore = mp4FindAtom(original, type: "mdat", in: 0..<original.count)!
        let audioBefore = original[(mdatBefore.lowerBound + 8)..<mdatBefore.upperBound]
        let stcoBefore = mp4STCOEntries(original)

        try TagEditor.apply(TrackTagPatch(title: "A Grown Title That Changes The Moov Size",
                                          coverImageData: jpegBytes()), to: url)
        let written = try Data(contentsOf: url)
        let mdatAfter = mp4FindAtom(written, type: "mdat", in: 0..<written.count)!
        XCTAssertEqual(mdatAfter.lowerBound, mdatBefore.lowerBound,
                       "mdat does not move when moov follows it")
        XCTAssertEqual(written[(mdatAfter.lowerBound + 8)..<mdatAfter.upperBound], audioBefore)
        XCTAssertEqual(mp4STCOEntries(written), stcoBefore,
                       "no chunk-offset shift is needed when mdat precedes moov")
        XCTAssertEqual(try TagEditor.readTags(from: url).title,
                       "A Grown Title That Changes The Moov Size")
    }

    func testM4ACoverCreditsAndDiscRoundTrip() throws {
        let png = pngBytes()
        let credits = [TrackCredit(person: "Tony Levin", role: .bass),
                       TrackCredit(person: "Brian Eno", role: .producer)]
        let url = try write(makeM4A(moovFirst: true, ilstItems: defaultIlstItems), "c.m4a")
        try TagEditor.apply(
            TrackTagPatch(discNumber: 2, discTotal: 3, coverImageData: png,
                          coverMimeType: "image/png", credits: credits),
            to: url)
        let after = try TagEditor.readTags(from: url)
        XCTAssertEqual(after.coverImageData, png)
        XCTAssertEqual(after.coverMimeType, "image/png")
        XCTAssertEqual(after.credits, credits)
        XCTAssertEqual(after.discNumber, 2)
        XCTAssertEqual(after.discTotal, 3)
        XCTAssertEqual(after.trackNumber, 1)
        XCTAssertEqual(after.trackTotal, 10)
        XCTAssertEqual(after.title, "Old Title")
    }

    func testM4ACreatesIlstChainOnUntaggedFile() throws {
        let url = try write(makeM4A(moovFirst: true, ilstItems: nil), "bare.m4a")
        XCTAssertNil(try TagEditor.readTags(from: url).title)
        try TagEditor.apply(TrackTagPatch(title: "Added", artist: "Someone"), to: url)
        let after = try TagEditor.readTags(from: url)
        XCTAssertEqual(after.title, "Added")
        XCTAssertEqual(after.artist, "Someone")
    }

    // MARK: - WAV

    func testWAVListInfoRoundTripAndDataIntegrity() throws {
        let original = makeWAV()
        let url = try write(original, "track.wav")
        let dataBefore = chunkPayload(original, id: "data", bigEndian: false)!
        let audioBefore = original[dataBefore]

        let before = try TagEditor.readTags(from: url)
        XCTAssertEqual(before.format, .wav)
        XCTAssertEqual(before.title, "Old Title")
        XCTAssertEqual(before.artist, "Old Artist")
        XCTAssertEqual(before.trackNumber, 1)

        try TagEditor.apply(
            TrackTagPatch(title: "New Title", genre: "Rock", year: 2023,
                          trackNumber: 5, comment: "note"),
            to: url)
        let written = try Data(contentsOf: url)
        let dataAfter = chunkPayload(written, id: "data", bigEndian: false)!
        XCTAssertEqual(written[dataAfter], audioBefore,
                       "the PCM data chunk must survive byte-for-byte")

        let after = try TagEditor.readTags(from: url)
        XCTAssertEqual(after.title, "New Title")
        XCTAssertEqual(after.genre, "Rock")
        XCTAssertEqual(after.year, 2023)
        XCTAssertEqual(after.comment, "note")
        XCTAssertEqual(after.trackNumber, 5)
        XCTAssertEqual(after.artist, "Old Artist", "untouched INFO fields stay verbatim")
    }

    func testWAVId3ChunkHomesForNonINFOFields() throws {
        let jpeg = jpegBytes()
        let credits = [TrackCredit(person: "Brian Eno", role: .producer)]
        let url = try write(makeWAV(), "track2.wav")
        try TagEditor.apply(
            TrackTagPatch(albumArtist: "Various", trackTotal: 10, discNumber: 1, discTotal: 2,
                          composer: "Composer X", coverImageData: jpeg, credits: credits),
            to: url)
        let after = try TagEditor.readTags(from: url)
        XCTAssertEqual(after.albumArtist, "Various")
        XCTAssertEqual(after.trackNumber, 1)
        XCTAssertEqual(after.trackTotal, 10)
        XCTAssertEqual(after.discNumber, 1)
        XCTAssertEqual(after.discTotal, 2)
        XCTAssertEqual(after.composer, "Composer X")
        XCTAssertEqual(after.coverImageData, jpeg)
        XCTAssertEqual(after.credits, credits)
        XCTAssertEqual(after.title, "Old Title", "INFO-sourced fields still read back")
    }

    // MARK: - AIFF

    func testAIFFRoundTripAndSSNDIntegrity() throws {
        let tag = id3v24Tag(frames: [id3TextFrame("TIT2", "Old Title"),
                                      id3TextFrame("TPE1", "Old Artist")])
        let original = makeAIFF(id3Tag: tag)
        let url = try write(original, "track.aiff")
        let ssndBefore = chunkPayload(original, id: "SSND", bigEndian: true)!
        let audioBefore = original[ssndBefore]

        let before = try TagEditor.readTags(from: url)
        XCTAssertEqual(before.format, .aiff)
        XCTAssertEqual(before.title, "Old Title")
        XCTAssertEqual(before.artist, "Old Artist")

        try TagEditor.apply(TrackTagPatch(title: "New Title", year: 2022,
                                          trackNumber: 2, trackTotal: 8), to: url)
        let written = try Data(contentsOf: url)
        let ssndAfter = chunkPayload(written, id: "SSND", bigEndian: true)!
        XCTAssertEqual(written[ssndAfter], audioBefore,
                       "the SSND chunk must survive byte-for-byte")

        let after = try TagEditor.readTags(from: url)
        XCTAssertEqual(after.title, "New Title")
        XCTAssertEqual(after.year, 2022)
        XCTAssertEqual(after.trackNumber, 2)
        XCTAssertEqual(after.trackTotal, 8)
        XCTAssertEqual(after.artist, "Old Artist")
    }

    func testAIFFCreatesID3ChunkOnBareFile() throws {
        let jpeg = jpegBytes()
        let url = try write(makeAIFF(), "bare.aiff")
        let ssndBefore = chunkPayload(try Data(contentsOf: url), id: "SSND", bigEndian: true)!
        let audioBefore = try Data(contentsOf: url)[ssndBefore]
        XCTAssertNil(try TagEditor.readTags(from: url).title)

        try TagEditor.apply(TrackTagPatch(title: "Added", coverImageData: jpeg), to: url)
        let after = try TagEditor.readTags(from: url)
        XCTAssertEqual(after.title, "Added")
        XCTAssertEqual(after.coverImageData, jpeg)
        let written = try Data(contentsOf: url)
        let ssndAfter = chunkPayload(written, id: "SSND", bigEndian: true)!
        XCTAssertEqual(written[ssndAfter], audioBefore)
    }

    // MARK: - empty patch, guards, failures

    func testEmptyPatchIsByteIdenticalForEveryFormat() throws {
        let fixtures: [(String, Data)] = [
            ("a.flac", makeFLAC(cover: jpegBytes())),
            ("b.mp3", makeMP3(frames: defaultMP3Frames, trailingID3v1: true)),
            ("c.m4a", makeM4A(moovFirst: true, ilstItems: defaultIlstItems)),
            ("d.wav", makeWAV(id3Tag: id3v24Tag(frames: [id3TextFrame("TPE2", "Album Artist")]))),
            ("e.aiff", makeAIFF(id3Tag: id3v24Tag(frames: [id3TextFrame("TIT2", "Old Title")]))),
        ]
        for (name, data) in fixtures {
            let url = try write(data, name)
            _ = try TagEditor.apply(TrackTagPatch(), to: url)
            XCTAssertEqual(try Data(contentsOf: url), data,
                           "\(name) must be byte-identical after an empty patch")
        }
    }

    func testSymlinkRefusedAndOriginalUntouched() throws {
        let real = try write(makeFLAC(), "real.flac")
        let link = tempDir.appendingPathComponent("link.flac")
        try FileManager.default.createSymbolicLink(at: link, withDestinationURL: real)
        let before = try Data(contentsOf: real)

        XCTAssertThrowsError(try TagEditor.apply(TrackTagPatch(title: "X"), to: link)) { error in
            guard case TagEditorError.symlinkRefused(_) = error else {
                return XCTFail("expected symlinkRefused, got \(error)")
            }
        }
        XCTAssertThrowsError(try TagEditor.readTags(from: link)) { error in
            guard case TagEditorError.symlinkRefused(_) = error else {
                return XCTFail("expected symlinkRefused, got \(error)")
            }
        }
        XCTAssertEqual(try Data(contentsOf: real), before, "the real file must be untouched")
        let contents = try FileManager.default.contentsOfDirectory(atPath: tempDir.path)
        XCTAssertEqual(contents.sorted(), ["link.flac", "real.flac"],
                       "no temporary files may be left behind")
    }

    func testCorruptContainersRefusedAndOriginalsUntouched() throws {
        // FLAC truncated inside its Vorbis block.
        let flac = Data(makeFLAC().prefix(52))
        let flacURL = try write(flac, "corrupt.flac")
        XCTAssertThrowsError(try TagEditor.apply(TrackTagPatch(title: "X"), to: flacURL)) { error in
            guard case TagEditorError.corruptContainer(_, _) = error else {
                return XCTFail("expected corruptContainer, got \(error)")
            }
        }
        XCTAssertEqual(try Data(contentsOf: flacURL), flac)

        // MP3 whose tag header claims more bytes than the file holds.
        var mp3 = makeMP3(frames: defaultMP3Frames)
        mp3.replaceSubrange(6..<10, with: syncsafe(mp3.count + 1000))
        let mp3URL = try write(mp3, "corrupt.mp3")
        XCTAssertThrowsError(try TagEditor.apply(TrackTagPatch(title: "X"), to: mp3URL)) { error in
            guard case TagEditorError.corruptContainer(_, _) = error else {
                return XCTFail("expected corruptContainer, got \(error)")
            }
        }
        XCTAssertEqual(try Data(contentsOf: mp3URL), mp3)

        // M4A whose moov claims to extend past the end of the file.
        var m4a = makeM4A(moovFirst: true, ilstItems: defaultIlstItems)
        let moov = mp4FindAtom(m4a, type: "moov", in: 0..<m4a.count)!
        m4a.replaceSubrange(moov.lowerBound..<(moov.lowerBound + 4),
                            with: be32(m4a.count + 1000))
        let m4aURL = try write(m4a, "corrupt.m4a")
        XCTAssertThrowsError(try TagEditor.apply(TrackTagPatch(title: "X"), to: m4aURL)) { error in
            guard case TagEditorError.corruptContainer(_, _) = error else {
                return XCTFail("expected corruptContainer, got \(error)")
            }
        }
        XCTAssertEqual(try Data(contentsOf: m4aURL), m4a)

        // WAV whose RIFF size overruns the file.
        var wav = makeWAV()
        wav.replaceSubrange(4..<8, with: le32(wav.count + 500))
        let wavURL = try write(wav, "corrupt.wav")
        XCTAssertThrowsError(try TagEditor.apply(TrackTagPatch(title: "X"), to: wavURL)) { error in
            guard case TagEditorError.corruptContainer(_, _) = error else {
                return XCTFail("expected corruptContainer, got \(error)")
            }
        }
        XCTAssertEqual(try Data(contentsOf: wavURL), wav)
    }

    func testUnsupportedFormatRefused() throws {
        let url = try write(Data([0x00, 0x01, 0x02, 0x03, 0x04]), "random.bin")
        XCTAssertThrowsError(try TagEditor.readTags(from: url)) { error in
            guard case TagEditorError.unsupportedFormat(_, _) = error else {
                return XCTFail("expected unsupportedFormat, got \(error)")
            }
        }
        XCTAssertThrowsError(try TagEditor.apply(TrackTagPatch(title: "X"), to: url)) { error in
            guard case TagEditorError.unsupportedFormat(_, _) = error else {
                return XCTFail("expected unsupportedFormat, got \(error)")
            }
        }
    }

    func testCoverMimeValidation() throws {
        let url = try write(makeFLAC(), "mime.flac")
        let before = try Data(contentsOf: url)
        XCTAssertThrowsError(
            try TagEditor.apply(TrackTagPatch(coverImageData: Data([0x01, 0x02, 0x03])), to: url)
        ) { error in
            guard case TagEditorError.unsupportedFormat(_, _) = error else {
                return XCTFail("expected unsupportedFormat, got \(error)")
            }
        }
        XCTAssertThrowsError(
            try TagEditor.apply(TrackTagPatch(coverImageData: jpegBytes(),
                                              coverMimeType: "image/gif"), to: url)
        ) { error in
            guard case TagEditorError.unsupportedFormat(_, _) = error else {
                return XCTFail("expected unsupportedFormat, got \(error)")
            }
        }
        XCTAssertEqual(try Data(contentsOf: url), before, "refused edits leave the file untouched")
        XCTAssertNil(try TagEditor.readTags(from: url).coverImageData)
    }

    // MARK: - ArchaeologyFixPlanner

    private func makeTrack(_ id: Int, path: String, album: String = "Album",
                           artist: String = "Artist", trackNumber: Int? = nil,
                           trackTotal: Int? = nil, discNumber: Int? = nil,
                           discTotal: Int? = nil, coverHash: ContentHash? = nil,
                           fileURL: URL? = nil) -> ArchaeologyTrackInput {
        ArchaeologyTrackInput(contentHash: hash(id), path: path,
                              title: "Track \(id)", artist: artist, album: album,
                              trackNumber: trackNumber, trackTotal: trackTotal,
                              discNumber: discNumber, discTotal: discTotal,
                              coverHash: coverHash, fileURL: fileURL)
    }

    func testPlannerPropagatesMajorityCover() throws {
        let coverA = hash(0xAAA)
        let coverB = hash(0xBBB)
        let jpeg = jpegBytes()
        let donorURL = try write(makeFLAC(cover: jpeg), "donor.flac")
        let otherURL = try write(makeFLAC(cover: jpeg), "other.flac")
        let targetURL = try write(makeFLAC(), "target.flac")
        let missingURL = try write(makeFLAC(), "missing.flac")

        let tracks = [
            makeTrack(1, path: "Music/a.flac", trackNumber: 1, coverHash: coverA,
                      fileURL: donorURL),
            makeTrack(2, path: "Music/b.flac", trackNumber: 2, coverHash: coverA,
                      fileURL: otherURL),
            makeTrack(3, path: "Music/c.flac", trackNumber: 3, coverHash: coverB,
                      fileURL: targetURL),
            makeTrack(4, path: "Music/d.flac", trackNumber: 4, coverHash: nil,
                      fileURL: missingURL),
        ]
        let report = LibraryArchaeology.scan(tracks)
        XCTAssertTrue(report.findings.contains { $0.category == .mismatchedCovers })

        let actions = ArchaeologyFixPlanner.plan(report: report, tracks: tracks)
        XCTAssertEqual(actions.count, 2, "only the mismatched and the missing cover are fixed")
        for action in actions {
            guard case .propagateCover(let targetPath, _, let donorPath, _, let album, _) = action
            else { return XCTFail("expected propagateCover, got \(action)") }
            XCTAssertEqual(donorPath, "Music/a.flac", "the majority cover's first path donates")
            XCTAssertEqual(album, "Album")
            XCTAssertTrue(targetPath == "Music/c.flac" || targetPath == "Music/d.flac")
        }
        XCTAssertEqual(actions.map(\.targetPath), ["Music/c.flac", "Music/d.flac"],
                       "actions are sorted by target path")

        // End to end: applying the actions copies the donor's cover across.
        for action in actions { _ = try TagEditor.apply(action) }
        XCTAssertEqual(try TagEditor.readTags(from: targetURL).coverImageData, jpeg)
        XCTAssertEqual(try TagEditor.readTags(from: missingURL).coverImageData, jpeg)
        XCTAssertEqual(try TagEditor.readTags(from: donorURL).coverImageData, jpeg)
    }

    func testPlannerNormalizesDiscTotals() throws {
        let fileA = try write(makeFLAC(comments: [("DISCNUMBER", "1")]), "a.flac")
        let fileB = try write(makeFLAC(comments: [("DISCNUMBER", "2")]), "b.flac")
        let fileC = try write(makeFLAC(comments: []), "c.flac")
        let tracks = [
            makeTrack(1, path: "Music/a.flac", trackNumber: 1, discNumber: 1, fileURL: fileA),
            makeTrack(2, path: "Music/b.flac", trackNumber: 2, discNumber: 2, fileURL: fileB),
            makeTrack(3, path: "Music/c.flac", trackNumber: 3, discNumber: nil, fileURL: fileC),
        ]
        let report = LibraryArchaeology.scan(tracks)
        XCTAssertTrue(report.findings.contains { $0.category == .inconsistentDiscNumbering })

        let actions = ArchaeologyFixPlanner.plan(report: report, tracks: tracks)
        XCTAssertEqual(actions.count, 2,
                       "the untagged track is ambiguous across two discs and is left alone")
        for action in actions {
            guard case .normalizeDiscNumbering(_, _, let number, let total, _, _) = action
            else { return XCTFail("expected normalizeDiscNumbering, got \(action)") }
            XCTAssertNil(number)
            XCTAssertEqual(total, 2)
        }

        for action in actions { _ = try TagEditor.apply(action) }
        let snapA = try TagEditor.readTags(from: fileA)
        XCTAssertEqual(snapA.discNumber, 1)
        XCTAssertEqual(snapA.discTotal, 2)
        let snapB = try TagEditor.readTags(from: fileB)
        XCTAssertEqual(snapB.discNumber, 2)
        XCTAssertEqual(snapB.discTotal, 2)
        let snapC = try TagEditor.readTags(from: fileC)
        XCTAssertNil(snapC.discNumber)
        XCTAssertNil(snapC.discTotal)
    }

    func testPlannerFillsMissingDiscNumberOnlyWhenUnambiguous() throws {
        let fileA = try write(makeFLAC(comments: [("DISCNUMBER", "1")]), "a.flac")
        let fileB = try write(makeFLAC(comments: [("DISCNUMBER", "1")]), "b.flac")
        let fileC = try write(makeFLAC(comments: []), "c.flac")
        let tracks = [
            makeTrack(1, path: "Music/a.flac", trackNumber: 1, discNumber: 1, fileURL: fileA),
            makeTrack(2, path: "Music/b.flac", trackNumber: 2, discNumber: 1, fileURL: fileB),
            makeTrack(3, path: "Music/c.flac", trackNumber: 3, discNumber: nil, fileURL: fileC),
        ]
        let report = LibraryArchaeology.scan(tracks)
        let actions = ArchaeologyFixPlanner.plan(report: report, tracks: tracks)
        XCTAssertEqual(actions.count, 3)
        let untagged = actions.first { $0.targetPath == "Music/c.flac" }
        guard case .normalizeDiscNumbering(_, _, let number, let total, _, _) = untagged!
        else { return XCTFail("expected normalizeDiscNumbering") }
        XCTAssertEqual(number, 1, "every tagged track agrees on disc 1, so the fill is safe")
        XCTAssertEqual(total, 1)
    }

    func testPlannerLeavesAmbiguousDiscNumbersAlone() throws {
        let fileA = try write(makeFLAC(comments: [("DISCNUMBER", "2/2")]), "a.flac")
        let fileB = try write(makeFLAC(comments: []), "b.flac")
        let tracks = [
            makeTrack(1, path: "Music/a.flac", trackNumber: 1, discNumber: 2, discTotal: 2,
                      fileURL: fileA),
            makeTrack(2, path: "Music/b.flac", trackNumber: 2, discNumber: nil, fileURL: fileB),
        ]
        let report = LibraryArchaeology.scan(tracks)
        XCTAssertTrue(report.findings.contains { $0.category == .inconsistentDiscNumbering })
        let actions = ArchaeologyFixPlanner.plan(report: report, tracks: tracks)
        XCTAssertTrue(actions.isEmpty,
                       "an untagged track beside disc-2 tracks could be disc 1 — no guess")
    }

    func testPlannerIgnoresNonFixableCategoriesAndSkipsTracklessFiles() throws {
        // A missing-tracks finding has no automatic fix.
        let tracks = [
            makeTrack(1, path: "Music/a.flac", trackNumber: 1, trackTotal: 3),
            makeTrack(2, path: "Music/b.flac", trackNumber: 2, trackTotal: 3),
        ]
        let report = LibraryArchaeology.scan(tracks)
        XCTAssertTrue(report.findings.contains { $0.category == .missingTracks })
        XCTAssertTrue(ArchaeologyFixPlanner.plan(report: report, tracks: tracks).isEmpty)

        // A cover finding whose tracks carry no file URLs yields no actions.
        let coverA = hash(0xAAA)
        let coverB = hash(0xBBB)
        let noFiles = [
            makeTrack(1, path: "Music/a.flac", trackNumber: 1, coverHash: coverA),
            makeTrack(2, path: "Music/b.flac", trackNumber: 2, coverHash: coverB),
        ]
        let coverReport = LibraryArchaeology.scan(noFiles)
        XCTAssertTrue(coverReport.findings.contains { $0.category == .mismatchedCovers })
        XCTAssertTrue(ArchaeologyFixPlanner.plan(report: coverReport, tracks: noFiles).isEmpty,
                      "actions are only emitted when every needed file URL is present")
    }

    func testPlannerIsDeterministic() throws {
        let coverA = hash(0xAAA)
        let coverB = hash(0xBBB)
        let fileA = try write(makeFLAC(cover: jpegBytes()), "a.flac")
        let fileB = try write(makeFLAC(), "b.flac")
        let tracks = [
            makeTrack(1, path: "Music/a.flac", trackNumber: 1, coverHash: coverA, fileURL: fileA),
            makeTrack(2, path: "Music/b.flac", trackNumber: 2, coverHash: coverB, fileURL: fileB),
            makeTrack(3, path: "Music/c.flac", trackNumber: 3, coverHash: coverA, fileURL: fileA),
        ]
        let report = LibraryArchaeology.scan(tracks)
        let first = ArchaeologyFixPlanner.plan(report: report, tracks: tracks)
        let second = ArchaeologyFixPlanner.plan(report: report, tracks: tracks)
        XCTAssertEqual(first, second)
        XCTAssertEqual(first, ArchaeologyFixPlanner.plan(report: report,
                                                         tracks: tracks.reversed()))
    }
}
