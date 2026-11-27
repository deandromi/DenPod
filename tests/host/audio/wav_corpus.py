#!/usr/bin/env python3
"""wav_corpus.py — the bit-exactness corpus for the WAV decoder.

§14.2: evidence is a number, the sentence that says how it was obtained, and
a command that produces it again. For WAV the sentence is unusually direct:
the container holds the samples, so the reference decode is the generator's
own PCM, not another decoder's opinion. This script writes deterministic
PCM, assembles canonical RIFF/WAVE files around it, and then walks each file
back with an independent reader and checks that the payload is byte-identical
to the PCM it started from. The C suite (tests/host/audio/test_wav.c) decodes
the same files with den_wav and compares against the same reference.

The independent reader is the point: it uses the pad-byte rule and finds the
data chunk after the LIST and the unknown chunk, so the corpus is checked
before our decoder is asked about it.

What the corpus covers, and why each file earns its place:

    mono and stereo     both channel paths; mono must be duplicated to both
                        output slots by the decoder.
    rate                44,100 and 48,000 (the two native rates of §11.5) and
                        32,000 (the third clock §11.5 names), each checked
                        against decoder->sample_rate.
    odd-sized chunks    a 13-byte LIST and a 10-byte unknown chunk before fmt,
                        so the pad byte after the odd one is exercised by a
                        file that still decodes exactly.
    odd data size       a data chunk of 101 bytes in 16-bit mono. That is half
                        a sample; the suite expects DEN_WAV_BAD_LENGTH rather
                        than a silently dropped byte.
    truncated           a valid header and a data chunk cut short inside its
                        declared payload. The suite expects
                        DEN_WAV_BAD_TRUNCATED at finish.
    the refusals        WAVE_FORMAT_EXTENSIBLE, IEEE float, A-law, 24-bit,
                        three channels, 96 kHz, data before fmt, a 14-byte fmt
                        and a RIFX file: one file for each named refusal, so
                        every constant in den_wav.h fires in the suite rather
                        than being asserted on paper.

Standard library only, per §13.13. Deterministic: the generators are
flac_corpus.py's (an LCG and math.sin on a fixed grid), imported rather than
copied so the three lossless corpora cannot drift apart.

Usage: wav_corpus.py <output-dir>
"""

import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from flac_corpus import silence, sine_tone

RATE = 44100
EXTENSIBLE = 0xFFFE


def le16(value):
    return struct.pack("<H", value)


def le32(value):
    return struct.pack("<I", value)


def le16_at(raw, pos):
    return struct.unpack("<H", raw[pos:pos + 2])[0]


def le32_at(raw, pos):
    return struct.unpack("<I", raw[pos:pos + 4])[0]


def pcm16(samples):
    """The reference decode: the generator's own samples, little-endian."""
    return struct.pack("<%dh" % len(samples), *samples)


def pcm24(samples):
    return b"".join(struct.pack("<i", v)[:3] for v in samples)


def pad(body):
    return b"\x00" if (len(body) & 1) != 0 else b""


def chunk(ident, body):
    return ident + le32(len(body)) + body + pad(body)


def fmt_chunk(tag, channels, rate, bits, block_align=None, extra=b""):
    if block_align is None:
        block_align = channels * (bits // 8)
    body = (le16(tag) + le16(channels) + le32(rate) +
            le32(rate * block_align) + le16(block_align) + le16(bits) + extra)
    return chunk(b"fmt ", body)


def wav_bytes(chunks):
    body = b"WAVE" + b"".join(chunks)
    return b"RIFF" + le32(len(body)) + body


def extensible_fmt(channels, rate, bits, block_align=None):
    """A 40-byte WAVE_FORMAT_EXTENSIBLE fmt whose subformat is PCM. The
    decoder must refuse it on the tag, not on the subformat."""
    guid = (b"\x01\x00\x00\x00\x00\x00\x10\x00"
            b"\x80\x00\x00\xaa\x00\x38\x9b\x71")
    extra = le16(22) + le16(bits) + le32(3) + guid
    return fmt_chunk(EXTENSIBLE, channels, rate, bits, block_align, extra)


def inspect_wav(raw):
    """An independent walk: chunk ids, sizes, the pad byte and the payload.
    Returns (fmt body, data body, [skipped ids])."""
    if raw[0:4] != b"RIFF" or raw[8:12] != b"WAVE":
        raise AssertionError("not a RIFF/WAVE file")
    pos = 12
    fmt = None
    data = None
    skipped = []
    while pos + 8 <= len(raw):
        ident = raw[pos:pos + 4]
        size = le32_at(raw, pos + 4)
        if pos + 8 + size > len(raw):
            raise AssertionError("chunk %r overruns the file" % ident)
        body = raw[pos + 8:pos + 8 + size]
        if ident == b"fmt ":
            fmt = body
        elif ident == b"data":
            data = body
        else:
            skipped.append(ident)
        pos += 8 + size + (size & 1)
    return fmt, data, skipped


def main():
    if len(sys.argv) != 2:
        sys.stderr.write("usage: wav_corpus.py <output-dir>\n")
        return 1
    outdir = sys.argv[1]
    os.makedirs(outdir, exist_ok=True)

    manifest = []
    exact = 0
    refused = 0
    mono = 0
    stereo = 0
    rates = set()
    skipped_chunks = 0
    seen = set()

    def emit(name, raw, channels, rate, skipped, expect, samples=None):
        nonlocal exact, refused, mono, stereo, skipped_chunks
        with open(os.path.join(outdir, name + ".wav"), "wb") as handle:
            handle.write(raw)
        if expect == "exact":
            with open(os.path.join(outdir, name + ".pcm"), "wb") as handle:
                handle.write(pcm16(samples))
            # The reference must be what the container carries, or the corpus
            # is measuring this script rather than the decoder.
            fmt, data, walked = inspect_wav(raw)
            if fmt is None or data is None:
                raise SystemExit("wav corpus: %s lacks fmt or data" % name)
            if data != pcm16(samples):
                raise SystemExit("wav corpus: %s payload differs from PCM" %
                                 name)
            if le16_at(fmt, 0) != 1 or le16_at(fmt, 2) != channels:
                raise SystemExit("wav corpus: %s fmt is not PCM/%dch" %
                                 (name, channels))
            if le32_at(fmt, 4) != rate:
                raise SystemExit("wav corpus: %s fmt rate is %d" %
                                 (name, le32_at(fmt, 4)))
            if len(walked) != skipped:
                raise SystemExit("wav corpus: %s skipped %d chunks, wanted %d"
                                 % (name, len(walked), skipped))
            skipped_chunks += len(walked)
            exact += 1
            if channels == 1:
                mono += 1
            else:
                stereo += 1
            rates.add(rate)
            print("  %-18s %d frames, %d Hz, %d skipped chunk(s), %d bytes"
                  % (name, len(samples) // channels, rate, len(walked),
                     len(raw)))
        else:
            refused += 1
            seen.add(expect)
            print("  %-18s refused by scope (%s)" % (name, expect))
        manifest.append("%s %d %d %d %s" % (name, channels, rate, skipped,
                                            expect))

    # --- exact files -----------------------------------------------------
    for name, channels, rate, seconds, gen, pre in [
            ("tone_mono", 1, RATE, 0.30,
             lambda n, c: sine_tone(n, c, [[330.0, 661.0, 991.5]],
                                    [[9000.0, 6000.0, 3000.0]]), ()),
            ("silence_stereo", 2, RATE, 0.25,
             lambda n, c: silence(n, c), ()),
            ("tone_stereo_48k", 2, 48000, 0.30,
             lambda n, c: sine_tone(n, c, [[440.0], [442.0]],
                                    [[9000.0], [8500.0]]), ()),
            ("tone_32k_mono", 1, 32000, 0.25,
             lambda n, c: sine_tone(n, c, [[440.0, 880.0]],
                                    [[8000.0, 4000.0]]), ()),
    ]:
        count = int(rate * seconds)
        samples = gen(count, channels)
        chunks = list(pre)
        chunks.append(fmt_chunk(1, channels, rate, 16))
        chunks.append(chunk(b"data", pcm16(samples)))
        emit(name, wav_bytes(chunks), channels, rate, len(pre), "exact",
             samples)

    # The odd-sized LIST (13 bytes, so a pad follows) and the 10-byte unknown
    # chunk are the walk's own test: the samples after them are still exact.
    channels = 2
    samples = sine_tone(int(RATE * 0.20), channels,
                        [[220.0, 441.0], [221.0, 442.0]],
                        [[8000.0, 5000.0], [7500.0, 4500.0]])
    pre = [chunk(b"LIST", b"INFO" + b"ICMT" + b"w" * 5),
           chunk(b"JUNK", b"0123456789")]
    chunks = pre + [fmt_chunk(1, channels, RATE, 16),
                    chunk(b"data", pcm16(samples))]
    emit("pad_and_list", wav_bytes(chunks), channels, RATE, len(pre), "exact",
         samples)

    # --- refusals: one file per named constant in den_wav.h --------------
    channels = 2
    samples = sine_tone(int(RATE * 0.05), channels, [[440.0], [442.0]],
                        [[9000.0], [8500.0]])

    emit("refuse_extensible",
         wav_bytes([extensible_fmt(2, 48000, 16),
                    chunk(b"data", pcm16(samples))]),
         2, 48000, 0, "refuse_extensible")

    emit("refuse_float",
         wav_bytes([fmt_chunk(3, 2, RATE, 32),
                    chunk(b"data", b"\x00" * (4 * len(samples)))]),
         2, RATE, 0, "refuse_format")

    emit("refuse_alaw",
         wav_bytes([fmt_chunk(6, 1, RATE, 8),
                    chunk(b"data", b"\x00" * (len(samples) // 2))]),
         1, RATE, 0, "refuse_format")

    emit("refuse_24bit",
         wav_bytes([fmt_chunk(1, 2, RATE, 24),
                    chunk(b"data",
                          pcm24([max(-8388608, min(8388607, v * 256))
                                 for v in samples]))]),
         2, RATE, 0, "refuse_depth")

    emit("refuse_3ch",
         wav_bytes([fmt_chunk(1, 3, RATE, 16),
                    chunk(b"data", pcm16(samples * 3))]),
         3, RATE, 0, "refuse_channels")

    emit("refuse_96k",
         wav_bytes([fmt_chunk(1, 2, 96000, 16),
                    chunk(b"data", pcm16(samples))]),
         2, 96000, 0, "refuse_rate")

    emit("refuse_order",
         wav_bytes([chunk(b"data", pcm16(samples)),
                    fmt_chunk(1, 2, RATE, 16)]),
         2, RATE, 0, "refuse_order")

    short_fmt = (le16(1) + le16(2) + le32(RATE) + le32(176400) + le16(4) +
                 le16(16))[:14]
    emit("refuse_short_fmt",
         wav_bytes([chunk(b"fmt ", short_fmt),
                    chunk(b"data", pcm16(samples))]),
         2, RATE, 0, "refuse_length")

    # A declared data size of 101 in 16-bit mono: half a sample, plus a pad
    # byte so the container itself is well formed.
    odd = b"\x01\x02" * 50 + b"\x03"
    emit("refuse_odd_data",
         wav_bytes([fmt_chunk(1, 1, RATE, 16),
                    chunk(b"data", odd) + b"\x00"]),
         1, RATE, 0, "refuse_length")

    full = wav_bytes([fmt_chunk(1, 2, RATE, 16),
                      chunk(b"data", pcm16(samples))])
    emit("refuse_truncated", full[:44 + 101], 2, RATE, 0, "refuse_truncated")

    emit("refuse_bad", b"RIFX" + le32(4) + b"WAVE", 2, RATE, 0, "refuse_bad")

    required = {"refuse_bad", "refuse_extensible", "refuse_format",
                "refuse_depth", "refuse_channels", "refuse_rate",
                "refuse_order", "refuse_length", "refuse_truncated"}
    missing = sorted(required - seen)
    if missing:
        sys.stderr.write("wav corpus: refusals not exercised: %s\n" %
                         ", ".join(missing))
        return 1
    if exact < 4 or mono == 0 or stereo == 0:
        sys.stderr.write("wav corpus: exact/mono/stereo coverage missing\n")
        return 1
    if rates != {RATE, 48000, 32000}:
        sys.stderr.write("wav corpus: rates are %s\n" % sorted(rates))
        return 1
    if skipped_chunks == 0:
        sys.stderr.write("wav corpus: no chunk was skipped\n")
        return 1

    with open(os.path.join(outdir, "manifest.txt"), "w") as handle:
        handle.write("\n".join(manifest) + "\n")
    print("wav corpus: %d exact, %d refused, mono %d, stereo %d, rates %s, "
          "%d skipped chunks" %
          (exact, refused, mono, stereo, sorted(rates), skipped_chunks))
    return 0


if __name__ == "__main__":
    sys.exit(main())
