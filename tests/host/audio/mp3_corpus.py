#!/usr/bin/env python3
"""mp3_corpus.py — the bit-exactness corpus and the oracle for den_mp3.

§14.2: evidence is a number, the sentence that says how it was obtained, and a
command that produces it again. This script is that command.

The oracle is the rule the port is held to: a port proves itself against its
own upstream. Rockbox's MP3 path is libmad (lib/rbcodec/codecs/libmad/, driven
by lib/rbcodec/codecs/mpa.c), so this script downloads those exact files at
the pinned commit, verifies every SHA-256, builds tests/host/audio/mp3_ref.c
against them as a host decoder, and compares den_mp3 with that binary — not
with ffmpeg, and not with a belief about the files. ffmpeg and lame appear
only as the encoders and as a documented sanity check.

The one change made to the upstream tree is a build setting, recorded here and
in PROVENANCE: Rockbox's global.h defines FPM_DEFAULT unless a CPU macro is
set, and synth.c turns OPT_SSO on whenever FPM_DEFAULT is defined. Passing
FPM_64BIT on the command line does not stop that, which would make the oracle
a different arithmetic from the one the port's C path carries. The guard makes
FPM_64BIT mean what it says. No decoder line is edited.

What the corpus covers, and why each file earns its place:

    CBR and VBR     LAME writes "Info" for CBR and "Xing" for VBR; both carry
                    the LAME tag with the encoder delay and padding.
    rates           32, 44.1 and 48 kHz — §11.5's three clock families.
    channels        mono and stereo, including LAME's forced simple stereo so
                    the mode is not always joint.
    bitrates        64, 96, 128, 160, 192 and 320 kbit/s, plus VBR qualities.
    short blocks    a transient generator, so block_type == 2 is exercised and
                    counted from the side info rather than hoped for.
    no timing       LAME -t: no Xing frame, so §11.8's "absent data" path is
                    played as decoded rather than faded.
    a bad frame     one whole frame zeroed; the decoder must skip it, count it,
                    and reconverge with the clean decode (§11.14).
    refusals        Layer II, 22.05 kHz and 11.025 kHz (MPEG-2/2.5), free
                    format, a non-MP3 file, and a file cut inside its first
                    frame (§11.3, §11.5).

Usage: mp3_corpus.py <output-dir> <lame-cli> <ffmpeg-cli>
"""

import hashlib
import math
import os
import shutil
import struct
import subprocess
import sys
import urllib.request

from flac_corpus import lcg, sine_tone, noise, write_wav

COMMIT = "be8d9fe1cd0b5116b72f835d48134bd4ae5b19bf"
RAW = ("https://raw.githubusercontent.com/Rockbox/rockbox/%s/"
       "lib/rbcodec/codecs/libmad/%s")

# Every upstream file the oracle compiles, with the SHA-256 of the byte at
# that commit. A file that does not match is not the pin.
UPSTREAM = [
    ("bit.c", "83dd7d92cce2737a149a0611479f898fb4b4b96214fd42fab578eded98dda77c"),
    ("bit.h", "66ff37a9226963542f006190e5bd565b486f45689c65b2aab3924d1e0554db8b"),
    ("fixed.h", "0b7f724b360f23539d5f161122f554d43a90538f9a8a95cbb1a2b7ecc9f075cc"),
    ("frame.c", "1a9763d2a43332fc12fe23a3250d9775d810c37b1394333d7d76078fe5e124a9"),
    ("frame.h", "8f1534229e494e8895f54fd872a15434bdc751d33ec5a0df6d322275e5b6dd68"),
    ("global.h", "6142f556d54336a4d318ffa132c6678b7fa1e1fe1be83faa463cb1edfb6c9793"),
    ("huffman.c", "c4545b9fced6d185b32f679873ce7b38858051112a5cae34fbdfb215e582dc59"),
    ("huffman.h", "3c9b8ef92dfc9d9d318747feb962ae9619a09aa799e2693677d3c3795fe6b4e2"),
    ("layer3.c", "a146e69210b519c54bc51946f045da1e240963c7fb95847883117dcc2583b509"),
    ("layer3.h", "8898aaba2b150b7365875babaff33c72578908a6131984e0f19f7f86fd08ccd8"),
    ("layer12.c", "046b73fe7a50ab1577ff12db1e2d7d1ee1cb97c880faf90db09bcc4236a9ab64"),
    ("layer12.h", "89e57b8deb1df35c353bedd5d332c6d132f6e367ea90fae959708a98a7fc12cd"),
    ("mad.h", "e140a73665d55fe92990cc1d857512f409839f973a18ba638e8a056df7c24b15"),
    ("mad_iram.h", "c0a085f8464729b07c9dd499cf895b74288520397cc53b6d521c7367e1c05fcf"),
    ("synth.c", "87343a650ce92fc729046ab2e5174f1e3f3dbf0d1194493376293081feb94f6a"),
    ("synth.h", "4b0e305330e1b3c9f39203ca8ce8ee835d73cf2cdf1680c3a85ea71b8dda33bc"),
    ("stream.c", "a7c729d1e6bcf24aa48cb2c0da2f5457d500fada54f5216c51d264e5289cb4a8"),
    ("stream.h", "d5897b06b51bd0c83139c08cec7f8b35561a8b6e53359783a06c24f5dc344eaf"),
    ("D.dat", "6de68b81cb501296653d30e3a3d816950bd10ac8e7061567670793ce12ae553c"),
    ("rq_table.dat", "d362eae5a0aa578c1ad85d25e1802cac769c32576665f2cecb407711c8d20a08"),
    ("imdct_s.dat", "adeae71077a0d94114d2bc5cb6fd30545568d23ec83bda6fca6275dbe6007068"),
    ("sf_table.dat", "2f4ffe2428ad807431ed9f2d37c81d8737228defb503b8869b8393899549abca"),
    ("qc_table.dat", "e1a78a9feac0927144bc4effe6fc4b74f8ea666e695e94f9913f5a25067bd63f"),
]

LAME_ARGS_BASE = ["--silent"]

RATE = 44100


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        while True:
            block = handle.read(1 << 16)
            if not block:
                break
            digest.update(block)
    return digest.hexdigest()


# --- the generators, the house shape -------------------------------------

def tone(count, channels, rate=RATE):
    return sine_tone(count, channels,
                     [[440.0, 880.0]] * channels,
                     [[9000.0, 4000.0]] * channels)


def correlated(count, channels):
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


def transient(count, channels):
    """Tone with a sharp burst every 600 samples: the encoder's short-block
    path pays off on the attacks, so block_type == 2 appears."""
    out = []
    for i in range(count):
        burst = 12000 if (i % 600) < 12 else 0
        for c in range(channels):
            value = 0
            for f, a in ((220.0, 5000.0), (3300.0, 2500.0)):
                value += a * math.sin(2.0 * math.pi * f * i / RATE + c)
            out.append(max(-32768, min(32767, int(value) + burst * (c + 1))))
    return out


def scaled(count, channels):
    return [v >> 2 for v in tone(count, channels)]


# --- an MPEG-1 Layer III header walk, for the manifest --------------------

BITRATES = [0, 32, 40, 48, 56, 64, 80, 96,
            112, 128, 160, 192, 224, 256, 320, 0]
RATES = [44100, 48000, 32000]


def parse_header(data, pos):
    if pos + 4 > len(data):
        return None
    b0, b1, b2, b3 = data[pos], data[pos + 1], data[pos + 2], data[pos + 3]
    if b0 != 0xFF or (b1 & 0xE0) != 0xE0:
        return None
    version = (b1 >> 3) & 3
    layer = (b1 >> 1) & 3
    if version == 1 or layer != 1:
        return None
    br = (b2 >> 4) & 15
    sr = (b2 >> 2) & 3
    if br in (0, 15) or sr == 3:
        return None
    rate = RATES[sr]
    if version == 2:
        rate //= 2
    elif version == 0:
        rate //= 4
    return {
        "version": version,
        "rate": rate,
        "bitrate": BITRATES[br] * 1000,
        "padding": (b2 >> 1) & 1,
        "mode": (b3 >> 6) & 3,
        "mode_ext": (b3 >> 4) & 3,
        "channels": 1 if ((b3 >> 6) & 3) == 3 else 2,
        "crc": (b1 & 1) == 0,
        "frame_bytes": 144 * BITRATES[br] * 1000 // rate + ((b2 >> 1) & 1),
    }


def first_frame(data):
    pos = 0
    while pos + 4 <= len(data):
        header = parse_header(data, pos)
        if header is not None:
            return pos, header
        pos += 1
    return None, None


def parse_xing(data, offset, header):
    """The Xing/Info + LAME tag, with the same fields and the same 529-sample
    latency as mp3data.c. Returns None when the frame is not a tag or the tag
    does not carry usable timing."""
    side_info = 17 if header["channels"] == 1 else 32
    tag = offset + 4 + side_info
    if tag + 8 > len(data):
        return None
    ident = data[tag:tag + 4]
    if ident not in (b"Xing", b"Info"):
        return None
    flags = struct.unpack(">I", data[tag + 4:tag + 8])[0]
    i = tag + 8
    frames = None
    if flags & 1:
        frames = struct.unpack(">I", data[i:i + 4])[0]
        i += 4
    if flags & 2:
        i += 4
    if flags & 4:
        i += 100
    if flags & 8:
        i += 4
    if i + 24 > len(data) or data[i:i + 4] != b"LAME":
        return {"xing": True, "timing": False, "frames": frames}
    delay = (data[i + 21] << 4) | (data[i + 22] >> 4)
    padding = ((data[i + 22] & 15) << 8) | data[i + 23]
    if delay > 2880 or padding > 2304:
        return {"xing": True, "timing": False, "frames": frames}
    return {
        "xing": True,
        "timing": True,
        "frames": frames,
        "delay": delay,
        "padding": padding,
        "lead": delay + 529,
        "tail": padding - 529 if padding > 529 else 0,
    }


def read_bits(data, bitpos, count):
    value = 0
    for _ in range(count):
        value = (value << 1) | ((data[bitpos >> 3] >> (7 - (bitpos & 7))) & 1)
        bitpos += 1
    return value, bitpos


def block_type_counts(data):
    """Walk every frame's side info and count block_type 2 (short blocks),
    so the corpus reports what it actually exercised."""
    short = 0
    total = 0
    modes = set()
    pos = 0
    while pos + 4 <= len(data):
        header = parse_header(data, pos)
        if header is None:
            pos += 1
            continue
        modes.add(header["mode"])
        channels = header["channels"]
        bitpos = (pos + 4 + (2 if header["crc"] else 0)) * 8
        _, bitpos = read_bits(data, bitpos, 9)          # main_data_begin
        _, bitpos = read_bits(data, bitpos, 5 if channels == 1 else 3)
        _, bitpos = read_bits(data, bitpos, 4 * channels)  # scfsi
        for _gr in range(2):
            for _ch in range(channels):
                _, bitpos = read_bits(data, bitpos, 12 + 9 + 8 + 4)
                switching, bitpos = read_bits(data, bitpos, 1)
                if switching:
                    bt, bitpos = read_bits(data, bitpos, 2)
                    total += 1
                    if bt == 2:
                        short += 1
                    _, bitpos = read_bits(data, bitpos, 1 + 10 + 9 + 4 + 3)
                else:
                    _, bitpos = read_bits(data, bitpos, 15 + 4 + 3)
                _, bitpos = read_bits(data, bitpos, 3)
        pos += header["frame_bytes"]
    return short, total, modes


# --- the oracle ----------------------------------------------------------

def fetch_upstream(refdir):
    up = os.path.join(refdir, "upstream")
    os.makedirs(up, exist_ok=True)
    changed = False
    for name, want in UPSTREAM:
        path = os.path.join(up, name)
        if os.path.exists(path) and sha256(path) == want:
            continue
        url = RAW % (COMMIT, name)
        body = None
        error = None
        try:
            with urllib.request.urlopen(url, timeout=60) as response:
                body = response.read()
        except Exception as failure:  # noqa: BLE001 - report the pin, not a stack
            error = failure
        if body is None:
            # Some Python builds ship without a CA bundle. The bytes are
            # pinned by SHA-256 below either way; curl uses the system trust
            # store rather than weakening verification in this script.
            curl = shutil.which("curl")
            if curl is not None:
                fetched = os.path.join(up, name + ".fetch")
                result = subprocess.run([curl, "-sSL", "--fail", "-o", fetched,
                                         url], stdout=subprocess.DEVNULL,
                                        stderr=subprocess.PIPE)
                if result.returncode == 0 and os.path.exists(fetched):
                    with open(fetched, "rb") as handle:
                        body = handle.read()
                    os.unlink(fetched)
                else:
                    error = result.stderr.decode("utf-8", "replace").strip()
        if body is None:
            sys.stderr.write(
                "mp3 corpus: cannot fetch %s at %s: %s\n"
                "  (the oracle must come from its own upstream; no cached copy "
                "in %s)\n" % (name, COMMIT, error, up))
            return False
        got = hashlib.sha256(body).hexdigest()
        if got != want:
            sys.stderr.write(
                "mp3 corpus: %s at %s hashes to %s, expected %s\n" %
                (name, COMMIT, got, want))
            return False
        with open(path, "wb") as handle:
            handle.write(body)
        changed = True

    # The one build-setting patch (see the module comment).
    glob = os.path.join(up, "global.h")
    with open(glob, "r", encoding="utf-8") as handle:
        text = handle.read()
    if "#elif !defined(FPM_64BIT)" not in text:
        text = text.replace(
            "#else\n#define FPM_DEFAULT\n#endif",
            "#elif !defined(FPM_64BIT)\n"
            "#define FPM_DEFAULT\n#endif")
        with open(glob, "w", encoding="utf-8") as handle:
            handle.write(text)
        changed = True

    with open(os.path.join(refdir, "codeclib.h"), "w", encoding="utf-8") as handle:
        handle.write(
            "#ifndef DEN_MP3_REF_CODECLIB_H\n#define DEN_MP3_REF_CODECLIB_H\n"
            "#include <stdint.h>\n#include <stddef.h>\n#include <string.h>\n"
            "#include <assert.h>\n"
            "#define MEM_ALIGN_ATTR\n#define ICONST_ATTR\n#define IBSS_ATTR\n"
            "#define ICODE_ATTR\n#define ICODE_ATTR_MPA_SYNTH\n"
            "#define ICONST_ATTR_MPA_HUFFMAN\n#define GCCNUM 1200\n"
            "#define betoh32(x) __builtin_bswap32((uint32_t)(x))\n"
            "#endif\n")
    with open(os.path.join(refdir, "config.h"), "w", encoding="utf-8") as handle:
        handle.write("#ifndef DEN_MP3_REF_CONFIG_H\n"
                     "#define DEN_MP3_REF_CONFIG_H\n#endif\n")

    harness = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "mp3_ref.c")
    shutil.copyfile(harness, os.path.join(refdir, "mp3_ref.c"))
    return True


def build_oracle(refdir, cc="clang"):
    up = os.path.join(refdir, "upstream")
    sources = ["bit.c", "stream.c", "frame.c", "huffman.c", "layer12.c",
               "layer3.c", "synth.c"]
    command = [cc, "-std=c99", "-O2", "-DNDEBUG", "-DHAVE_LIMITS_H",
               "-DHAVE_ASSERT_H", "-DFPM_64BIT", "-DOPT_ACCURACY",
               "-fwrapv", "-fno-strict-aliasing",
               "-I.", "-Iupstream", "-o", "mp3_ref", "mp3_ref.c"]
    command += [os.path.join("upstream", name) for name in sources]
    result = subprocess.run(command, cwd=refdir, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE)
    if result.returncode != 0:
        sys.stderr.write("mp3 corpus: oracle build failed:\n%s\n" %
                         result.stderr.decode("utf-8", "replace"))
        return False
    version = subprocess.run([cc, "--version"], stdout=subprocess.PIPE,
                             stderr=subprocess.DEVNULL)
    with open(os.path.join(refdir, "PROVENANCE.txt"), "w",
              encoding="utf-8") as handle:
        handle.write("oracle: Rockbox libmad at %s\n" % COMMIT)
        handle.write("files: lib/rbcodec/codecs/libmad/, SHA-256 pinned in "
                     "tests/host/audio/mp3_corpus.py\n")
        handle.write("patch: global.h, FPM_DEFAULT guarded with "
                     "!defined(FPM_64BIT), so synth.c does not turn on "
                     "OPT_SSO; no decoder line changed\n")
        handle.write("arithmetic: FPM_64BIT + OPT_ACCURACY\n")
        handle.write("harness: tests/host/audio/mp3_ref.c\n")
        handle.write("build: %s\n" % " ".join(command))
        handle.write("compiler: %s\n" %
                     version.stdout.decode("utf-8", "replace").split("\n")[0])
    return True


# --- audio helpers -------------------------------------------------------

def wav_body(path):
    """(channels, int16 samples) of a WAV; the encoder's own decoder writes
    mono for a mono source, so the channel count comes from the fmt chunk."""
    with open(path, "rb") as handle:
        raw = handle.read()
    assert raw[0:4] == b"RIFF" and raw[8:12] == b"WAVE", path
    pos = 12
    channels = 2
    while pos + 8 <= len(raw):
        ident = raw[pos:pos + 4]
        size = struct.unpack("<I", raw[pos + 4:pos + 8])[0]
        if ident == b"fmt ":
            channels = struct.unpack("<H", raw[pos + 10:pos + 12])[0]
        if ident == b"data":
            body = raw[pos + 8:pos + 8 + size]
            return channels, struct.unpack("<%dh" % (len(body) // 2), body)
        pos += 8 + size + (size & 1)
    raise AssertionError("no data chunk in %s" % path)


def wav_pairs(path):
    channels, samples = wav_body(path)
    return len(samples) // channels


def run(command, what):
    result = subprocess.run(command, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE)
    if result.returncode != 0:
        sys.stderr.write("%s failed: %s\n  %s\n" %
                         (what, " ".join(command),
                          result.stderr.decode("utf-8", "replace").strip()))
        sys.exit(1)


def decode(decoder, mp3_path, pcm_path):
    run([decoder, mp3_path, pcm_path], os.path.basename(decoder))
    return os.path.getsize(pcm_path) // 4


def sample_diff(a_path, a_offset, b_path, count, channels):
    """The cross-decoder sanity check: how far lame's own decode sits from the
    oracle on the same window. Reported, never asserted at zero. The oracle's
    PCM is always L,R (mono duplicated), so a mono decode is duplicated too."""
    with open(a_path, "rb") as handle:
        handle.seek(a_offset * 4)
        raw = handle.read(count * 4)
        if len(raw) < count * 4:
            return 0, 0.0
        a = struct.unpack("<%dh" % (count * 2), raw)
    _, values = wav_body(b_path)
    worst = 0
    total = 0
    compared = 0
    for i in range(min(count, len(values) // channels)):
        for c in range(2):
            b = values[i * channels + (c if channels == 2 else 0)]
            delta = abs(a[i * 2 + c] - b)
            total += delta
            compared += 1
            if delta > worst:
                worst = delta
    return worst, total / float(compared) if compared else 0.0


# name, channels, rate, seconds, generator, lame args, expectation
FILES = [
    ("cbr128_stereo", 2, 44100, 0.6, tone, ["-b", "128"], "exact"),
    ("vbr_v4_stereo", 2, 44100, 0.6, correlated, ["-V", "4"], "exact"),
    ("cbr320_stereo48", 2, 48000, 0.5, tone, ["-b", "320"], "exact"),
    ("cbr64_stereo32", 2, 32000, 0.5, tone,
     ["-b", "64", "--resample", "32"], "exact"),
    ("cbr96_mono", 1, 44100, 0.6, tone, ["-b", "96"], "exact"),
    ("vbr_mono48", 1, 48000, 0.5, tone,
     ["-V", "4", "--resample", "48"], "exact"),
    ("simple_stereo", 2, 44100, 0.5, correlated,
     ["-m", "s", "-b", "160"], "exact"),
    ("transient_stereo", 2, 44100, 0.8, transient, ["-b", "192"], "exact"),
    ("noise_vbr", 2, 44100, 0.35, noise, ["-V", "2"], "exact"),
    ("notiming_cbr", 2, 44100, 0.5, tone, ["-t", "-b", "128"], "exact"),
]


def main():
    if len(sys.argv) != 4:
        sys.stderr.write("usage: mp3_corpus.py <out-dir> <lame> <ffmpeg>\n")
        return 1
    outdir = sys.argv[1]
    lame = sys.argv[2]
    ffmpeg = sys.argv[3]
    for tool in (lame, ffmpeg):
        if not os.path.exists(tool):
            sys.stderr.write("mp3 corpus: no %s\n" % tool)
            return 1
    os.makedirs(outdir, exist_ok=True)
    refdir = os.path.join(outdir, "ref")
    os.makedirs(refdir, exist_ok=True)

    if fetch_upstream(refdir):
        if not build_oracle(refdir):
            return 1
    oracle = os.path.join(refdir, "mp3_ref")
    if not os.path.exists(oracle):
        sys.stderr.write("mp3 corpus: oracle missing at %s\n" % oracle)
        return 1

    manifest = []
    coverage = {"rates": set(), "channels": set(), "bitrates": set(),
                "timing": 0, "untimed": 0, "xing": 0, "info": 0,
                "short_blocks": 0, "frames": 0, "modes": set(),
                "mode_ext": set()}
    sanity = []

    for name, channels, rate, seconds, gen, args, expect in FILES:
        count = int(rate * seconds)
        wav = os.path.join(outdir, name + ".in.wav")
        mp3 = os.path.join(outdir, name + ".mp3")
        ref = os.path.join(outdir, name + ".ref.pcm")

        samples = gen(count, channels)
        write_wav(wav, channels, rate, 16, samples)
        run([lame] + LAME_ARGS_BASE + args + [wav, mp3], "lame")
        os.unlink(wav)

        with open(mp3, "rb") as handle:
            data = handle.read()
        short, total, modes = block_type_counts(data)
        coverage["short_blocks"] += short
        coverage["frames"] += total
        coverage["modes"] |= modes

        offset, header = first_frame(data)
        coverage["rates"].add(header["rate"])
        coverage["channels"].add(header["channels"])
        coverage["bitrates"].add(header["bitrate"])
        coverage["mode_ext"].add(header["mode_ext"])

        tag = parse_xing(data, offset, header)
        ref_pairs = decode(oracle, mp3, ref)
        if tag is not None and tag["timing"]:
            coverage["timing"] += 1
            tag_pos = offset + 4 + (17 if channels == 1 else 32)
            coverage["xing" if data[tag_pos:tag_pos + 4] == b"Xing"
                     else "info"] += 1
            lead = tag["lead"]
            tail = tag["tail"]
            ref_offset = 1152 + lead
            if tag["frames"] is not None:
                total_samples = tag["frames"] * 1152 - lead - tail
                if total_samples != count:
                    sys.stderr.write(
                        "mp3 corpus: %s: the tag says %d samples, the encoder "
                        "was given %d\n" % (name, total_samples, count))
                    return 1
            else:
                total_samples = count
            if len(samples) // channels != count:
                return 1
            # the reference must cover the whole declared window
            if ref_pairs < ref_offset + total_samples:
                sys.stderr.write("mp3 corpus: %s: reference is short\n" % name)
                return 1
            # lame's own decode is the cross-decoder sanity: the count is the
            # claim, the sample difference is reported with its tolerance.
            lame_wav = os.path.join(outdir, name + ".lame.wav")
            run([lame, "--silent", "--decode", mp3, lame_wav], "lame --decode")
            lame_pairs = wav_pairs(lame_wav)
            if lame_pairs != count:
                sys.stderr.write(
                    "mp3 corpus: %s: lame decoded %d pairs, expected %d\n" %
                    (name, lame_pairs, count))
                return 1
            worst, mean = sample_diff(ref, ref_offset, lame_wav,
                                      min(count, 20000), channels)
            sanity.append((name, worst, mean))
            os.unlink(lame_wav)
            manifest.append((name, channels, rate, "exact", ref_offset,
                             total_samples, 1, 1, 0, 0, 0, lead, tail))
        else:
            coverage["untimed"] += 1
            ref_offset = 0
            total_samples = ref_pairs
            manifest.append((name, channels, rate, "exact", ref_offset,
                             total_samples, 0, 0 if tag is None else 1,
                             0, 0, 0, 0, 0))

    # --- a LAME tag whose Xing header does not declare the frame count ----
    # The delay and padding are still the encoder's own; only the total is
    # absent, so the decoder must trim with the holdback and report the count
    # at EOF. The frames field is removed, not merely ignored, so the LAME tag
    # stays where the flags say it is.
    with open(os.path.join(outdir, "cbr128_stereo.mp3"), "rb") as handle:
        noframes = bytearray(handle.read())
    offset, header = first_frame(noframes)
    tag_pos = offset + 4 + (17 if header["channels"] == 1 else 32)
    flags = struct.unpack(">I", noframes[tag_pos + 4:tag_pos + 8])[0]
    del noframes[tag_pos + 8:tag_pos + 12]
    noframes[tag_pos + 4:tag_pos + 8] = struct.pack(">I", flags & ~1)
    frame_end = offset + header["frame_bytes"] - 4
    noframes[frame_end:frame_end] = b"\x00\x00\x00\x00"
    noframes_path = os.path.join(outdir, "no_frames_flag.mp3")
    with open(noframes_path, "wb") as handle:
        handle.write(noframes)
    tag = parse_xing(noframes, offset, header)
    if tag is None or not tag["timing"] or tag["frames"] is not None:
        sys.stderr.write("mp3 corpus: no_frames_flag did not parse as untotalled\n")
        return 1
    ref = os.path.join(outdir, "no_frames_flag.ref.pcm")
    ref_pairs = decode(oracle, noframes_path, ref)
    lead = tag["lead"]
    tail = tag["tail"]
    ref_offset = 1152 + lead
    total_samples = int(44100 * 0.6)
    if ref_pairs < ref_offset + total_samples:
        sys.stderr.write("mp3 corpus: no_frames_flag reference is short\n")
        return 1
    coverage["timing"] += 1
    coverage["xing"] += 1
    manifest.append(("no_frames_flag", 2, 44100, "exact", ref_offset,
                     total_samples, 1, 1, 0, 0, 0, lead, tail))

    # --- tags around the stream ------------------------------------------
    # A leading ID3v2 block and a trailing ID3v1 block are not damage: the
    # scan walks over them and bad_frames stays zero.
    with open(os.path.join(outdir, "cbr128_stereo.mp3"), "rb") as handle:
        base = handle.read()
    offset, header = first_frame(base)
    tag = parse_xing(base, offset, header)
    lead = tag["lead"]
    tail = tag["tail"]
    ref_offset = 1152 + lead
    total_samples = int(44100 * 0.6)
    for name, prefix, suffix in (
            ("id3v2_leading",
             b"ID3\x04\x00\x00\x00\x00\x00\x0a" + b"\x00" * 10, b""),
            ("id3v1_trailing", b"", b"TAG" + b"\x00" * 125)):
        tagged = os.path.join(outdir, name + ".mp3")
        with open(tagged, "wb") as handle:
            handle.write(prefix + base + suffix)
        ref = os.path.join(outdir, name + ".ref.pcm")
        ref_pairs = decode(oracle, tagged, ref)
        if ref_pairs < ref_offset + total_samples:
            sys.stderr.write("mp3 corpus: %s reference is short\n" % name)
            return 1
        manifest.append((name, 2, 44100, "exact", ref_offset, total_samples,
                         1, 1, 0, 0, 0, lead, tail))

    # --- damaged frames (§11.14) -----------------------------------------
    # Two shapes of damage: a frame whose header is gone (the resync path)
    # and a frame whose header survives but whose side info cannot be decoded
    # (the layer3-refusal path). Both are skipped and counted, and the
    # surviving output is still the oracle's output for the same bytes.
    clean_mp3 = os.path.join(outdir, "cbr128_stereo.mp3")
    with open(clean_mp3, "rb") as handle:
        clean_base = bytearray(handle.read())
    offset, header = first_frame(clean_base)
    tag = parse_xing(clean_base, offset, header)
    lead = tag["lead"]
    tail = tag["tail"]
    ref_offset = 1152 + lead
    clean_ref = os.path.join(outdir, "corrupt_frame.refclean.pcm")
    clean_pairs = decode(oracle, clean_mp3, clean_ref)
    with open(clean_ref, "rb") as handle:
        clean_data = struct.unpack("<%dh" % (clean_pairs * 2), handle.read())

    pos = offset
    frames = 0
    victim = None
    while pos + 4 <= len(clean_base):
        h = parse_header(clean_base, pos)
        if h is None:
            pos += 1
            continue
        frames += 1
        if frames == 10:  # an audio frame well inside the stream
            victim = (pos, h)
            break
        pos += h["frame_bytes"]
    if victim is None:
        sys.stderr.write("mp3 corpus: no frame to damage\n")
        return 1

    for name, mode in (("corrupt_frame", "header"),
                       ("corrupt_payload", "payload")):
        damaged = bytearray(clean_base)
        vpos, vheader = victim
        if mode == "header":
            for i in range(vheader["frame_bytes"]):
                damaged[vpos + i] = 0
        else:
            for i in range(4, vheader["frame_bytes"]):
                damaged[vpos + i] = 0xFF
        corrupt = os.path.join(outdir, name + ".mp3")
        with open(corrupt, "wb") as handle:
            handle.write(damaged)
        clean_copy = os.path.join(outdir, name + ".refclean.pcm")
        if clean_copy != clean_ref:
            shutil.copyfile(clean_ref, clean_copy)
        bad_ref = os.path.join(outdir, name + ".refbad.pcm")
        bad_pairs = decode(oracle, corrupt, bad_ref)

        lost = (clean_pairs - bad_pairs) // 1152
        if lost < 1:
            sys.stderr.write("mp3 corpus: %s: no frame was lost\n" % name)
            return 1
        bad_count = bad_pairs - ref_offset - tail
        if bad_count != clean_pairs - ref_offset - tail - lost * 1152:
            sys.stderr.write("mp3 corpus: %s: sample arithmetic is off\n" % name)
            return 1

        with open(bad_ref, "rb") as handle:
            bad_data = struct.unpack("<%dh" % (bad_pairs * 2), handle.read())
        cw = clean_data[ref_offset * 2:]
        bw = bad_data[ref_offset * 2:(ref_offset + bad_count) * 2]
        pre = 0
        while pre * 2 < min(len(cw), len(bw)) and cw[pre * 2] == bw[pre * 2]:
            pre += 1
        j = bad_count - 1
        while (j >= pre and (j + lost * 1152) * 2 < len(cw) and
               bw[j * 2] == cw[(j + lost * 1152) * 2]):
            j -= 1
        post = j + 1
        manifest.append((name, header["channels"], header["rate"], "corrupt",
                         ref_offset, bad_count, 1, 1, lost, pre, post,
                         lead, tail))
        coverage["rates"].add(header["rate"])
        coverage["channels"].add(header["channels"])
        coverage["bitrates"].add(header["bitrate"])

    # --- the refusals -----------------------------------------------------
    def refuse(name, source, args, code, kind="lame"):
        mp3 = os.path.join(outdir, name + ".mp3")
        if kind == "lame":
            wav = source
            run([lame] + LAME_ARGS_BASE + args + [wav, mp3], "lame")
        manifest.append((name, 2, 44100, "refuse:%d" % code, 0, 0, 0, 0,
                         0, 0, 0, 0, 0))

    wav44 = os.path.join(outdir, "refuse.in.wav")
    write_wav(wav44, 2, 44100, 16, tone(int(44100 * 0.3), 2))
    refuse("refuse_rate22", wav44, ["--resample", "22.05", "-b", "64"], -3)
    refuse("refuse_rate11", wav44, ["--resample", "11.025", "-b", "32"], -3)
    os.unlink(wav44)

    # Layer II: ffmpeg's MP2 encoder, the same stream in a different layer.
    wav44 = os.path.join(outdir, "refuse.in.wav")
    write_wav(wav44, 2, 44100, 16, tone(int(44100 * 0.3), 2))
    layer2 = os.path.join(outdir, "refuse_layer2.mp3")
    run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-i", wav44,
         "-c:a", "mp2", "-b:a", "192k", "-f", "mp2", layer2], "ffmpeg mp2")
    manifest.append(("refuse_layer2", 2, 44100, "refuse:-2", 0, 0, 0, 0,
                     0, 0, 0, 0, 0))
    os.unlink(wav44)

    # Not MPEG audio at all.
    junk = os.path.join(outdir, "refuse_notmp3.mp3")
    with open(junk, "wb") as handle:
        handle.write(b"\x11" * 4096)
    manifest.append(("refuse_notmp3", 2, 44100, "refuse:-1", 0, 0, 0, 0,
                     0, 0, 0, 0, 0))

    # Free format: the same CBR file with the first header's bitrate index set
    # to zero. The frame length is unbounded, so the port refuses the header.
    with open(clean_mp3, "rb") as handle:
        free = bytearray(handle.read())
    offset, _ = first_frame(free)
    free[offset + 2] &= 0x0F
    free_path = os.path.join(outdir, "refuse_freeformat.mp3")
    with open(free_path, "wb") as handle:
        handle.write(free)
    manifest.append(("refuse_freeformat", 2, 44100, "refuse:-5", 0, 0, 0, 0,
                     0, 0, 0, 0, 0))

    # Cut inside the first frame.
    with open(clean_mp3, "rb") as handle:
        head = handle.read(100)
    trunc = os.path.join(outdir, "refuse_truncated.mp3")
    with open(trunc, "wb") as handle:
        handle.write(head)
    manifest.append(("refuse_truncated", 2, 44100, "refuse:-6", 0, 0, 0, 0,
                     0, 0, 0, 0, 0))

    # --- coverage assertions, so the claim is checked --------------------
    missing = []
    if coverage["rates"] != {32000, 44100, 48000}:
        missing.append("rates")
    if coverage["channels"] != {1, 2}:
        missing.append("channels")
    if len(coverage["bitrates"]) < 5:
        missing.append("bitrates")
    if coverage["timing"] == 0 or coverage["untimed"] == 0:
        missing.append("timing paths")
    if coverage["xing"] == 0 or coverage["info"] == 0:
        missing.append("Xing and Info")
    if coverage["short_blocks"] == 0:
        missing.append("short blocks")
    if len(coverage["modes"]) < 2:
        missing.append("stereo modes")
    if missing:
        sys.stderr.write("mp3 corpus: coverage not exercised: %s\n" %
                         ", ".join(missing))
        return 1

    header_line = ("# name\tchannels\trate\texpect\tref_offset\tcount\t"
                   "timing\txing\tlost\tpre\tpost\tlead\ttail\n")
    with open(os.path.join(outdir, "manifest.txt"), "w",
              encoding="utf-8") as handle:
        handle.write(header_line)
        for row in manifest:
            handle.write("\t".join(str(value) for value in row) + "\n")

    exact = sum(1 for row in manifest if row[3] == "exact")
    corrupt = sum(1 for row in manifest if row[3] == "corrupt")
    refused = sum(1 for row in manifest if row[3].startswith("refuse"))
    print("mp3 corpus: %d files (%d exact, %d corrupt, %d refused); "
          "%d encoded frames, %d with short blocks" %
          (len(manifest), exact, corrupt, refused, coverage["frames"],
           coverage["short_blocks"]))
    for name, worst, mean in sanity:
        print("  cross-decoder sanity %-18s lame --decode vs oracle: "
              "max %d LSB, mean %.2f" % (name, worst, mean))
    return 0


if __name__ == "__main__":
    sys.exit(main())
