#!/usr/bin/env python3
"""alac_corpus.py — the bit-exactness corpus for the ALAC decoder.

§14.2: evidence is a number, the sentence that says how it was obtained, and
a command that produces it again. This script is that command's first half:
it writes deterministic PCM, encodes it with macOS's CoreAudio through
afconvert, decodes each file back with afconvert, and checks that what came
back is what went in — so the reference the C suite compares against is
CoreAudio's own decode, not our belief about the files.

The second half is tests/host/audio/test_alac.c, which decodes every corpus
file with den_alac and compares against the reference byte for byte.

The exact commands, recorded here because §14.2 requires the command and not
a description of it:

    afconvert -f m4af -d alac <in.wav> <name>.m4a
    afconvert -f WAVE -d LEI16 <name>.m4a <name>.ref.wav

The encoder writes the ALAC frame length 4,096 into the cookie. It has no
option to change it: `-d 'alac#2048'` is refused by CoreAudio ('fmt?'), the
private AudioConverter frame-size property is not settable through
afconvert's `-u`, and ffmpeg's ALAC encoder also writes 4,096. So the corpus
covers the full 4,096-sample frame and several PARTIAL final frames (2205,
2833, 640, ...), not a second configured block size. That is a fact about the
tools available, not a weakened claim about the decoder.

What the corpus covers, and why each file earns its place:

    full frame        a 4,096-sample track, so the last frame is full and the
                      frame header's hassize bit is clear.
    partial frame     several durations that are not a multiple of 4,096, so
                      the final frame's own sample count is the gapless
                      mechanism of §11.8 and the output is never padded.
    mono              the mono path, which duplicates its sample to both
                      output channels.
    stereo            both interlacing modes: CoreAudio chooses the weighted
                      one on correlated material and the plain one on the
                      rest, and the C suite counts both.
    silence           the zero-run branch of the Rice decoder.
    noise             incompressible material, which CoreAudio writes as
                      uncompressed frames; the C suite counts those too.
    rate              one 48 kHz file, because §11.5 plays it natively.
    reference depths  one 24-bit and one 3-channel file, both refused with
                      their own named error because §11.6 and the header's
                      scope are 16-bit and at most two channels.

Standard library only, per §13.13. Deterministic: the noise is an LCG, the
tones are math.sin on a fixed grid, and no clock or random module appears.
The PCM generators and the WAV reader/writer are flac_corpus.py's, imported
rather than copied, so the two lossless corpora cannot drift apart.

Usage: alac_corpus.py <output-dir> [afconvert]
"""

import os
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from flac_corpus import noise, silence, sine_tone, wav_samples, write_wav

AFCONVERT = "/usr/bin/afconvert"


def afconvert(cli, args):
    result = subprocess.run([cli] + args, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE)
    if result.returncode != 0:
        sys.stderr.write("afconvert failed: %s\n  %s\n" %
                         (" ".join(args),
                          result.stderr.decode("utf-8", "replace").strip()))
        sys.exit(1)


def be32(raw, pos):
    return struct.unpack(">I", raw[pos:pos + 4])[0]


def atom_walk(raw, start, end, found, depth=0):
    """Records the boxes the corpus cares about. No recursion limit games:
    the .m4a trees afconvert writes are five deep and this is host tooling."""
    if depth > 12:
        return
    pos = start
    while pos + 8 <= end:
        size = be32(raw, pos)
        kind = raw[pos + 4:pos + 8]
        header = 8
        if size == 1:
            size = struct.unpack(">Q", raw[pos + 8:pos + 16])[0]
            header = 16
        elif size == 0:
            size = end - pos
        if size < header or pos + size > end:
            return
        found.setdefault(kind, []).append((pos, size, header))
        body = pos + header
        if kind in (b"moov", b"trak", b"mdia", b"minf", b"stbl"):
            atom_walk(raw, body, pos + size, found, depth + 1)
        elif kind == b"stsd":
            atom_walk(raw, body + 8, pos + size, found, depth + 1)
        elif kind == b"alac" and size > 36:
            atom_walk(raw, body + 28, pos + size, found, depth + 1)
        pos += size


def itunsmpb_valid(raw):
    """The gapless record's valid sample count, or None when the tag is
    absent. CoreAudio writes it whenever it pads the last packet."""
    marker = raw.find(b"iTunSMPB")
    if marker < 0:
        return None
    data = raw.find(b"data", marker)
    if data < 0:
        return None
    text = raw[data + 12:data + 12 + 160].split(b"\x00")[0]
    fields = text.decode("ascii", "replace").split()
    if len(fields) < 4:
        return None
    try:
        return int(fields[3], 16)
    except ValueError:
        return None


def inspect_m4a(path):
    """Returns the facts the corpus needs to prove it measured what it says:
    the cookie, the table sizes, the layout, and which frame is partial."""
    raw = open(path, "rb").read()
    found = {}
    atom_walk(raw, 0, len(raw), found)
    moov = found.get(b"moov")
    mdat = found.get(b"mdat")
    alac = found.get(b"alac")
    stsz = found.get(b"stsz")
    stts = found.get(b"stts")
    stsc = found.get(b"stsc")
    if not (moov and mdat and alac and stsz and stts and stsc):
        raise SystemExit("alac corpus: %s lacks a box the inspect needs" %
                         path)
    cookie_at = [at for at, size, _ in alac if size == 36][0] + 8
    frame_length = be32(raw, cookie_at + 4)
    bit_depth = raw[cookie_at + 9]
    channels = raw[cookie_at + 13]
    sample_rate = be32(raw, cookie_at + 24)

    stsz_at = stsz[0][0]
    sample_size = be32(raw, stsz_at + 12)
    sample_count = be32(raw, stsz_at + 16)
    if sample_size:
        sizes = [sample_size] * sample_count
    else:
        sizes = [be32(raw, stsz_at + 20 + 4 * i)
                 for i in range(sample_count)]

    stts_at = stts[0][0]
    stts_count = be32(raw, stts_at + 12)
    durations = []
    for i in range(stts_count):
        count = be32(raw, stts_at + 16 + 8 * i)
        duration = be32(raw, stts_at + 20 + 8 * i)
        durations.extend([duration] * count)
    total = sum(durations)

    return {
        "valid": itunsmpb_valid(raw),
        "layout": "optimized" if moov[0][0] < mdat[0][0] else "mdat-first",
        "frame_length": frame_length,
        "bit_depth": bit_depth,
        "channels": channels,
        "rate": sample_rate,
        "packets": sample_count,
        "last_samples": durations[-1] if durations else 0,
        "total": total,
        "bytes": sum(sizes),
    }


# name, channels, bits, seconds, generator, expectation
# The expectation is "exact" or the named refusal the C suite must see.
FILES = [
    ("silence_stereo", 2, 16, 0.25, lambda n, c: silence(n, c), "exact"),
    ("silence_mono", 1, 16, 0.20, lambda n, c: silence(n, c), "exact"),
    ("tone_stereo", 2, 16, 0.50,
     lambda n, c: sine_tone(n, c, [[440.0, 443.0], [550.0, 553.0]],
                            [[9000.0, 6000.0], [8000.0, 7000.0]]), "exact"),
    ("tone_mono", 1, 16, 0.40,
     lambda n, c: sine_tone(n, c, [[330.0, 661.0, 991.5]],
                            [[9000.0, 6000.0, 3000.0]]), "exact"),
    ("noise_stereo", 2, 16, 0.20, lambda n, c: noise(n, c), "exact"),
    ("correlated_stereo", 2, 16, 0.40,
     lambda n, c: correlated(n), "exact"),
    ("rate48k_stereo", 2, 16, 0.30,
     lambda n, c: sine_tone(n, c, [[440.0], [442.0]], [[9000.0], [8500.0]]),
     "exact"),
    ("short_partial", 2, 16, 0.05,
     lambda n, c: sine_tone(n, c, [[440.0], [442.0]], [[9000.0], [8500.0]]),
     "exact"),
    ("one_full", 2, 16, 4096.0 / 44100.0,
     lambda n, c: sine_tone(n, c, [[440.0], [442.0]], [[9000.0], [8500.0]]),
     "exact"),
    ("long_stereo", 2, 16, 1.00,
     lambda n, c: sine_tone(n, c, [[220.0, 441.0], [221.0, 442.0]],
                            [[7000.0, 5000.0], [6500.0, 4500.0]]), "exact"),
    # --- the refusals: outside the header's scope, §11.3's sync-time call ---
    ("refuse_24bit", 2, 24, 0.20,
     lambda n, c: [max(-8388608, min(8388607, v * 256))
                   for v in noise(n, c, seed=91)], "refuse_depth"),
    ("refuse_3ch", 3, 16, 0.20,
     lambda n, c: sine_tone(n, c, [[440.0], [442.0], [444.0]],
                            [[9000.0], [8500.0], [8000.0]]),
     "refuse_channels"),
]


def correlated(count):
    """Left, and right as a slightly noised copy: the encoder's weighted
    interlacing pays off, and the C suite counts the frames that use it."""
    left = sine_tone(count, 1, [[440.0, 880.5, 1321.0]],
                     [[8000.0, 5000.0, 3000.0]])
    out = []
    state = 999
    for i in range(count):
        state = (state * 1103515245 + 12345) & 0x7fffffff
        right = left[i] + ((state >> 20) - 500)
        out.append(left[i])
        out.append(max(-32768, min(32767, right)))
    return out


def main():
    if len(sys.argv) < 2:
        sys.stderr.write("usage: alac_corpus.py <output-dir> [afconvert]\n")
        return 1
    outdir = sys.argv[1]
    cli = sys.argv[2] if len(sys.argv) > 2 else AFCONVERT
    if not os.path.exists(cli):
        sys.stderr.write("alac corpus: no afconvert at %s\n" % cli)
        return 1
    os.makedirs(outdir, exist_ok=True)

    manifest = []
    exact_files = 0
    partial_files = 0
    full_last_files = 0
    mono_files = 0
    stereo_files = 0
    silence_files = 0
    refused = 0

    for name, channels, bits, seconds, gen, expect in FILES:
        rate = 48000 if name == "rate48k_stereo" else 44100
        count = int(rate * seconds)
        wav_in = os.path.join(outdir, name + ".in.wav")
        m4a = os.path.join(outdir, name + ".m4a")
        ref = os.path.join(outdir, name + ".ref.wav")

        samples = gen(count, channels)
        write_wav(wav_in, channels, rate, bits, samples)
        afconvert(cli, ["-f", "m4af", "-d", "alac", wav_in, m4a])
        afconvert(cli, ["-f", "WAVE", "-d", "LEI16", m4a, ref])

        info = inspect_m4a(m4a)
        if info["layout"] != "optimized":
            sys.stderr.write("alac corpus: %s is mdat-first; the decoder's "
                             "scope is the optimized layout\n" % name)
            return 1
        if info["frame_length"] != 4096:
            sys.stderr.write("alac corpus: %s frame length %d\n" %
                             (name, info["frame_length"]))
            return 1

        if expect == "exact":
            back = wav_samples(ref, 16, channels)
            if back != samples:
                sys.stderr.write("alac corpus: %s did not round-trip\n" % name)
                return 1
            if info["bit_depth"] != 16 or info["channels"] != channels:
                sys.stderr.write("alac corpus: %s cookie is %d-bit/%dch\n" %
                                 (name, info["bit_depth"], info["channels"]))
                return 1
            exact_files += 1
            if channels == 1:
                mono_files += 1
            else:
                stereo_files += 1
            if name.startswith("silence"):
                silence_files += 1
            if info["last_samples"] == info["frame_length"]:
                full_last_files += 1
            else:
                partial_files += 1
            print("  %-18s %d packets, last %d/%d samples, stts %d, "
                  "valid %s, %d bytes"
                  % (name, info["packets"], info["last_samples"],
                     info["frame_length"], info["total"],
                     info["valid"] if info["valid"] is not None else "none",
                     info["bytes"]))
            if info["valid"] is not None and info["valid"] != len(samples) // channels:
                sys.stderr.write("alac corpus: %s valid %d, input %d\n" %
                                 (name, info["valid"], len(samples) // channels))
                return 1
        else:
            wanted_depth = 24 if expect == "refuse_depth" else 16
            wanted_channels = 3 if expect == "refuse_channels" else 2
            if (info["bit_depth"] != wanted_depth or
                    info["channels"] != wanted_channels):
                sys.stderr.write(
                    "alac corpus: %s cookie is %d-bit/%dch, wanted %d/%d\n" %
                    (name, info["bit_depth"], info["channels"],
                     wanted_depth, wanted_channels))
                return 1
            refused += 1
            print("  %-18s %d-bit/%dch, refused by scope" %
                  (name, info["bit_depth"], info["channels"]))

        manifest.append("%s %d %s" % (name, channels, expect))
        os.unlink(wav_in)

    missing = []
    if exact_files == 0:
        missing.append("an exact file")
    if mono_files == 0:
        missing.append("a mono file")
    if stereo_files == 0:
        missing.append("a stereo file")
    if silence_files == 0:
        missing.append("a silence file")
    if partial_files == 0:
        missing.append("a partial final frame")
    if full_last_files == 0:
        missing.append("a full final frame")
    if refused < 2:
        missing.append("both named refusals")
    if missing:
        sys.stderr.write("alac corpus: coverage not exercised: %s\n" %
                         ", ".join(missing))
        return 1

    with open(os.path.join(outdir, "manifest.txt"), "w") as handle:
        handle.write("\n".join(manifest) + "\n")
    print("alac corpus: %d exact, %d partial last frames, %d full last "
          "frames, %d refused, mono %d, stereo %d, silence %d" %
          (exact_files, partial_files, full_last_files, refused, mono_files,
           stereo_files, silence_files))
    return 0


if __name__ == "__main__":
    sys.exit(main())
