#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""gen_audio_seeds.py <out_dir> -- deterministic audio fuzz seeds, pure Python.

Writes one directory per decoder under <out_dir>:

    wav/  aiff/  flac/  alac/  m4a/  mp3/  aac/

Nothing here shells out to ffmpeg, flac, lame or afconvert: every seed is
assembled from bytes, so the generator works on any host with Python 3 and the
same <out_dir> always receives the same files. The seeds are deliberately
minimal: a valid header, one or two small units, and nothing else, so a
mutation lands in a structure instead of a payload of noise.

The FLAC seeds carry real CRC-8/CRC-16 and a constant/verbatim subframe, so
the decoder accepts them and produces samples. The ALAC seed is an .m4a with
an `alac` cookie and one uncompressed (isnotcompressed) frame, so the harness
reaches frame decoding and seek. MP3 and AAC seeds are well-formed headers
with a small payload: enough to enter the decoder, not a claim to a clean
decode.
"""

import os
import struct
import sys


# --- byte helpers ---------------------------------------------------------

def u16le(n):
    return struct.pack("<H", n & 0xFFFF)


def u32le(n):
    return struct.pack("<I", n & 0xFFFFFFFF)


def u16be(n):
    return struct.pack(">H", n & 0xFFFF)


def u32be(n):
    return struct.pack(">I", n & 0xFFFFFFFF)


def atom(kind, payload):
    return u32be(len(payload) + 8) + kind + payload


def full_atom(kind, version, flags, payload):
    return atom(kind, struct.pack(">I", ((version & 0xFF) << 24) | flags) +
                payload)


class BitWriter:
    """Most-significant-bit-first, the order every audio bitstream here uses."""

    def __init__(self):
        self.bits = []

    def put(self, value, width):
        for shift in range(width - 1, -1, -1):
            self.bits.append((value >> shift) & 1)

    def bit_length(self):
        return len(self.bits)

    def bytes(self):
        out = bytearray()
        for start in range(0, len(self.bits), 8):
            piece = self.bits[start:start + 8]
            value = 0
            for bit in piece:
                value = (value << 1) | bit
            value <<= 8 - len(piece)
            out.append(value)
        return bytes(out)


# --- WAV ------------------------------------------------------------------

def pcm16(frames, channels, step=37):
    out = bytearray()
    for i in range(frames):
        for c in range(channels):
            sample = ((i * step + c * 111) % 2000) - 1000
            out += struct.pack("<h", sample)
    return bytes(out)


def wav_file(rate, channels, frames, extra_chunks=b""):
    block_align = channels * 2
    data = pcm16(frames, channels)
    fmt = struct.pack("<HHIIHH", 1, channels, rate, rate * block_align,
                      block_align, 16)
    chunks = b"fmt " + u32le(len(fmt)) + fmt + extra_chunks
    chunks += b"data" + u32le(len(data)) + data
    if len(data) % 2:
        chunks += b"\x00"
    body = b"WAVE" + chunks
    return b"RIFF" + u32le(len(body)) + body


def wav_seeds():
    odd_list = b"LIST" + u32le(5) + b"INFOx" + b"\x00"  # odd body + pad
    unknown = b"JUNK" + u32le(6) + b"abcdef"
    return {
        "stereo_44100.wav": wav_file(44100, 2, 64),
        "mono_32000_extra.wav": wav_file(32000, 1, 33, unknown + odd_list),
    }


# --- AIFF -----------------------------------------------------------------

def extended80(value):
    """The 80-bit IEEE extended form of a positive integer, without floats."""
    if value == 0:
        return b"\x00" * 10
    exponent = value.bit_length() - 1
    mantissa = value << (63 - exponent)
    return u16be(exponent + 16383) + struct.pack(">Q", mantissa)


def pcm16be(frames, channels):
    out = bytearray()
    for i in range(frames):
        for c in range(channels):
            sample = ((i * 53 + c * 211) % 2000) - 1000
            out += struct.pack(">h", sample)
    return bytes(out)


def aiff_file(rate, channels, frames, extra_chunks=b""):
    data = pcm16be(frames, channels)
    comm = struct.pack(">HI", channels, frames) + u16be(16) + extended80(rate)
    ssnd = u32be(0) + u32be(0) + data
    chunks = b"COMM" + u32be(len(comm)) + comm + extra_chunks
    chunks += b"SSND" + u32be(len(ssnd)) + ssnd
    if len(ssnd) % 2:
        chunks += b"\x00"
    body = b"AIFF" + chunks
    return b"FORM" + u32be(len(body)) + body


def aiff_seeds():
    anno = b"ANNO" + u32be(11) + b"hello world" + b"\x00"  # odd body + pad
    return {
        "stereo_44100.aiff": aiff_file(44100, 2, 64),
        "mono_32000_anno.aiff": aiff_file(32000, 1, 33, anno),
    }


# --- FLAC -----------------------------------------------------------------

def crc8(data):
    crc = 0
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


def crc16(data):
    crc = 0
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x8005) & 0xFFFF if crc & 0x8000 \
                else (crc << 1) & 0xFFFF
    return crc


def flac_streaminfo(rate, channels, bps, total, block, frame_len):
    packed = (rate << 44) | ((channels - 1) << 41) | ((bps - 1) << 36) | total
    body = u16be(block) + u16be(block)
    body += frame_len.to_bytes(3, "big") * 2
    body += packed.to_bytes(8, "big")
    body += b"\x00" * 16  # MD5 of the unencoded audio; zero is "unknown"
    return b"\x80" + len(body).to_bytes(3, "big") + body


def flac_frame(samples, subframe):
    header = bytearray()
    header += b"\xFF\xF8"           # sync, fixed blocking strategy
    header += bytes([0x69])        # block-size code 6, sample rate code 9
    header += bytes([0x08])        # mono, 16-bit samples
    header += b"\x00"              # frame number 0
    header += bytes([samples - 1])  # 8-bit block size minus one
    header += bytes([crc8(header)])
    frame = bytes(header) + subframe
    return frame + struct.pack(">H", crc16(frame))


def flac_seeds():
    samples = 16

    constant = BitWriter()
    constant.put(0, 1)     # zero padding
    constant.put(0, 6)     # subframe type 0: constant
    constant.put(0, 1)     # no wasted bits
    constant.put(0x1234, 16)
    constant_sub = constant.bytes()

    verbatim = BitWriter()
    verbatim.put(0, 1)
    verbatim.put(1, 6)     # subframe type 1: verbatim
    verbatim.put(0, 1)
    for i in range(samples):
        verbatim.put((i * 1013) & 0xFFFF, 16)
    verbatim_sub = verbatim.bytes()

    seeds = {}
    for name, sub in (("constant_44100_mono.flac", constant_sub),
                      ("verbatim_44100_mono.flac", verbatim_sub)):
        frame = flac_frame(samples, sub)
        info = flac_streaminfo(44100, 1, 16, samples, samples, len(frame))
        seeds[name] = b"fLaC" + info + frame
    return seeds


# --- MPEG-4 audio container -----------------------------------------------

UNIT_MATRIX = (u32be(0x00010000) + u32be(0) + u32be(0) +
               u32be(0) + u32be(0x00010000) + u32be(0) +
               u32be(0) + u32be(0) + u32be(0x40000000))


def m4a_moov(entry, packets, rate, channels, frame_len, chunk_offset,
             smpb_text=None):
    packet_total = sum(len(p) for p in packets)
    samples = frame_len * len(packets)

    stsd = full_atom(b"stsd", 0, 0, u32be(1) + entry)
    stts = full_atom(b"stts", 0, 0,
                     u32be(1) + u32be(len(packets)) + u32be(frame_len))
    stsc = full_atom(b"stsc", 0, 0,
                     u32be(1) + u32be(1) + u32be(len(packets)) + u32be(1))
    stsz = full_atom(b"stsz", 0, 0,
                     u32be(0) + u32be(len(packets)) +
                     b"".join(u32be(len(p)) for p in packets))
    stco = full_atom(b"stco", 0, 0, u32be(1) + u32be(chunk_offset))
    stbl = atom(b"stbl", stsd + stts + stsc + stco + stsz)

    mdhd = full_atom(b"mdhd", 0, 0,
                     u32be(0) + u32be(0) + u32be(rate) + u32be(samples) +
                     u16be(0x55C4) + u16be(0))
    hdlr = full_atom(b"hdlr", 0, 0,
                     u32be(0) + b"soun" + b"\x00" * 12 + b"Sound\x00")
    smhd = full_atom(b"smhd", 0, 0, u16be(0) + u16be(0))
    minf = atom(b"minf", smhd + stbl)
    mdia = atom(b"mdia", mdhd + hdlr + minf)

    tkhd = full_atom(b"tkhd", 0, 7,
                     u32be(0) + u32be(0) + u32be(1) + u32be(0) +
                     u32be(samples) + b"\x00" * 8 +
                     u16be(0) + u16be(0) + u16be(0) + u16be(0) +
                     UNIT_MATRIX + u32be(0) + u32be(0))
    trak = atom(b"trak", tkhd + mdia)

    mvhd = full_atom(b"mvhd", 0, 0,
                     u32be(0) + u32be(0) + u32be(rate) + u32be(samples) +
                     u32be(0x00010000) + u16be(0x0100) + u16be(0) +
                     b"\x00" * 8 + UNIT_MATRIX + b"\x00" * 24 + u32be(2))

    udta = b""
    if smpb_text is not None:
        name = atom(b"name", b"\x00\x00\x00\x00" + b"iTunSMPB")
        data = atom(b"data", b"\x00\x00\x00\x01" + b"\x00\x00\x00\x00" +
                    smpb_text.encode("ascii"))
        ilst = atom(b"ilst", name + data)
        meta = full_atom(b"meta", 0, 0, u32be(0) + ilst)
        udta = atom(b"udta", meta)

    return atom(b"moov", mvhd + trak + udta)


def build_m4a(entry, packets, rate, channels, frame_len, smpb_text=None):
    ftyp = atom(b"ftyp", b"M4A " + u32be(0) + b"M4A mp42isom")
    moov = m4a_moov(entry, packets, rate, channels, frame_len, 0, smpb_text)
    offset = len(ftyp) + len(moov) + 8  # the mdat header sits between them
    moov = m4a_moov(entry, packets, rate, channels, frame_len, offset,
                    smpb_text)
    return ftyp + moov + atom(b"mdat", b"".join(packets))


def alac_entry(rate, channels, frame_len):
    # The 28-byte cookie den_alac_cookie() reads: 4 version/flags bytes, then
    # the 24-byte ALACSpecificConfig fields at their upstream offsets.
    cookie = u32be(0) + u32be(frame_len) + bytes([0, 16, 40, 10, 14,
                                                 channels]) + \
        u16be(255) + u32be(4096) + u32be(0) + u32be(rate)
    assert len(cookie) == 28
    inner = atom(b"alac", cookie)  # size 36: the cookie path of the walk
    fields = b"\x00" * 6 + u16be(1) + u16be(0) + u16be(0) + u32be(0) + \
        u16be(channels) + u16be(16) + u16be(0) + u16be(0) + \
        u32be(rate << 16)
    assert len(fields) == 28
    return atom(b"alac", fields + inner)


def aac_entry(rate, channels, asc):
    dcd_payload = bytes([0x40, 0x15]) + b"\x00\x18\x00" + u32be(0) + u32be(0)
    dsi = bytes([0x05, len(asc)]) + asc
    dcd = bytes([0x04, len(dcd_payload) + len(dsi)]) + dcd_payload + dsi
    es = bytes([0x03, 3 + len(dcd)]) + u16be(1) + b"\x00" + dcd
    esds = atom(b"esds", b"\x00\x00\x00\x00" + es)
    fields = b"\x00" * 6 + u16be(1) + u16be(0) + u16be(0) + u32be(0) + \
        u16be(channels) + u16be(16) + u16be(0) + u16be(0) + \
        u32be(rate << 16)
    assert len(fields) == 28
    return atom(b"mp4a", fields + esds)


# --- ALAC -----------------------------------------------------------------

def alac_frame(samples, channels, values):
    """One uncompressed ALAC frame, padded to the byte count the decoder's
    own reader arithmetic reports, so stsz and `used` agree."""
    writer = BitWriter()
    writer.put(0 if channels == 1 else 1, 3)  # channel element
    writer.put(0, 4)                          # element/instance, unused
    writer.put(0, 12)                         # unused
    writer.put(0, 1)                          # no explicit size: cookie's
    writer.put(0, 2)                          # no uncompressed low bytes
    writer.put(1, 1)                          # isnotcompressed
    for left, right in values:
        writer.put(left & 0xFFFF, 16)
        if channels == 2:
            writer.put(right & 0xFFFF, 16)
    bits = writer.bit_length()
    used = (bits >> 3) + (2 if (bits & 7) > 5 else 1)
    packet = writer.bytes()
    return packet + b"\x00" * (used - len(packet))


def alac_seeds():
    samples = 16
    values = [((i * 256) - 1000, 1000 - (i * 128)) for i in range(samples)]
    packet = alac_frame(samples, 2, values)
    entry = alac_entry(44100, 2, samples)
    smpb = " 00000000 00000800 00000200 00000010"
    return {
        "uncompressed_stereo.m4a": build_m4a(entry, [packet], 44100, 2,
                                            samples, smpb),
    }


# --- M4A ------------------------------------------------------------------

def m4a_seeds():
    aac_packet = aac_raw_block()
    return {
        "alac_min.m4a": alac_seeds()["uncompressed_stereo.m4a"],
        "aac_min.m4a": build_m4a(aac_entry(44100, 2, b"\x12\x10"),
                                [aac_packet], 44100, 2, 1024),
    }


# --- MP3 ------------------------------------------------------------------

MP3_BITRATES = [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256,
                320]


def mp3_header(bitrate_index, sample_rate_index, padding, mono):
    return bytes([0xFF, 0xFB,
                  (bitrate_index << 4) | (sample_rate_index << 2) |
                  (padding << 1),
                  0xC0 if mono else 0x00])


def mp3_frame_len(bitrate_index, sample_rate_index, padding):
    bitrate = MP3_BITRATES[bitrate_index] * 1000
    rates = [44100, 48000, 32000]
    return (144 * bitrate) // rates[sample_rate_index] + padding


def mp3_seeds():
    bitrate_index = 9   # 128 kbit/s
    rate_index = 0      # 44.1 kHz
    header = mp3_header(bitrate_index, rate_index, 0, mono=False)
    frame_len = mp3_frame_len(bitrate_index, rate_index, 0)

    audio = bytearray(frame_len)
    audio[0:4] = mp3_header(bitrate_index, rate_index, 0, mono=False)
    # side info and main data stay zero: part2_3_length 0 everywhere is the
    # silent frame libmad decodes without spectral data.

    xing = bytearray(frame_len)
    xing[0:4] = header
    tag = 4 + 32  # MPEG-1 stereo side info
    xing[tag:tag + 4] = b"Xing"
    xing[tag + 4:tag + 8] = u32be(0x03)          # frame count + byte count
    xing[tag + 8:tag + 12] = u32be(2)             # header frame + audio frame
    xing[tag + 12:tag + 16] = u32be(frame_len * 2)
    lame = tag + 16
    xing[lame:lame + 9] = b"LAME3.100"
    delay, padding = 576, 1000
    xing[lame + 21] = (delay >> 4) & 0xFF
    xing[lame + 22] = ((delay & 0x0F) << 4) | ((padding >> 8) & 0x0F)
    xing[lame + 23] = padding & 0xFF

    id3 = b"ID3\x04\x00\x00" + b"\x00\x00\x00\x00"  # empty ID3v2.4 tag
    return {"id3_xing_lame.mp3": id3 + bytes(xing) + bytes(audio)}


# --- AAC ------------------------------------------------------------------

def aac_raw_block():
    """A minimal AAC-LC raw_data_block: one SCE with max_sfb 0 (silence),
    then END. Four bytes."""
    writer = BitWriter()
    writer.put(0, 3)   # id_syn_ele: SCE
    writer.put(0, 4)   # element_instance_tag
    writer.put(0, 8)   # global_gain
    writer.put(0, 1)   # ics_reserved_bit
    writer.put(0, 2)   # window_sequence: ONLY_LONG_SEQUENCE
    writer.put(0, 1)   # window_shape
    writer.put(0, 6)   # max_sfb: no section, scalefactor or spectral data
    writer.put(0, 1)   # predictor_data_present (LC)
    writer.put(0, 1)   # pulse_data_present
    writer.put(0, 1)   # tns_data_present
    writer.put(0, 1)   # gain_control_data_present
    writer.put(7, 3)   # id_syn_ele: END
    return writer.bytes()


def adts_frame(raw, profile=1, rate_index=4, channels=2):
    length = 7 + len(raw)
    header = bytes([0xFF, 0xF1,
                    (profile << 6) | (rate_index << 2) | ((channels >> 2) &
                                                         1),
                    ((channels & 3) << 6) | ((length >> 11) & 3),
                    (length >> 3) & 0xFF,
                    ((length & 7) << 5) | 0x1F,
                    0xFC])
    return header + raw


def aac_seeds():
    raw = aac_raw_block()
    return {
        "adts_lc_44100.aac": adts_frame(raw),
        "m4a_lc_44100.m4a": build_m4a(aac_entry(44100, 2, b"\x12\x10"),
                                     [raw], 44100, 2, 1024),
    }


# --- main -----------------------------------------------------------------

GROUPS = (
    ("wav", wav_seeds),
    ("aiff", aiff_seeds),
    ("flac", flac_seeds),
    ("alac", alac_seeds),
    ("m4a", m4a_seeds),
    ("mp3", mp3_seeds),
    ("aac", aac_seeds),
)


def main(argv):
    if len(argv) != 2:
        sys.stderr.write("usage: %s <out_dir>\n" % argv[0])
        return 2
    root = argv[1]
    written = 0
    for group, maker in GROUPS:
        directory = os.path.join(root, group)
        os.makedirs(directory, exist_ok=True)
        for name, data in maker().items():
            path = os.path.join(directory, name)
            with open(path, "wb") as handle:
                handle.write(data)
            written += 1
    print("gen_audio_seeds: %d seeds under %s" % (written, root))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
