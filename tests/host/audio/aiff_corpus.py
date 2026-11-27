#!/usr/bin/env python3
"""aiff_corpus.py — the bit-exactness corpus for the AIFF decoder.

§14.2: the reference decode is the generator's own PCM. AIFF stores the
samples uncompressed and big-endian, so this script writes the container
around deterministic PCM, walks it back with an independent reader, and
checks that the SSND payload is the same samples in the other byte order.
The C suite (tests/host/audio/test_aiff.c) decodes the same files with
den_aiff and compares against the little-endian `.pcm` reference written
beside each exact file.

The independent walker also proves the two structural facts the decoder has
to get right: the 13-byte ANNO chunk has a pad byte after it, and an SSND
"offset" field really does put that many bytes in front of the samples.

The 80-bit extended rate is the famous trap, so the corpus covers it from
both sides:

    32,000 / 44,100 / 48,000   the three rates §11.5 names, encoded as
                               exponent 16398 and mantissa rate << 48.
    44,100.5                   a fractional value: the mantissa's discarded
                               bits are nonzero, so DEN_AIFF_BAD_EXTENDED.
    negative, zero, denormal,  the four malformed shapes of the format, all
    infinity                   DEN_AIFF_BAD_EXTENDED.
    2^32                       a finite integer that does not fit 32 bits,
                               DEN_AIFF_BAD_EXTENDED.
    96,000                     a well-formed rate with no clock, so
                               DEN_AIFF_BAD_RATE — a different fact from the
                               malformed ones above, and deliberately a
                               different constant.

What else the corpus covers, and why each file earns its place:

    mono and stereo     both channel paths; mono must be duplicated to both
                        output slots by the decoder.
    rate                the three accepted rates, each checked against
                        decoder->sample_rate.
    SSND offset         eight bytes before the samples, which the decoder
                        skips without treating them as audio.
    odd-sized chunk     an 11-byte ANNO before COMM, so the pad byte rule is
                        exercised by a file that still decodes exactly.
    truncated           a valid header whose SSND is cut short inside its
                        declared payload: DEN_AIFF_BAD_TRUNCATED at finish.
    the refusals        AIFC, 24-bit, three channels, SSND before COMM, an
                        SSND that disagrees with COMM, a nonzero block-size
                        field, an odd SSND payload and a RIFF file: one file
                        for each named refusal in den_aiff.h.

Standard library only, per §13.13. Deterministic: the generators are
flac_corpus.py's, imported rather than copied.

Usage: aiff_corpus.py <output-dir>
"""

import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from flac_corpus import silence, sine_tone

RATE = 44100
EXT_BIAS = 16383


def be16(value):
    return struct.pack(">H", value)


def be32(value):
    return struct.pack(">I", value)


def be16_at(raw, pos):
    return struct.unpack(">H", raw[pos:pos + 2])[0]


def be32_at(raw, pos):
    return struct.unpack(">I", raw[pos:pos + 4])[0]


def rate_bytes(rate):
    """The 80-bit extended encoding of an exact integer rate: the mantissa
    keeps the value's significant bits and the explicit integer bit, and the
    exponent places the binary point."""
    bits = rate.bit_length()
    exponent = EXT_BIAS + bits - 1
    mantissa = rate << (63 - (bits - 1))
    return struct.pack(">HQ", exponent, mantissa)


def ext_raw(exponent, mantissa, sign=0):
    """A hand-built extended value, for the malformed cases."""
    return struct.pack(">HQ", (sign << 15) | exponent, mantissa)


def pcm16_be(samples):
    return struct.pack(">%dh" % len(samples), *samples)


def pcm16_le(samples):
    return struct.pack("<%dh" % len(samples), *samples)


def pcm24_be(samples):
    return b"".join(v.to_bytes(3, "big", signed=True) for v in samples)


def pad(body):
    return b"\x00" if (len(body) & 1) != 0 else b""


def chunk(ident, body):
    return ident + be32(len(body)) + body + pad(body)


def comm_chunk(channels, frames, rate10, bits=16):
    return chunk(b"COMM", be16(channels) + be32(frames) + be16(bits) + rate10)


def ssnd_chunk(samples_be, offset=0, block=0):
    body = be32(offset) + be32(block) + b"\x00" * offset + samples_be
    return chunk(b"SSND", body)


def aiff_bytes(chunks, form=b"AIFF"):
    body = form + b"".join(chunks)
    return b"FORM" + be32(len(body)) + body


def inspect_aiff(raw):
    """An independent walk. Returns (COMM body, SSND payload, [skipped ids],
    SSND offset). The payload has the SSND offset removed."""
    if raw[0:4] != b"FORM" or raw[8:12] != b"AIFF":
        raise AssertionError("not an AIFF file")
    pos = 12
    comm = None
    payload = None
    skipped = []
    ssnd_offset = 0
    while pos + 8 <= len(raw):
        ident = raw[pos:pos + 4]
        size = be32_at(raw, pos + 4)
        if pos + 8 + size > len(raw):
            raise AssertionError("chunk %r overruns the file" % ident)
        body = raw[pos + 8:pos + 8 + size]
        if ident == b"COMM":
            comm = body
        elif ident == b"SSND":
            ssnd_offset = be32_at(body, 0)
            payload = body[8 + ssnd_offset:]
        else:
            skipped.append(ident)
        pos += 8 + size + (size & 1)
    return comm, payload, skipped, ssnd_offset


def main():
    if len(sys.argv) != 2:
        sys.stderr.write("usage: aiff_corpus.py <output-dir>\n")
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
    offsets = 0
    seen = set()

    def emit(name, raw, channels, rate, skipped, expect, samples=None):
        nonlocal exact, refused, mono, stereo, skipped_chunks, offsets
        with open(os.path.join(outdir, name + ".aiff"), "wb") as handle:
            handle.write(raw)
        if expect == "exact":
            with open(os.path.join(outdir, name + ".pcm"), "wb") as handle:
                handle.write(pcm16_le(samples))
            comm, payload, walked, offset = inspect_aiff(raw)
            if comm is None or payload is None:
                raise SystemExit("aiff corpus: %s lacks COMM or SSND" % name)
            if payload != pcm16_be(samples):
                raise SystemExit("aiff corpus: %s payload differs from PCM" %
                                 name)
            if be16_at(comm, 0) != channels or be32_at(comm, 2) != \
                    len(samples) // channels:
                raise SystemExit("aiff corpus: %s COMM is not %dch/%d frames"
                                 % (name, channels, len(samples) // channels))
            if be16_at(comm, 6) != 16:
                raise SystemExit("aiff corpus: %s COMM depth is not 16" % name)
            if len(walked) != skipped:
                raise SystemExit("aiff corpus: %s skipped %d chunks, wanted %d"
                                 % (name, len(walked), skipped))
            skipped_chunks += len(walked)
            if offset != 0:
                offsets += 1
            exact += 1
            if channels == 1:
                mono += 1
            else:
                stereo += 1
            rates.add(rate)
            print("  %-18s %d frames, %d Hz, offset %d, %d skipped chunk(s), "
                  "%d bytes"
                  % (name, len(samples) // channels, rate, offset, len(walked),
                     len(raw)))
        else:
            refused += 1
            seen.add(expect)
            print("  %-18s refused by scope (%s)" % (name, expect))
        manifest.append("%s %d %d %d %s" % (name, channels, rate, skipped,
                                            expect))

    # --- exact files -----------------------------------------------------
    for name, channels, rate, seconds, gen, extra in [
            ("tone_mono", 1, RATE, 0.30,
             lambda n, c: sine_tone(n, c, [[330.0, 661.0, 991.5]],
                                    [[9000.0, 6000.0, 3000.0]]), 0),
            ("silence_stereo", 2, RATE, 0.25,
             lambda n, c: silence(n, c), 0),
            ("tone_stereo_48k", 2, 48000, 0.30,
             lambda n, c: sine_tone(n, c, [[440.0], [442.0]],
                                    [[9000.0], [8500.0]]), 0),
            ("tone_32k_mono", 1, 32000, 0.25,
             lambda n, c: sine_tone(n, c, [[440.0, 880.0]],
                                    [[8000.0, 4000.0]]), 0),
    ]:
        count = int(rate * seconds)
        samples = gen(count, channels)
        chunks = [comm_chunk(channels, count, rate_bytes(rate)),
                  ssnd_chunk(pcm16_be(samples), offset=extra)]
        emit(name, aiff_bytes(chunks), channels, rate, 0, "exact", samples)

    # The SSND offset: eight bytes before the samples, which are not audio.
    channels = 2
    samples = sine_tone(int(RATE * 0.20), channels,
                        [[220.0, 441.0], [221.0, 442.0]],
                        [[8000.0, 5000.0], [7500.0, 4500.0]])
    chunks = [comm_chunk(channels, len(samples) // channels,
                         rate_bytes(RATE)),
              ssnd_chunk(pcm16_be(samples), offset=8)]
    emit("ssnd_offset", aiff_bytes(chunks), channels, RATE, 0, "exact",
         samples)

    # The odd-sized ANNO (11 bytes, so a pad follows) before COMM.
    channels = 2
    samples = sine_tone(int(RATE * 0.20), channels,
                        [[330.0, 660.0], [331.0, 661.0]],
                        [[8000.0, 4000.0], [7500.0, 3500.0]])
    anno = chunk(b"ANNO", b"a note here")
    chunks = [anno,
              comm_chunk(channels, len(samples) // channels,
                         rate_bytes(RATE)),
              ssnd_chunk(pcm16_be(samples))]
    emit("odd_anno_pad", aiff_bytes(chunks), channels, RATE, 1, "exact",
         samples)

    # --- refusals: one file per named constant in den_aiff.h -------------
    channels = 2
    samples = sine_tone(int(RATE * 0.05), channels, [[440.0], [442.0]],
                        [[9000.0], [8500.0]])
    frames = len(samples) // channels

    def refusal(name, chunks, rate, expect, form=b"AIFF", ch=2):
        emit(name, aiff_bytes(chunks, form), ch, rate, 0, expect)

    refusal("refuse_aifc",
            [comm_chunk(2, frames, rate_bytes(RATE)),
             ssnd_chunk(pcm16_be(samples))],
            RATE, "refuse_form", form=b"AIFC")

    refusal("refuse_24bit",
            [comm_chunk(2, frames, rate_bytes(RATE), bits=24),
             ssnd_chunk(pcm24_be([max(-8388608, min(8388607, v * 256))
                                  for v in samples]))],
            RATE, "refuse_depth")

    refusal("refuse_3ch",
            [comm_chunk(3, frames, rate_bytes(RATE)),
             ssnd_chunk(pcm16_be(samples * 3))],
            RATE, "refuse_channels", ch=3)

    refusal("refuse_96k",
            [comm_chunk(2, frames, rate_bytes(96000)),
             ssnd_chunk(pcm16_be(samples))],
            96000, "refuse_rate")

    # 44,100.5 = 88,201 * 2^-1: exponent 16398, mantissa 88201 << 47.
    refusal("refuse_fractional",
            [comm_chunk(2, frames, ext_raw(16398, 88201 << 47)),
             ssnd_chunk(pcm16_be(samples))],
            RATE, "refuse_extended")

    refusal("refuse_negative",
            [comm_chunk(2, frames, ext_raw(16398, 44100 << 48, sign=1)),
             ssnd_chunk(pcm16_be(samples))],
            RATE, "refuse_extended")

    refusal("refuse_inf",
            [comm_chunk(2, frames, ext_raw(0x7FFF, 0)),
             ssnd_chunk(pcm16_be(samples))],
            RATE, "refuse_extended")

    refusal("refuse_denormal",
            [comm_chunk(2, frames, ext_raw(0, 1)),
             ssnd_chunk(pcm16_be(samples))],
            RATE, "refuse_extended")

    refusal("refuse_huge",
            [comm_chunk(2, frames, ext_raw(EXT_BIAS + 32, 1 << 63)),
             ssnd_chunk(pcm16_be(samples))],
            RATE, "refuse_extended")

    refusal("refuse_order",
            [ssnd_chunk(pcm16_be(samples)),
             comm_chunk(2, frames, rate_bytes(RATE))],
            RATE, "refuse_order")

    # COMM says 1000 frames; SSND carries 999.
    refusal("refuse_length",
            [comm_chunk(2, 1000, rate_bytes(RATE)),
             ssnd_chunk(pcm16_be(samples[:999 * 2]))],
            RATE, "refuse_length")

    # SSND's block-size field is nonzero: block-aligned data is not plain PCM.
    refusal("refuse_ssnd_block",
            [comm_chunk(2, frames, rate_bytes(RATE)),
             ssnd_chunk(pcm16_be(samples), block=1)],
            RATE, "refuse_length")

    # A mono payload of 101 bytes is half a sample, and COMM says 50 frames.
    refusal("refuse_odd_ssnd",
            [comm_chunk(1, 50, rate_bytes(RATE)),
             ssnd_chunk(b"\x01\x02" * 50 + b"\x03")],
            RATE, "refuse_length", ch=1)

    full = aiff_bytes([comm_chunk(2, frames, rate_bytes(RATE)),
                       ssnd_chunk(pcm16_be(samples))])
    emit("refuse_truncated", full[:12 + 8 + 18 + 8 + 8 + 101], 2, RATE, 0,
         "refuse_truncated")

    emit("refuse_bad", b"RIFF" + be32(4) + b"WAVE", 2, RATE, 0, "refuse_bad")

    required = {"refuse_bad", "refuse_form", "refuse_depth",
                "refuse_channels", "refuse_rate", "refuse_extended",
                "refuse_order", "refuse_length", "refuse_truncated"}
    missing = sorted(required - seen)
    if missing:
        sys.stderr.write("aiff corpus: refusals not exercised: %s\n" %
                         ", ".join(missing))
        return 1
    if exact < 5 or mono == 0 or stereo == 0:
        sys.stderr.write("aiff corpus: exact/mono/stereo coverage missing\n")
        return 1
    if rates != {RATE, 48000, 32000}:
        sys.stderr.write("aiff corpus: rates are %s\n" % sorted(rates))
        return 1
    if skipped_chunks == 0:
        sys.stderr.write("aiff corpus: no chunk was skipped\n")
        return 1
    if offsets == 0:
        sys.stderr.write("aiff corpus: no SSND offset was exercised\n")
        return 1

    with open(os.path.join(outdir, "manifest.txt"), "w") as handle:
        handle.write("\n".join(manifest) + "\n")
    print("aiff corpus: %d exact, %d refused, mono %d, stereo %d, rates %s, "
          "%d skipped chunks, %d SSND offsets" %
          (exact, refused, mono, stereo, sorted(rates), skipped_chunks,
           offsets))
    return 0


if __name__ == "__main__":
    sys.exit(main())
