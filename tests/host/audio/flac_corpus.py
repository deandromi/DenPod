#!/usr/bin/env python3
"""flac_corpus.py — the bit-exactness corpus for the FLAC decoder.

§14.2: evidence is a number, the sentence that says how it was obtained, and
a command that produces it again. This script is that command's first half: it
writes deterministic PCM, encodes it with the local flac CLI at the settings
the suite needs, decodes each file back with the same CLI, and checks that
what came back is what went in — so the reference the C suite compares against
is the reference encoder's own round trip, not our belief about the files.

The second half is tests/host/audio/test_flac.c, which decodes every corpus
file with den_flac and compares against the reference byte for byte.

What the corpus covers, and why each file earns its place:

    subframe types   constant (silence and DC), verbatim (incompressible
                     noise), fixed (ramps and tones at -0..-2, which forbid
                     LPC), LPC (smooth tones at -8, orders up to 12).
    block sizes      192, 576, 1152, 2304, 4096 and 4608, exercising the
                     frame header's blocksize codes including the 4608 one
                     this decoder accepts as its ceiling.
    stereo modes     independent, mid-side, left-side, right-side, and the
                     mono paths.
    channel depths   one 8-bit and one 24-bit file, and one 3-channel file:
                     all refused, because §11.3/§11.6 scope the device to
                     16-bit stereo/mono and the sync converts the rest.
    block too large  one 8192 block file: refused (the 4608 cap).
    metadata         seektable, padding (one file with 100000 bytes of it, so
                     the skip runs in slices across windows), and the odd
                     short last frame a real track ends with.

Standard library only, per §13.13. Deterministic: the noise is an LCG, the
tones are math.sin on a fixed grid, and no clock or random module appears.

Usage: flac_corpus.py <output-dir> <flac-cli>
"""

import math
import os
import struct
import subprocess
import sys

RATE = 44100

# Only for the two stereo modes the flac CLI's encoder never writes; every
# reference decode is the flac CLI.
FFMPEG = "/opt/homebrew/bin/ffmpeg"


def lcg(state):
    """One step of the same 31-bit LCG the host suites use."""
    state = (state * 1103515245 + 12345) & 0x7fffffff
    return state


def sine_tone(count, channels, freqs, amps):
    """Smooth, correlated stereo: sums of sines, so LPC predictors pay off
    and the encoder picks LPC subframes at -8."""
    out = []
    for i in range(count):
        for c in range(channels):
            value = 0
            for f, a in zip(freqs[c], amps[c]):
                value += a * math.sin(2.0 * math.pi * f * i / RATE)
            out.append(int(max(-32768, min(32767, value))))
    return out


def ramp(count, channels):
    """Slow ramps: differences are near-constant, so fixed predictors win."""
    out = []
    for i in range(count):
        base = ((i * 37) % 4000) - 2000
        for _ in range(channels):
            out.append(base)
    return out


def noise(count, channels, seed=12345):
    """Full-range 16-bit noise: nothing predicts it, and because the
    residuals are uniform over the whole sample range, rice coding cannot
    beat raw samples either, so the encoder falls back to verbatim
    subframes."""
    out = []
    state = seed
    for _ in range(count * channels):
        state = lcg(state)
        value = (state >> 8) & 0xffff
        out.append(value - 65536 if value >= 32768 else value)
    return out


def silence(count, channels):
    return [0] * (count * channels)


def dc(count, channels, level=1000):
    return [level] * (count * channels)


def scaled_tone(count, channels, shift=8):
    """Every sample a multiple of 256, so the encoder writes wasted-bits
    subframes. The amplitudes stay small enough that the shift keeps the
    samples inside int16."""
    tone = sine_tone(count, channels,
                     [[440.0, 880.0]] * channels, [[60.0, 20.0]] * channels)
    return [v << shift for v in tone]


def correlated_tone(count, channels):
    """Left, and right as a slightly noised copy: the encoder's mid-side and
    left/right-side stereo modes pay off here. (channels is always 2 here;
    the parameter keeps every generator's shape the same.)"""
    left = sine_tone(count, 1, [[440.0, 880.5, 1321.0]],
                     [[8000.0, 5000.0, 3000.0]])
    out = []
    state = 999
    for i in range(count):
        state = lcg(state)
        right = left[i] + ((state >> 20) - 500)
        out.append(left[i])
        out.append(max(-32768, min(32767, right)))
    return out


def write_wav(path, channels, rate, bits, samples):
    """A canonical RIFF/WAVE file: fmt 16, then data. For 24-bit the samples
    arrive as ints and are packed little-endian three bytes at a time."""
    if bits == 24:
        data = b"".join(struct.pack("<i", v)[:3] for v in samples)
    else:
        fmt = "b" if bits == 8 else "h"
        data = struct.pack("<%d%s" % (len(samples), fmt), *samples)
        if bits == 8:
            data = bytes((v + 128) & 0xff for v in samples)  # WAV's unsigned 8-bit
    byte_rate = rate * channels * (bits // 8)
    header = b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVE"
    header += b"fmt " + struct.pack("<IHHIIHH", 16, 1, channels, rate,
                                    byte_rate, channels * (bits // 8), bits)
    header += b"data" + struct.pack("<I", len(data))
    with open(path, "wb") as handle:
        handle.write(header + data)


def wav_samples(path, bits, channels):
    with open(path, "rb") as handle:
        raw = handle.read()
    assert raw[0:4] == b"RIFF" and raw[8:12] == b"WAVE", path
    pos = 12
    while pos + 8 <= len(raw):
        ident = raw[pos:pos + 4]
        size = struct.unpack("<I", raw[pos + 4:pos + 8])[0]
        body = raw[pos + 8:pos + 8 + size]
        if ident == b"data":
            if bits == 16:
                values = struct.unpack("<%dh" % (len(body) // 2), body)
                return list(values)
            if bits == 8:
                return [v - 128 for v in body]
        pos += 8 + size + (size & 1)
    raise AssertionError("no data chunk in %s" % path)


# name, channels, bits, seconds, generator, encoder arguments, expectation
# ("exact" the suite decodes it bit-exact, "refuse" the suite expects
# DEN_FLAC_BAD at init).
FILES = [
    ("silence_stereo", 2, 16, 0.25, lambda n, c: silence(n, c),
     ["-b", "4096"], "exact"),
    ("dc_mono", 1, 16, 0.2, lambda n, c: dc(n, c), ["-b", "4096"], "exact"),
    ("ramp_mono", 1, 16, 0.3, lambda n, c: ramp(n, c),
     ["-0", "-b", "1152"], "exact"),
    ("tone_fixed_stereo", 2, 16, 0.5,
     lambda n, c: sine_tone(n, c, [[440.0, 443.0], [550.0, 553.0]],
                             [[9000.0, 6000.0], [8000.0, 7000.0]]),
     ["-2", "-b", "2304"], "exact"),
    ("tone_mid_side", 2, 16, 0.5, correlated_tone,
     ["--mid-side", "-b", "4096"], "exact"),
    # flac 1.5.0's encoder never chooses left-side or right-side on its own,
    # and the CLI has no switch for them, so those two frames come from
    # ffmpeg's FLAC encoder, which does. The REFERENCE decode for every file
    # — these two included — is still the flac CLI's own `flac -d`, which is
    # the comparison the suite makes.
    ("tone_left_side", 2, 16, 0.4, correlated_tone, ["-ch_mode", "1"], "exact"),
    ("tone_right_side", 2, 16, 0.4, correlated_tone, ["-ch_mode", "2"], "exact"),
    ("noise_verbatim", 2, 16, 0.2, lambda n, c: noise(n, c),
     ["-b", "192"], "exact"),
    ("lpc_stereo", 2, 16, 0.5,
     lambda n, c: sine_tone(n, c,
                            [[220.0, 441.0, 882.5, 1321.0],
                             [221.0, 442.0, 883.0, 1322.0]],
                            [[7000.0, 6000.0, 5000.0, 4000.0],
                             [6500.0, 5500.0, 4500.0, 3500.0]]),
     ["-8", "-b", "4096"], "exact"),
    ("lpc_mono", 1, 16, 0.4,
     lambda n, c: sine_tone(n, c, [[330.0, 661.0, 991.5]],
                             [[9000.0, 6000.0, 3000.0]]),
     ["-8", "-b", "4096"], "exact"),
    ("block_576", 2, 16, 0.3,
     lambda n, c: sine_tone(n, c, [[440.0], [442.0]], [[9000.0], [8500.0]]),
     ["-5", "-b", "576"], "exact"),
    ("block_4608", 2, 16, 0.3,
     lambda n, c: sine_tone(n, c, [[440.0], [442.0]], [[9000.0], [8500.0]]),
     ["-5", "-b", "4608"], "exact"),
    ("wasted_stereo", 2, 16, 0.3, lambda n, c: scaled_tone(n, c),
     ["-5", "-b", "4096"], "exact"),
    ("rate48k_stereo", 2, 16, 0.3,
     lambda n, c: sine_tone(n, c, [[440.0], [442.0]], [[9000.0], [8500.0]]),
     ["-5", "-b", "4096"], "exact"),
    ("short_last", 2, 16, 0.09,
     lambda n, c: sine_tone(n, c, [[440.0], [442.0]], [[9000.0], [8500.0]]),
     ["-b", "4096"], "exact"),
    ("padding_stereo", 2, 16, 0.3,
     lambda n, c: sine_tone(n, c, [[440.0], [442.0]], [[9000.0], [8500.0]]),
     ["--padding=100000", "-b", "4096"], "exact"),
    # --- the refusals: outside the header's scope, §11.3's sync-time call ---
    ("refuse_8bit", 2, 8, 0.2,
     lambda n, c: [v >> 8 for v in noise(n, c, seed=77)],
     ["-b", "4096"], "refuse"),
    ("refuse_24bit", 2, 24, 0.2,
     lambda n, c: [max(-8388608, min(8388607, v * 256))
                   for v in noise(n, c, seed=78)],
     ["-b", "4096"], "refuse"),
    ("refuse_3ch", 3, 16, 0.2,
     lambda n, c: sine_tone(n, c, [[440.0], [442.0], [444.0]],
                             [[9000.0], [8500.0], [8000.0]]),
     ["--channel-map=none", "-b", "4096"], "refuse"),
    ("refuse_block8192", 2, 16, 0.3,
     lambda n, c: sine_tone(n, c, [[440.0], [442.0]], [[9000.0], [8500.0]]),
     ["--lax", "-b", "8192"], "refuse"),
]

SUBFRAME_TYPES = ("CONSTANT", "VERBATIM", "FIXED", "LPC")
CHANNEL_MODES = ("MID_SIDE", "LEFT_SIDE", "RIGHT_SIDE")


def run_flac(cli, args):
    result = subprocess.run([cli] + args, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE)
    if result.returncode != 0:
        sys.stderr.write("flac failed: %s\n  %s\n" %
                         (" ".join(args),
                          result.stderr.decode("utf-8", "replace").strip()))
        sys.exit(1)


def run_ffmpeg(ffmpeg, args):
    result = subprocess.run([ffmpeg, "-hide_banner", "-loglevel", "error"] +
                            args, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE)
    if result.returncode != 0:
        sys.stderr.write("ffmpeg failed: %s\n  %s\n" %
                         (" ".join(args),
                          result.stderr.decode("utf-8", "replace").strip()))
        sys.exit(1)


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: flac_corpus.py <output-dir> <flac-cli>\n")
        return 1
    outdir = sys.argv[1]
    cli = sys.argv[2]
    if not os.path.exists(cli):
        sys.stderr.write("flac corpus: no flac CLI at %s\n" % cli)
        return 1
    if not os.path.exists(FFMPEG):
        sys.stderr.write("flac corpus: no ffmpeg at %s (the left-side and "
                         "right-side files need it; flac's encoder never "
                         "writes those modes)\n" % FFMPEG)
        return 1
    os.makedirs(outdir, exist_ok=True)

    manifest = []
    seen_types = set()
    seen_modes = set()
    for name, channels, bits, seconds, gen, args, expect in FILES:
        rate = 48000 if name == "rate48k_stereo" else RATE
        count = int(rate * seconds)
        wav_in = os.path.join(outdir, name + ".in.wav")
        flac_path = os.path.join(outdir, name + ".flac")
        ref_path = os.path.join(outdir, name + ".ref.wav")

        samples = gen(count, channels)
        write_wav(wav_in, channels, rate, bits, samples)
        if args and args[0] == "-ch_mode":
            run_ffmpeg(FFMPEG, ["-i", wav_in, "-c:a", "flac"] + args +
                       ["-sample_fmt", "s16", flac_path])
        else:
            run_flac(cli, ["--totally-silent", "-f"] + args +
                     [wav_in, "-o", flac_path])
        # the reference is always the flac CLI's own decode
        run_flac(cli, ["--totally-silent", "-d", "-f", flac_path,
                       "-o", ref_path])

        # the reference must round-trip the input, or the corpus is not
        # measuring our decoder at all
        if bits == 16 and expect == "exact":
            back = wav_samples(ref_path, 16, channels)
            if back != samples:
                sys.stderr.write("flac corpus: %s did not round-trip\n" % name)
                return 1

        # record which subframe types and stereo modes the corpus actually
        # exercises, so the claim is checked rather than hoped for
        if expect == "exact":
            analysis = subprocess.run(
                [cli, "--totally-silent", "-a", "-c", flac_path],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            text = analysis.stdout.decode("utf-8", "replace")
            for kind in SUBFRAME_TYPES:
                if ("type=%s" % kind) in text:
                    seen_types.add(kind)
            for mode in CHANNEL_MODES:
                if ("channel_assignment=%s" % mode) in text:
                    seen_modes.add(mode)

        os.unlink(wav_in)
        manifest.append("%s %d %s" % (name, channels, expect))

    missing = [kind for kind in SUBFRAME_TYPES if kind not in seen_types]
    missing += [mode for mode in CHANNEL_MODES if mode not in seen_modes]
    if missing:
        sys.stderr.write("flac corpus: coverage not exercised: %s\n" %
                         ", ".join(missing))
        return 1

    with open(os.path.join(outdir, "manifest.txt"), "w") as handle:
        handle.write("\n".join(manifest) + "\n")
    print("flac corpus: %d files, subframe types: %s, stereo modes: %s" %
          (len(manifest), " ".join(sorted(seen_types)),
           " ".join(sorted(seen_modes))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
