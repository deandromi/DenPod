// DenPod companion — 12-anchor MP3 seek table builder for `denpod-index`.
//
// Parses ID3v2 headers and MPEG-1 / MPEG-2 / MPEG-2.5 Layer III frames using
// pure integer arithmetic and picks 12 evenly spaced byte offsets for the
// index's `seek_data` region.

import Foundation

public enum MP3SeekTableBuilder {
    public static let anchorCount = 12

    // MPEG-1 Layer III bitrates in kbps indexed by 4-bit header field (0 and 15 invalid).
    private static let mpeg1L3Bitrates = [
        0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
    ]

    // MPEG-2 / MPEG-2.5 Layer III bitrates in kbps.
    private static let mpeg2L3Bitrates = [
        0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0
    ]

    private static let mpeg1SampleRates = [44_100, 48_000, 32_000]
    private static let mpeg2SampleRates = [22_050, 24_000, 16_000]
    private static let mpeg25SampleRates = [11_025, 12_000, 8_000]

    public static func anchors(at url: URL) -> [UInt64]? {
        guard let data = try? Data(contentsOf: url, options: .mappedIfSafe) else {
            return nil
        }
        return anchors(from: data)
    }

    public static func anchors(from data: Data) -> [UInt64]? {
        data.withUnsafeBytes { raw in
            let bytes = raw.bindMemory(to: UInt8.self)
            return anchors(in: bytes)
        }
    }

    private static func anchors(in bytes: UnsafeBufferPointer<UInt8>) -> [UInt64]? {
        let count = bytes.count
        guard count >= 4 else { return nil }

        var pos = skipLeadingID3v2(bytes)
        var endLimit = count
        if count >= 128 &&
           bytes[count - 128] == 0x54 && // 'T'
           bytes[count - 127] == 0x41 && // 'A'
           bytes[count - 126] == 0x47 {  // 'G'
            endLimit = count - 128
        }

        var frameOffsets: [UInt64] = []
        frameOffsets.reserveCapacity(4096)

        while pos + 4 <= endLimit {
            if bytes[pos] == 0x49 && bytes[pos + 1] == 0x44 && bytes[pos + 2] == 0x33 {
                let tagSize = id3v2TagTotalSize(bytes, at: pos)
                if tagSize > 0 && pos + tagSize <= endLimit {
                    pos += tagSize
                    continue
                }
            }

            if let frameSize = parseLayer3FrameLength(bytes, at: pos),
               pos + frameSize <= endLimit {
                frameOffsets.append(UInt64(pos))
                pos += frameSize
            } else {
                pos += 1
            }
        }

        guard !frameOffsets.isEmpty else { return nil }

        var selected: [UInt64] = []
        selected.reserveCapacity(anchorCount)
        let lastIndex = frameOffsets.count - 1
        for slot in 0..<anchorCount {
            let pick = (slot * lastIndex) / (anchorCount - 1)
            selected.append(frameOffsets[pick])
        }
        return selected
    }

    private static func skipLeadingID3v2(_ bytes: UnsafeBufferPointer<UInt8>) -> Int {
        var pos = 0
        while pos + 10 <= bytes.count {
            let size = id3v2TagTotalSize(bytes, at: pos)
            guard size > 0, pos + size <= bytes.count else { break }
            pos += size
        }
        return pos
    }

    private static func id3v2TagTotalSize(_ bytes: UnsafeBufferPointer<UInt8>, at offset: Int) -> Int {
        guard offset + 10 <= bytes.count,
              bytes[offset] == 0x49,     // 'I'
              bytes[offset + 1] == 0x44, // 'D'
              bytes[offset + 2] == 0x33, // '3'
              bytes[offset + 3] < 0xFF,
              bytes[offset + 4] < 0xFF,
              (bytes[offset + 6] & 0x80) == 0,
              (bytes[offset + 7] & 0x80) == 0,
              (bytes[offset + 8] & 0x80) == 0,
              (bytes[offset + 9] & 0x80) == 0 else {
            return 0
        }

        let payloadSize = (Int(bytes[offset + 6]) << 21)
            | (Int(bytes[offset + 7]) << 14)
            | (Int(bytes[offset + 8]) << 7)
            | Int(bytes[offset + 9])
        let footer = (bytes[offset + 5] & 0x10) != 0 ? 10 : 0
        return 10 + payloadSize + footer
    }

    private static func parseLayer3FrameLength(_ bytes: UnsafeBufferPointer<UInt8>, at offset: Int) -> Int? {
        guard offset + 4 <= bytes.count else { return nil }
        let b0 = bytes[offset]
        let b1 = bytes[offset + 1]
        let b2 = bytes[offset + 2]

        // 11-bit frame sync
        guard b0 == 0xFF && (b1 & 0xE0) == 0xE0 else { return nil }

        let versionBits = Int((b1 >> 3) & 0x03)
        let layerBits = Int((b1 >> 1) & 0x03)
        let bitrateIndex = Int((b2 >> 4) & 0x0F)
        let sampleRateIndex = Int((b2 >> 2) & 0x03)
        let padding = Int((b2 >> 1) & 0x01)

        // version 1 is reserved; only Layer III (layerBits == 1) uses MP3 seek tables.
        guard versionBits != 1,
              layerBits == 1,
              bitrateIndex != 0,
              bitrateIndex != 15,
              sampleRateIndex < 3 else {
            return nil
        }

        let mpeg1 = (versionBits == 3)
        let kbps = mpeg1 ? mpeg1L3Bitrates[bitrateIndex] : mpeg2L3Bitrates[bitrateIndex]
        guard kbps > 0 else { return nil }

        let sampleRate: Int
        switch versionBits {
        case 3: sampleRate = mpeg1SampleRates[sampleRateIndex]
        case 2: sampleRate = mpeg2SampleRates[sampleRateIndex]
        case 0: sampleRate = mpeg25SampleRates[sampleRateIndex]
        default: return nil
        }

        let coeff = mpeg1 ? 144 : 72
        let length = (coeff * kbps * 1000) / sampleRate + padding
        return length >= 4 ? length : nil
    }
}
