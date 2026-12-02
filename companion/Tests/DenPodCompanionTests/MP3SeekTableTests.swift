import XCTest
@testable import DenPodCompanion

final class MP3SeekTableTests: XCTestCase {

    /// Builds a synthetic ID3v2 header plus `frameCount` valid MPEG-1 Layer III frames.
    static func syntheticMP3Data(id3PayloadBytes: Int = 20, frameCount: Int = 48) -> (data: Data, expectedFrameOffsets: [UInt64]) {
        var bytes: [UInt8] = []
        if id3PayloadBytes > 0 {
            // ID3v2.3 header: 10 bytes + syncsafe size
            bytes.append(contentsOf: [0x49, 0x44, 0x33, 0x03, 0x00, 0x00])
            bytes.append(UInt8((id3PayloadBytes >> 21) & 0x7F))
            bytes.append(UInt8((id3PayloadBytes >> 14) & 0x7F))
            bytes.append(UInt8((id3PayloadBytes >> 7) & 0x7F))
            bytes.append(UInt8(id3PayloadBytes & 0x7F))
            bytes.append(contentsOf: [UInt8](repeating: 0x00, count: id3PayloadBytes))
        }

        // Mix two valid MPEG-1 Layer III bitrates to simulate VBR frames:
        // bitrateIdx 9 = 128 kbps @ 44100 Hz -> 144 * 128000 / 44100 = 417 bytes
        // bitrateIdx 11 = 192 kbps @ 44100 Hz -> 144 * 192000 / 44100 = 626 bytes
        var expectedOffsets: [UInt64] = []
        for idx in 0..<frameCount {
            let offset = UInt64(bytes.count)
            expectedOffsets.append(offset)
            let is192 = (idx % 3 == 0)
            let bitrateNibble: UInt8 = is192 ? 0xB0 : 0x90
            let frameLen = is192 ? 626 : 417
            var frame = [UInt8](repeating: 0xAA, count: frameLen)
            frame[0] = 0xFF
            frame[1] = 0xFB // MPEG-1 (11), Layer III (01), no CRC (1)
            frame[2] = bitrateNibble // bitrate index | 44100 Hz (00) | padding 0
            frame[3] = 0x00
            bytes.append(contentsOf: frame)
        }

        return (Data(bytes), expectedOffsets)
    }

    func testExtractsTwelveEvenlySpacedAnchorsAfterID3v2() {
        let (data, offsets) = Self.syntheticMP3Data(id3PayloadBytes: 32, frameCount: 48)
        guard let anchors = MP3SeekTableBuilder.anchors(from: data) else {
            XCTFail("expected seek anchors for valid MP3 stream")
            return
        }
        XCTAssertEqual(anchors.count, 12)
        XCTAssertEqual(anchors.first, offsets.first)
        XCTAssertEqual(anchors.last, offsets.last)
        for index in 1..<anchors.count {
            XCTAssertGreaterThanOrEqual(anchors[index], anchors[index - 1])
        }
    }

    func testSmallMP3StillProducesTwelveMonotonicAnchors() {
        let (data, offsets) = Self.syntheticMP3Data(id3PayloadBytes: 0, frameCount: 3)
        guard let anchors = MP3SeekTableBuilder.anchors(from: data) else {
            XCTFail("expected anchors for 3-frame MP3")
            return
        }
        XCTAssertEqual(anchors.count, 12)
        XCTAssertEqual(anchors.first, offsets.first)
        XCTAssertEqual(anchors.last, offsets.last)
    }

    func testEmptyOrNonMP3ReturnsNil() {
        XCTAssertNil(MP3SeekTableBuilder.anchors(from: Data()))
        XCTAssertNil(MP3SeekTableBuilder.anchors(from: Data(repeating: 0x12, count: 512)))
    }
}
