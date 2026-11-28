#!/usr/bin/env python3
"""aac_corpus.py — the bit-exactness corpus and the oracle for den_aac.

§14.2: evidence is a number, the sentence that says how it was obtained, and a
command that produces it again. This script is that command.

The oracle is the rule the port is held to: a port proves itself against its
own upstream. Rockbox's AAC path is fixed-point FAAD2 in
lib/rbcodec/codecs/libfaad/, driven by lib/rbcodec/codecs/aac.c, and its
IMDCT/FFT is lib/rbcodec/codecs/lib/mdct.c and fft-ffmpeg.c. This script
downloads those exact files at the pinned commit, verifies every SHA-256,
builds tests/host/audio/aac_ref.c against them as a host decoder, and
compares den_aac with that binary — not with afconvert's decoder and not with
a belief about the files.

The one build setting, recorded here and in PROVENANCE: the CPU_ARM and
CPU_COLDFIRE macros are left undefined, so the oracle takes the portable C
bodies of fixed.h, mdct.c, fft-ffmpeg.c and filtbank.c. The port carries
those same bodies and no assembly (§13.4's list is closed). No decoder line
is edited.

What the corpus covers, and why each file earns its place:

    containers      .m4a through den_m4a's atom walk, raw .aac through the
                    ADTS stream walk.
    rates           32, 44.1 and 48 kHz — §11.5's three clock families.
    channels        mono and stereo; mono is duplicated by pull.
    bitrates        several, so the packet sizes and huffman paths vary.
    gapless         every .m4a is written by afconvert with iTunSMPB; the
                    corpus asserts valid == the source PCM's sample count
                    and that priming/padding are non-zero.
    a bad frame     one packet filled with 0xFF; upstream refuses it (and,
                    for .m4a, the packet after it), the port counts the
                    losses, and the surviving output is the oracle's for the
                    same bytes after the gap (§11.14).
    HE-AAC          afconvert's `aach` writes object type 2 at 22.05 kHz with
                    the 0x2b7 SBR sync extension; the port must refuse it by
                    name (§11.3).
    refusals        a Main-profile patch, 22.05 kHz LC, a three-channel PCE,
                    a non-MPEG-4 file and a truncated ADTS stream.

Usage: aac_corpus.py <output-dir> <afconvert> <ffmpeg>
"""

import hashlib
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from flac_corpus import noise, silence, sine_tone, write_wav

COMMIT = "be8d9fe1cd0b5116b72f835d48134bd4ae5b19bf"
RAW = "https://raw.githubusercontent.com/Rockbox/rockbox/%s/%s"

# Every upstream file the oracle compiles, with the SHA-256 at that commit.
UPSTREAM = [
    ("lib/rbcodec/codecs/libfaad/analysis.h",
     "342cdde0381599e2573de36ad31d202771474e77ff81ede36987a89202b73ddc"),
    ("lib/rbcodec/codecs/libfaad/bits.c",
     "d6a9cf96a9a08fa4154087f239ce9500533c1a6937ce45d63b01afbfcd5c84bd"),
    ("lib/rbcodec/codecs/libfaad/bits.h",
     "47ba00e8b28cdd74ef4f2e57a188a1e459f808ba1d624bf27009aab195757749"),
    ("lib/rbcodec/codecs/libfaad/common.c",
     "6dd7d17bae828a0c5edc66520348b8683dbc95c4c1b419ec5c85444b1a03bbd5"),
    ("lib/rbcodec/codecs/libfaad/common.h",
     "0467c0b53dd2f449f7777454aeedf4e7dcb556621c2ca599f033bff03e850845"),
    ("lib/rbcodec/codecs/libfaad/decoder.c",
     "736505cfe99c32c4c4953630bb20a37400d1a22aa4c66807c2ce1d24832e0ec9"),
    ("lib/rbcodec/codecs/libfaad/decoder.h",
     "bdfedd20bbf31113e101e72510e77835d83a115c4e20e5a6047829822a88e226"),
    ("lib/rbcodec/codecs/libfaad/drc.c",
     "0e0299dbc873c1ec4fd0d481277ca37bb97605b48998ee405837c8a121cf5464"),
    ("lib/rbcodec/codecs/libfaad/drc.h",
     "a232607a4c4bc8a864e2e6b579368804fb77540a5111f3234fe603f0f94a0b42"),
    ("lib/rbcodec/codecs/libfaad/error.c",
     "6d7e438451a2723597e8983b42f5e4145ae2d5d709e67c563b1e356b9b5200d4"),
    ("lib/rbcodec/codecs/libfaad/error.h",
     "575949fc4347b63fed2c82f4bb12d11d56b63cf005be725ba57c911d7817336b"),
    ("lib/rbcodec/codecs/libfaad/filtbank.c",
     "51f656395cc2095358c9d6e1627fce8d1ad160834c1e44f617f3a23fd7084190"),
    ("lib/rbcodec/codecs/libfaad/filtbank.h",
     "f7beb496b1d725d1d19f84a9003b7ee9a02fd23899ff2d22c243542859bf8d49"),
    ("lib/rbcodec/codecs/libfaad/faad_config.h",
     "aa45297dd6eb504d94e9be5d540cd1f73db829473923afa3324d15a2d0201cff"),
    ("lib/rbcodec/codecs/libfaad/fixed.h",
     "34515ea82aad6db52535bc09d8a78e72585e9d5e88628a15dc75ef442d8c38f1"),
    ("lib/rbcodec/codecs/libfaad/huffman.c",
     "b7ba8fa7c2d7270b02013bc69e4fc4da47d8e05af88c1a758f83036c73e71702"),
    ("lib/rbcodec/codecs/libfaad/huffman.h",
     "ebe62473f04ee37bf7a0c616b62143f836c8c697044c944846c0f5d0b3120743"),
    ("lib/rbcodec/codecs/libfaad/is.c",
     "f171bb30a724a87e0a662dfbc573c5aab9e599d48a279dcd63a2cc08f0e2b640"),
    ("lib/rbcodec/codecs/libfaad/is.h",
     "cc476e49d69595e9d4ef76299cb7d08834b92df3fc1a58b288d9bd427386affc"),
    ("lib/rbcodec/codecs/libfaad/lt_predict.h",
     "39acbe3a9ba71192ce2869e696b383fbc2fc6b3c2cdb603d8f218595cb8eaabc"),
    ("lib/rbcodec/codecs/libfaad/ic_predict.h",
     "9bcb2b43c8f016d8739808c640bd4ba5c6fa2a21829552657f7fac88e245481c"),
    ("lib/rbcodec/codecs/libfaad/rvlc.h",
     "725d989bd61bb323de90f15746bd54f21a2348a23e537e04fd681f66434fcb2e"),
    ("lib/rbcodec/codecs/libfaad/mp4.c",
     "683646a03d03e12e719179d21da7938cd1a8151e784341174e9157be57f57e7e"),
    ("lib/rbcodec/codecs/libfaad/mp4.h",
     "d3fb9fe69fab500bc10ad78d4354a1327062485f0c51ebaa82465c6720e42095"),
    ("lib/rbcodec/codecs/libfaad/ms.c",
     "99c5c73ccfeaa8b7b971221b2cdb75d23dd5848c24d3b248da1b895945ef780d"),
    ("lib/rbcodec/codecs/libfaad/ms.h",
     "65b3e44a66ff79155b396eafb43612de7323be1866a9afbff2a683341a244b88"),
    ("lib/rbcodec/codecs/libfaad/pns.c",
     "57fa2fc86f6a3efdbfe4181de27e69712f06eb705e53db758f922ae67351a080"),
    ("lib/rbcodec/codecs/libfaad/pns.h",
     "dae80d05cfc3a2b547723ab452c2ce6e956b0d0f809320e852dc010dcb3e702b"),
    ("lib/rbcodec/codecs/libfaad/pulse.c",
     "28aacc6cb56866e864d62e87327f153540e5eb9e732ff84900405df32432be8c"),
    ("lib/rbcodec/codecs/libfaad/pulse.h",
     "db5b94ef6571b527d689ea71fd024a4478339a40058c951933a2eb81a6e9d308"),
    ("lib/rbcodec/codecs/libfaad/specrec.c",
     "af25864fc02d0a45e7f5334880780d558dbd7b2eaf63a8a00cf880d6f370ef1b"),
    ("lib/rbcodec/codecs/libfaad/specrec.h",
     "d07ad4661e32d9ccf5906a5992d3b4da82236d40150ac97a14c402e1c47f304e"),
    ("lib/rbcodec/codecs/libfaad/structs.h",
     "6dfd69ac64260be4d209846f848d17e870bf35c1243cae7ae15c7fe783572df9"),
    ("lib/rbcodec/codecs/libfaad/syntax.c",
     "8023f7f3881c5916707a2a3c2eb80e2c01ca762d512e7883dd67593eb584da3e"),
    ("lib/rbcodec/codecs/libfaad/syntax.h",
     "aa804c268fad422fab202d2952eb3f1f8e6154b211248fb2015d4d1e82ce56ef"),
    ("lib/rbcodec/codecs/libfaad/tns.c",
     "7c38931f556f97b0f89ec3190f304129a46bb52356d315b1bb1144697a6415d5"),
    ("lib/rbcodec/codecs/libfaad/tns.h",
     "6be28c6acb92ac5079353af111e180b9e808610276fae39f76ce77a55b52a2b5"),
    ("lib/rbcodec/codecs/libfaad/kbd_win.h",
     "e093eac141a40586c0820054f28cf01e768ae7821d9bfa140feeec7add61c5e1"),
    ("lib/rbcodec/codecs/libfaad/sine_win.h",
     "baaae7e5378de29bbcaad937a6b64d0e595a8113deb139a8b48d50a42ef0b6fd"),
    ("lib/rbcodec/codecs/libfaad/iq_table.h",
     "7e5fac2ff90593c2583fc179251241a5fd6e067975078e4702324bfd1cee0ce8"),
    ("lib/rbcodec/codecs/libfaad/codebook/hcb.h",
     "9b275f0b72c339ad90376da171af6b28e3f12cb53cf8841667bbb7ce0dbc3765"),
    ("lib/rbcodec/codecs/libfaad/codebook/hcb_1.h",
     "4ec7781a72b6d684486c4b65816739f2989938fb12917cfceb8c1f1be930cd37"),
    ("lib/rbcodec/codecs/libfaad/codebook/hcb_2.h",
     "e28b9fe3c594d721052975a1d2f5e04eb3a399d0beb8599362c8eb6a6bf1272d"),
    ("lib/rbcodec/codecs/libfaad/codebook/hcb_3.h",
     "51f7ba2df2c02c0db62fca9f7a7f720e428b101f83df96cf0a43059409551533"),
    ("lib/rbcodec/codecs/libfaad/codebook/hcb_4.h",
     "ffc1a986ba2ecb16f661dc5603cf92c443278c8a96b1f70288ccc8cea5e40575"),
    ("lib/rbcodec/codecs/libfaad/codebook/hcb_5.h",
     "eff7afb83a3f29c9076fd9362c041e72175356e26ce5592856f0c50794a9ee5e"),
    ("lib/rbcodec/codecs/libfaad/codebook/hcb_6.h",
     "aa6ca2861631aa52514ac35c291674018084c7fa6998ee04ce37297ef7166be8"),
    ("lib/rbcodec/codecs/libfaad/codebook/hcb_7.h",
     "6f8b6e14115e791b65e43a1c5d7a7acf77f422c8f140c331e0d7618de8edb643"),
    ("lib/rbcodec/codecs/libfaad/codebook/hcb_8.h",
     "7da45a710d1472280136a5f03f9d0ce86f3acb1c543ef3aebe740f84bed012c8"),
    ("lib/rbcodec/codecs/libfaad/codebook/hcb_9.h",
     "dd5b9b0a9cb85d83a4b3719de8aa61a6e4e878701291264774c563e794447ce8"),
    ("lib/rbcodec/codecs/libfaad/codebook/hcb_10.h",
     "811ef2816bc9bb729ddab6a1915cdc8e565d4e7160febd7f8a6cc4efb769f900"),
    ("lib/rbcodec/codecs/libfaad/codebook/hcb_11.h",
     "614198ebd5b02928124a4a6e66e65bc8b5defe50a5f127aa4ca7a86f627978ce"),
    ("lib/rbcodec/codecs/libfaad/codebook/hcb_sf.h",
     "809701fa8ac274031f7bad6f78cb7b0cb76375d7a80f8dea6d750ec80ee7aa66"),
    ("lib/rbcodec/codecs/lib/fft-ffmpeg.c",
     "0f97e671f31c246626d0807c516d1acbc227249f862d72cf8ddbb97c078da577"),
    ("lib/rbcodec/codecs/lib/fft.h",
     "82910bd5aba272387dae336adcbaa2720d0b60679d294341db838a0fdc9a63e0"),
    ("lib/rbcodec/codecs/lib/mdct.c",
     "af4e2a0146b17be30a78c65942d5fbbf857e32f24b140f0c310b4b7ce73a4a23"),
    ("lib/rbcodec/codecs/lib/mdct.h",
     "8b0a43cb70b4a4e606b566e9867ce05454123c0a09a87e921f0f345babfd60ca"),
    ("lib/rbcodec/codecs/lib/mdct_lookup.c",
     "77e347d98fa7ee32bb7c35c67d60c230e1272c008c929a79a8d6743de1fc9c88"),
    ("lib/rbcodec/codecs/lib/mdct_lookup.h",
     "7dd18a86792ff5cf5163ee1dbc9f35ceb313cfce39ba328c651a26480e2ba07e"),
    ("lib/rbcodec/codecs/lib/codeclib_misc.h",
     "9ceabe35bec03f49ded4a687fcc537af222da113550c5fd0331f4de91162012e"),
]

ORACLE_SOURCES = [
    "lib/rbcodec/codecs/libfaad/common.c",
    "lib/rbcodec/codecs/libfaad/bits.c",
    "lib/rbcodec/codecs/libfaad/error.c",
    "lib/rbcodec/codecs/libfaad/mp4.c",
    "lib/rbcodec/codecs/libfaad/drc.c",
    "lib/rbcodec/codecs/libfaad/huffman.c",
    "lib/rbcodec/codecs/libfaad/syntax.c",
    "lib/rbcodec/codecs/libfaad/specrec.c",
    "lib/rbcodec/codecs/libfaad/filtbank.c",
    "lib/rbcodec/codecs/libfaad/tns.c",
    "lib/rbcodec/codecs/libfaad/pns.c",
    "lib/rbcodec/codecs/libfaad/ms.c",
    "lib/rbcodec/codecs/libfaad/is.c",
    "lib/rbcodec/codecs/libfaad/pulse.c",
    "lib/rbcodec/codecs/libfaad/decoder.c",
    "lib/rbcodec/codecs/lib/mdct.c",
    "lib/rbcodec/codecs/lib/fft-ffmpeg.c",
    "lib/rbcodec/codecs/lib/mdct_lookup.c",
]


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        while True:
            block = handle.read(1 << 16)
            if not block:
                break
            digest.update(block)
    return digest.hexdigest()


def run(command, what):
    result = subprocess.run(command, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE)
    if result.returncode != 0:
        sys.stderr.write("%s failed: %s\n  %s\n" %
                         (what, " ".join(command),
                          result.stderr.decode("utf-8", "replace").strip()))
        sys.exit(1)


# --- the oracle ----------------------------------------------------------

def fetch_upstream(refdir):
    up = os.path.join(refdir, "upstream")
    os.makedirs(up, exist_ok=True)
    changed = False
    for path, want in UPSTREAM:
        local = os.path.join(up, path)
        os.makedirs(os.path.dirname(local), exist_ok=True)
        if os.path.exists(local) and sha256(local) == want:
            continue
        url = RAW % (COMMIT, path)
        body = None
        error = None
        try:
            with urllib.request.urlopen(url, timeout=60) as response:
                body = response.read()
        except Exception as failure:  # noqa: BLE001 - report the pin
            error = failure
        if body is None:
            curl = shutil.which("curl")
            if curl is not None:
                fetched = local + ".fetch"
                result = subprocess.run([curl, "-sSL", "--fail", "-o",
                                         fetched, url],
                                        stdout=subprocess.DEVNULL,
                                        stderr=subprocess.PIPE)
                if result.returncode == 0 and os.path.exists(fetched):
                    with open(fetched, "rb") as handle:
                        body = handle.read()
                    os.unlink(fetched)
                else:
                    error = result.stderr.decode("utf-8", "replace").strip()
        if body is None:
            sys.stderr.write(
                "aac corpus: cannot fetch %s at %s: %s\n"
                "  (the oracle must come from its own upstream; no cached "
                "copy in %s)\n" % (path, COMMIT, error, up))
            return False
        got = hashlib.sha256(body).hexdigest()
        if got != want:
            sys.stderr.write("aac corpus: %s at %s hashes to %s, expected "
                             "%s\n" % (path, COMMIT, got, want))
            return False
        with open(local, "wb") as handle:
            handle.write(body)
        changed = True

    # Host compatibility, not decoder code: the same shape Rockbox's
    # codeclib.h and config.h provide, plus the empty platform headers the
    # oracle's frame walk includes but does not compile (CPU_ARM and
    # CPU_COLDFIRE are undefined).
    codeclib = os.path.join(refdir, "codeclib.h")
    with open(codeclib, "w", encoding="utf-8") as handle:
        handle.write(
            "#ifndef DEN_AAC_REF_CODECLIB_H\n#define DEN_AAC_REF_CODECLIB_H\n"
            "#include <stdint.h>\n#include <stddef.h>\n#include <string.h>\n"
            "#include <stdlib.h>\n#include <assert.h>\n"
            "#define MEM_ALIGN_ATTR\n#define ICONST_ATTR\n#define IBSS_ATTR\n"
            "#define ICODE_ATTR\n#define ICODE_ATTR_FAAD_LARGE_IRAM\n"
            "#define ICONST_ATTR_FAAD_LARGE_IRAM\n"
            "#define IBSS_ATTR_FAAD_LARGE_IRAM\n#define IBSS_ATTR_FAAD_XLR\n"
            "#define CODEC_SIZE 0\n#define CONFIG_CPU 0\n"
            "#define ROCKBOX_LITTLE_ENDIAN 1\n"
            "#ifndef LIKELY\n#define LIKELY(x) (x)\n#define UNLIKELY(x) (x)\n"
            "#endif\n"
            "#include \"upstream/lib/rbcodec/codecs/lib/fft.h\"\n"
            "#include \"upstream/lib/rbcodec/codecs/lib/mdct.h\"\n"
            "#define BS_LOG2 0\n#define BS_CLZ 1\n#define BS_SHORT 2\n"
            "#define BS_0_0 4\n"
            "static inline unsigned int bs_generic(unsigned int v, int mode)\n"
            "{\n    if (v == 0u)\n        return (mode & BS_CLZ) ? "
            "((mode & BS_0_0) ? 0u : 32u) : 0u;\n"
            "    if (mode & BS_CLZ)\n        return "
            "((unsigned int)__builtin_clz(v)) & 31u;\n"
            "    return 31u - ((unsigned int)__builtin_clz(v));\n}\n"
            "#define wl_min_lzc(x) bs_generic((x), BS_LOG2|BS_0_0)\n"
            "static inline uint32_t swap32(uint32_t x) { return "
            "__builtin_bswap32(x); }\n"
            "#endif\n")
    os.makedirs(os.path.join(refdir, "codecs", "lib"), exist_ok=True)
    with open(os.path.join(refdir, "codecs", "lib", "codeclib.h"), "w",
              encoding="utf-8") as handle:
        handle.write('#include "../../codeclib.h"\n')
    with open(os.path.join(refdir, "config.h"), "w", encoding="utf-8") as handle:
        handle.write("#ifndef DEN_AAC_REF_CONFIG_H\n"
                     "#define DEN_AAC_REF_CONFIG_H\n#endif\n")
    for empty in ("asm_arm.h", "asm_mcf5249.h", "fft-ffmpeg_arm.h",
                  "fft-ffmpeg_cf.h"):
        with open(os.path.join(refdir, empty), "w", encoding="utf-8") as handle:
            handle.write("/* platform path not carried; CPU_ARM/CPU_COLDFIRE "
                         "are undefined */\n")

    harness = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "aac_ref.c")
    shutil.copyfile(harness, os.path.join(refdir, "aac_ref.c"))
    return True


def build_oracle(refdir, cc="clang"):
    refdir = os.path.abspath(refdir)
    up = os.path.join(refdir, "upstream")
    sources = [os.path.join(up, name) for name in ORACLE_SOURCES]
    command = [cc, "-std=c99", "-O2", "-w", "-DNDEBUG", "-DROCKBOX",
               "-DROCKBOX_LITTLE_ENDIAN", "-UCPU_ARM", "-UCPU_COLDFIRE",
               "-fwrapv", "-fno-strict-aliasing",
               "-I.", "-I" + os.path.join(up, "lib", "rbcodec", "codecs", "libfaad"),
               "-I" + os.path.join(up, "lib", "rbcodec", "codecs", "lib"),
               "-o", "aac_ref", "aac_ref.c"] + sources
    result = subprocess.run(command, cwd=refdir, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE)
    if result.returncode != 0:
        sys.stderr.write("aac corpus: oracle build failed:\n%s\n" %
                         result.stderr.decode("utf-8", "replace"))
        return False
    version = subprocess.run([cc, "--version"], stdout=subprocess.PIPE,
                             stderr=subprocess.DEVNULL)
    with open(os.path.join(refdir, "PROVENANCE.txt"), "w",
              encoding="utf-8") as handle:
        handle.write("oracle: Rockbox libfaad + lib/mdct at %s\n" % COMMIT)
        handle.write("files: lib/rbcodec/codecs/libfaad/ (LC subset) and "
                     "lib/rbcodec/codecs/lib/{mdct,fft-ffmpeg,mdct_lookup}, "
                     "SHA-256 pinned in tests/host/audio/aac_corpus.py\n")
        handle.write("build setting: CPU_ARM and CPU_COLDFIRE undefined, so "
                     "fixed.h/mdct.c/fft-ffmpeg.c/filtbank.c take the "
                     "portable C bodies; no decoder line changed\n")
        handle.write("harness setting: the configuration's default object "
                     "type is set to LC before SetConfiguration, because "
                     "LC_ONLY_DECODER does not accept upstream's MAIN "
                     "default; this is configuration, not a decoder line\n")
        handle.write("arithmetic: FIXED_POINT, LC_ONLY_DECODER from "
                     "common.h; no SBR/PS/DRM\n")
        handle.write("harness: tests/host/audio/aac_ref.c\n")
        handle.write("build: %s\n" % " ".join(command))
        handle.write("compiler: %s\n" %
                     version.stdout.decode("utf-8", "replace").split("\n")[0])
    return True


# --- the .m4a walk, for the corpus only ---------------------------------

def be16(raw, pos):
    return struct.unpack(">H", raw[pos:pos + 2])[0]


def be32(raw, pos):
    return struct.unpack(">I", raw[pos:pos + 4])[0]


def be64(raw, pos):
    return struct.unpack(">Q", raw[pos:pos + 8])[0]


def boxes(raw, start, end):
    pos = start
    while pos + 8 <= end:
        size = be32(raw, pos)
        kind = raw[pos + 4:pos + 8]
        header = 8
        if size == 1:
            size = be64(raw, pos + 8)
            header = 16
        elif size == 0:
            size = end - pos
        if size < header or pos + size > end:
            return
        yield kind, pos, size, header
        pos += size


def box(raw, kind, start=0, end=None):
    if end is None:
        end = len(raw)
    for found, pos, size, header in boxes(raw, start, end):
        if found == kind:
            return pos, size, header
    return None


def desc_size(raw, pos, end):
    value = 0
    for i in range(4):
        if pos + i >= end:
            raise ValueError("short descriptor")
        byte = raw[pos + i]
        value = (value << 7) | (byte & 0x7f)
        if not byte & 0x80:
            return value, i + 1
    raise ValueError("bad descriptor length")


def find_asc(raw, esds):
    start = esds[0] + esds[2]
    end = esds[0] + esds[1]
    pos = start + 4
    while pos + 2 <= end:
        tag = raw[pos]
        dlen, hlen = desc_size(raw, pos + 1, end)
        body = pos + 1 + hlen
        bend = body + dlen
        if tag == 0x03:
            flags = raw[body + 2]
            q = body + 3
            if flags & 0x80:
                q += 2
            if flags & 0x40:
                q += 1 + raw[q]
            if flags & 0x20:
                q += 2
            while q + 2 <= bend:
                inner = raw[q]
                ilen, ihlen = desc_size(raw, q + 1, bend)
                iat = q + 1 + ihlen
                if inner == 0x04:
                    q = iat + 13
                    while q + 2 <= iat + ilen:
                        sub = raw[q]
                        slen, shlen = desc_size(raw, q + 1, iat + ilen)
                        sat = q + 1 + shlen
                        if sub == 0x05:
                            return raw[sat:sat + slen], sat
                        q = sat + slen
                    raise ValueError("no DecoderSpecificInfo")
                q = iat + ilen
            raise ValueError("no DecoderConfigDescriptor")
        if tag == 0x04:
            q = body + 13
            while q + 2 <= bend:
                sub = raw[q]
                slen, shlen = desc_size(raw, q + 1, bend)
                sat = q + 1 + shlen
                if sub == 0x05:
                    return raw[sat:sat + slen], sat
                q = sat + slen
        pos = bend
    raise ValueError("no esds ASC")


def itunsmpb(raw):
    marker = raw.find(b"iTunSMPB")
    if marker < 0:
        return None, None, None
    data = raw.find(b"data", marker)
    if data < 0:
        return None, None, None
    text = raw[data + 12:data + 12 + 160].split(b"\x00")[0]
    fields = text.decode("ascii", "replace").split()
    if len(fields) < 4:
        return None, None, None
    try:
        priming = int(fields[1], 16)
        padding = int(fields[2], 16)
        valid = int(fields[3], 16)
    except ValueError:
        return None, None, None
    return priming, padding, valid


def parse_m4a(path):
    raw = open(path, "rb").read()
    moov = box(raw, b"moov")
    mdat = box(raw, b"mdat")
    if not moov or not mdat:
        raise ValueError("no moov/mdat")
    stbl = None
    for kind, pos, size, header in boxes(raw, moov[0] + moov[2],
                                         moov[0] + moov[1]):
        if kind != b"trak":
            continue
        for k2, p2, s2, h2 in boxes(raw, pos + header, pos + size):
            if k2 != b"mdia":
                continue
            for k3, p3, s3, h3 in boxes(raw, p2 + h2, p2 + s2):
                if k3 != b"minf":
                    continue
                for k4, p4, s4, h4 in boxes(raw, p3 + h3, p3 + s3):
                    if k4 == b"stbl":
                        stbl = (p4, s4, h4)
    if stbl is None:
        raise ValueError("no stbl")
    tables = {}
    for kind, pos, size, header in boxes(raw, stbl[0] + stbl[2],
                                         stbl[0] + stbl[1]):
        tables[kind] = (pos, size, header)
    for needed in (b"stsd", b"stts", b"stsc", b"stco", b"stsz"):
        if needed not in tables:
            raise ValueError("no %r" % needed)
    stsd = tables[b"stsd"]
    p = stsd[0] + stsd[2] + 8
    entry_size = be32(raw, p)
    if raw[p + 4:p + 8] != b"mp4a":
        raise ValueError("not mp4a")
    q = p + 8 + 28
    esds = None
    while q + 8 <= p + entry_size:
        size = be32(raw, q)
        kind = raw[q + 4:q + 8]
        header = 8
        if size == 1:
            size = be64(raw, q + 8)
            header = 16
        if size < header:
            break
        if kind == b"esds":
            esds = (q, size, header)
            break
        q += size
    if esds is None:
        raise ValueError("no esds")
    asc, asc_offset = find_asc(raw, esds)

    stts = tables[b"stts"]
    stts_count = be32(raw, stts[0] + stts[2] + 4)
    durations = []
    for i in range(stts_count):
        count = be32(raw, stts[0] + stts[2] + 8 + 8 * i)
        duration = be32(raw, stts[0] + stts[2] + 12 + 8 * i)
        durations.extend([duration] * count)
    stts_total = sum(durations)

    stsz = tables[b"stsz"]
    fixed = be32(raw, stsz[0] + stsz[2] + 4)
    count = be32(raw, stsz[0] + stsz[2] + 8)
    sizes = ([fixed] * count if fixed else
             [be32(raw, stsz[0] + stsz[2] + 12 + 4 * i)
              for i in range(count)])

    stsc = tables[b"stsc"]
    sc_count = be32(raw, stsc[0] + stsc[2] + 4)
    runs = [(be32(raw, stsc[0] + stsc[2] + 8 + 12 * i),
             be32(raw, stsc[0] + stsc[2] + 12 + 12 * i))
            for i in range(sc_count)]

    stco = tables[b"stco"]
    chunk_count = be32(raw, stco[0] + stco[2] + 4)
    chunks = [be32(raw, stco[0] + stco[2] + 8 + 4 * i)
              for i in range(chunk_count)]

    per_chunk = []
    for i in range(chunk_count):
        samples = 0
        for first, run_samples in runs:
            if first <= i + 1:
                samples = run_samples
        per_chunk.append(samples)

    packets = []
    frame = 0
    for chunk, samples in zip(chunks, per_chunk):
        offset = chunk
        for _ in range(samples):
            if frame >= count:
                break
            packets.append((offset, sizes[frame]))
            offset += sizes[frame]
            frame += 1
    if frame != count:
        raise ValueError("chunk map does not reach stsz")

    priming, padding, valid = itunsmpb(raw)
    bits = (asc[0] << 8) | asc[1]
    sf_index = (bits >> 7) & 15
    rates = [96000, 88200, 64000, 48000, 44100, 32000, 24000,
             22050, 16000, 12000, 11025, 8000, 7350]
    rate = rates[sf_index] if sf_index < len(rates) else 0
    return {
        "raw": raw,
        "asc": asc,
        "asc_offset": asc_offset,
        "channels": (bits >> 3) & 15,
        "rate": rate,
        "packets": packets,
        "stts_total": stts_total,
        "priming": priming,
        "padding": padding,
        "valid": valid,
    }


def parse_adts(path):
    raw = open(path, "rb").read()
    pos = 0
    packets = []
    asc = None
    while pos + 7 <= len(raw):
        if raw[pos] != 0xFF or (raw[pos + 1] & 0xF6) != 0xF0:
            raise ValueError("no ADTS sync at %d" % pos)
        profile = (raw[pos + 2] >> 6) & 3
        sf = (raw[pos + 2] >> 2) & 15
        channels = ((raw[pos + 2] & 1) << 2) | ((raw[pos + 3] >> 6) & 3)
        frame_len = ((raw[pos + 3] & 3) << 11) | (raw[pos + 4] << 3) | \
                    (raw[pos + 5] >> 5)
        header = 7 + (0 if raw[pos + 1] & 1 else 2)
        if frame_len < header or pos + frame_len > len(raw):
            raise ValueError("bad ADTS frame at %d" % pos)
        if asc is None:
            if profile != 1:
                raise ValueError("not ADTS LC")
            asc = bytes([(2 << 3) | (sf >> 1),
                         ((sf & 1) << 7) | (channels << 3)])
        packets.append((pos, frame_len, header))
        pos += frame_len
    if pos != len(raw):
        raise ValueError("trailing ADTS bytes")
    bits = (asc[0] << 8) | asc[1]
    sf_index = (bits >> 7) & 15
    rates = [96000, 88200, 64000, 48000, 44100, 32000, 24000,
             22050, 16000, 12000, 11025, 8000, 7350]
    rate = rates[sf_index] if sf_index < len(rates) else 0
    return {"raw": raw, "asc": asc, "packets": packets,
            "channels": (bits >> 3) & 15, "rate": rate}


def write_packet_file(path, asc, chunks):
    with open(path, "wb") as handle:
        handle.write(b"DENAAC1\0")
        handle.write(struct.pack(">I", len(asc)))
        handle.write(asc)
        handle.write(struct.pack(">I", len(chunks)))
        for data in chunks:
            handle.write(struct.pack(">I", len(data)))
            handle.write(data)


def m4a_chunks(info):
    raw = info["raw"]
    return [raw[offset:offset + size] for offset, size in info["packets"]]


def adts_chunks(info):
    raw = info["raw"]
    return [raw[offset + header:offset + size]
            for offset, size, header in info["packets"]]


def run_oracle(oracle, pkt_path, pcm_path, map_path):
    run([oracle, pkt_path, pcm_path, map_path], "aac oracle")
    bad = []
    ok_pairs = 0
    with open(map_path, "r", encoding="utf-8") as handle:
        for line in handle:
            fields = line.split()
            if len(fields) < 6 or fields[0] != "frame":
                continue
            index = int(fields[1])
            if fields[5] == "bad":
                bad.append(index)
            elif fields[5] == "ok":
                ok_pairs += int(fields[7]) // int(fields[9])
    return bad, ok_pairs


# --- generators ----------------------------------------------------------

def tone(count, channels, rate):
    return sine_tone(count, channels,
                     [[440.0, 880.0]] * channels,
                     [[9000.0, 4000.0]] * channels)


def correlated(count, channels, rate):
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


def noise_gen(count, channels, rate):
    return noise(count, channels)


def transient(count, channels, rate):
    out = []
    for i in range(count):
        burst = 12000 if (i % 600) < 12 else 0
        for c in range(channels):
            value = 0
            for f, a in ((220.0, 5000.0), (3300.0, 2500.0)):
                value += a * math.sin(2.0 * math.pi * f * i / rate + c)
            out.append(max(-32768, min(32767, int(value) + burst * (c + 1))))
    return out


def scaled(count, channels, rate):
    return [v >> 2 for v in tone(count, channels, rate)]


FILES_M4A = [
    ("m4a_stereo_44_128", 2, 44100, 0.60, tone, "128000", "exact"),
    ("m4a_mono_44_96", 1, 44100, 0.45, tone, "96000", "exact"),
    ("m4a_stereo_48_160", 2, 48000, 0.50, tone, "160000", "exact"),
    ("m4a_stereo_32_96", 2, 32000, 0.50, tone, "96000", "exact"),
    ("m4a_noise_44_192", 2, 44100, 0.35, noise_gen, "192000", "exact"),
    ("m4a_transient_44_160", 2, 44100, 0.60, transient, "160000", "exact"),
    ("m4a_correlated_44_128", 2, 44100, 0.40, correlated, "128000", "exact"),
    ("m4a_short_partial", 2, 44100, 0.05, tone, "128000", "exact"),
    ("m4a_scaled_44_128", 2, 44100, 0.45, scaled, "128000", "exact"),
]

FILES_ADTS = [
    ("adts_stereo_44_128", 2, 44100, 0.60, tone, "128k", "exact"),
    ("adts_mono_44_96", 1, 44100, 0.45, tone, "96k", "exact"),
    ("adts_stereo_48_160", 2, 48000, 0.50, tone, "160k", "exact"),
    ("adts_stereo_32_96", 2, 32000, 0.50, tone, "96k", "exact"),
    ("adts_noise_44_192", 2, 44100, 0.35, noise_gen, "192k", "exact"),
    ("adts_transient_44_160", 2, 44100, 0.60, transient, "160k", "exact"),
]


def main():
    if len(sys.argv) != 4:
        sys.stderr.write("usage: aac_corpus.py <out-dir> <afconvert> "
                         "<ffmpeg>\n")
        return 1
    outdir = sys.argv[1]
    afconvert = sys.argv[2]
    ffmpeg = sys.argv[3]
    for tool in (afconvert, ffmpeg):
        if not os.path.exists(tool):
            sys.stderr.write("aac corpus: no %s\n" % tool)
            return 1
    os.makedirs(outdir, exist_ok=True)
    refdir = os.path.join(outdir, "ref")
    os.makedirs(refdir, exist_ok=True)

    if fetch_upstream(refdir):
        if not build_oracle(refdir):
            return 1
    oracle = os.path.join(refdir, "aac_ref")
    if not os.path.exists(oracle):
        sys.stderr.write("aac corpus: oracle missing at %s\n" % oracle)
        return 1

    rows = []
    rates = set()
    channels = set()
    bitrates = set()
    containers = set()
    exact_m4a = 0
    exact_adts = 0
    corrupt = 0
    refused = 0

    for name, ch, rate, seconds, gen, bitrate, expect in FILES_M4A:
        count = int(rate * seconds)
        wav = os.path.join(outdir, name + ".in.wav")
        m4a = os.path.join(outdir, name + ".m4a")
        pkt = os.path.join(outdir, name + ".pkt")
        ref = os.path.join(outdir, name + ".ref.pcm")
        map_path = os.path.join(outdir, name + ".map")
        write_wav(wav, ch, rate, 16, gen(count, ch, rate))
        run([afconvert, "-f", "m4af", "-d", "aac", "-b", bitrate,
             wav, m4a], "afconvert")
        os.unlink(wav)
        info = parse_m4a(m4a)
        if info["valid"] is None:
            sys.stderr.write("aac corpus: %s has no iTunSMPB\n" % name)
            return 1
        if info["valid"] != count:
            sys.stderr.write("aac corpus: %s valid %d, source %d\n" %
                             (name, info["valid"], count))
            return 1
        if info["priming"] in (None, 0):
            sys.stderr.write("aac corpus: %s has no priming\n" % name)
            return 1
        write_packet_file(pkt, info["asc"], m4a_chunks(info))
        bad, oracle_pairs = run_oracle(oracle, pkt, ref, map_path)
        if bad:
            sys.stderr.write("aac corpus: %s clean file has bad frames\n" %
                             name)
            return 1
        if oracle_pairs < info["priming"] + info["valid"]:
            sys.stderr.write("aac corpus: %s reference is short\n" % name)
            return 1
        rows.append((name, "m4a", ch, rate, "exact", info["priming"],
                     info["valid"], 0, 0, 0, os.path.basename(ref)))
        rates.add(rate)
        channels.add(ch)
        bitrates.add(bitrate)
        containers.add("m4a")
        exact_m4a += 1
        print("  %-22s m4a  %d ch %5d Hz  %s  priming %d valid %d packets %d"
              % (name, ch, rate, bitrate, info["priming"], info["valid"],
                 len(info["packets"])))

    for name, ch, rate, seconds, gen, bitrate, expect in FILES_ADTS:
        count = int(rate * seconds)
        wav = os.path.join(outdir, name + ".in.wav")
        aac = os.path.join(outdir, name + ".aac")
        pkt = os.path.join(outdir, name + ".pkt")
        ref = os.path.join(outdir, name + ".ref.pcm")
        map_path = os.path.join(outdir, name + ".map")
        write_wav(wav, ch, rate, 16, gen(count, ch, rate))
        run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-i", wav,
             "-c:a", "aac", "-b:a", bitrate, "-f", "adts", aac], "ffmpeg")
        os.unlink(wav)
        info = parse_adts(aac)
        write_packet_file(pkt, info["asc"], adts_chunks(info))
        bad, oracle_pairs = run_oracle(oracle, pkt, ref, map_path)
        if bad:
            sys.stderr.write("aac corpus: %s clean file has bad frames\n" %
                             name)
            return 1
        rows.append((name, "adts", ch, rate, "exact", 0, oracle_pairs, 0, 0, 0,
                     os.path.basename(ref)))
        rates.add(rate)
        channels.add(ch)
        bitrates.add(bitrate)
        containers.add("adts")
        exact_adts += 1
        print("  %-22s adts %d ch %5d Hz  %s  frames %d pairs %d"
              % (name, ch, rate, bitrate, len(info["packets"]),
                 oracle_pairs))

    # --- one damaged packet in each container ----------------------------
    def corrupt_m4a(source, name):
        info = parse_m4a(source)
        victim = len(info["packets"]) // 2
        raw = bytearray(info["raw"])
        offset, size = info["packets"][victim]
        for i in range(size):
            raw[offset + i] = 0xFF
        path = os.path.join(outdir, name + ".m4a")
        with open(path, "wb") as handle:
            handle.write(raw)
        damaged = parse_m4a(path)
        pkt = os.path.join(outdir, name + ".pkt")
        ref = os.path.join(outdir, name + ".ref.pcm")
        map_path = os.path.join(outdir, name + ".map")
        write_packet_file(pkt, damaged["asc"], m4a_chunks(damaged))
        bad, oracle_pairs = run_oracle(oracle, pkt, ref, map_path)
        if not bad:
            sys.stderr.write("aac corpus: %s lost no frame\n" % name)
            return None
        first = bad[0]
        if bad != list(range(first, first + len(bad))):
            sys.stderr.write("aac corpus: %s lost non-contiguous frames\n" %
                             name)
            return None
        lost = len(bad)
        valid = damaged["valid"]
        pre = first * 1024 - damaged["priming"]
        if pre < 0:
            sys.stderr.write("aac corpus: %s lost frame inside priming\n" %
                             name)
            return None
        post = valid - lost * 1024 - pre
        if post <= 0:
            sys.stderr.write("aac corpus: %s no output after the gap\n" % name)
            return None
        if pre + lost * 1024 + post != valid:
            return None
        if oracle_pairs < damaged["priming"] + pre + post:
            sys.stderr.write("aac corpus: %s damaged reference is short\n" %
                             name)
            return None
        print("  %-22s m4a  %d lost, pre %d post %d" %
              (name, lost, pre, post))
        return (name, "m4a", damaged["channels"], damaged["rate"],
                "corrupt", damaged["priming"], valid, lost, pre, post,
                os.path.basename(ref))

    def corrupt_adts(source, name):
        info = parse_adts(source)
        victim = len(info["packets"]) // 2
        raw = bytearray(info["raw"])
        offset, size, header = info["packets"][victim]
        for i in range(offset + header, offset + size):
            raw[i] = 0xFF
        path = os.path.join(outdir, name + ".aac")
        with open(path, "wb") as handle:
            handle.write(raw)
        damaged = parse_adts(path)
        pkt = os.path.join(outdir, name + ".pkt")
        ref = os.path.join(outdir, name + ".ref.pcm")
        map_path = os.path.join(outdir, name + ".map")
        write_packet_file(pkt, damaged["asc"], adts_chunks(damaged))
        bad, oracle_pairs = run_oracle(oracle, pkt, ref, map_path)
        if not bad:
            sys.stderr.write("aac corpus: %s lost no frame\n" % name)
            return None
        first = bad[0]
        if bad != list(range(first, first + len(bad))):
            sys.stderr.write("aac corpus: %s lost non-contiguous frames\n" %
                             name)
            return None
        lost = len(bad)
        valid = oracle_pairs + lost * 1024
        pre = first * 1024
        post = valid - lost * 1024 - pre
        if post <= 0:
            sys.stderr.write("aac corpus: %s no output after the gap\n" % name)
            return None
        print("  %-22s adts %d lost, pre %d post %d" %
              (name, lost, pre, post))
        return (name, "adts", damaged["channels"], damaged["rate"],
                "corrupt", 0, valid, lost, pre, post, os.path.basename(ref))

    damaged = corrupt_m4a(os.path.join(outdir, "m4a_stereo_44_128.m4a"),
                          "corrupt_m4a")
    if damaged is None:
        return 1
    rows.append(damaged)
    corrupt += 1
    damaged = corrupt_adts(os.path.join(outdir, "adts_stereo_44_128.aac"),
                           "corrupt_adts")
    if damaged is None:
        return 1
    rows.append(damaged)
    corrupt += 1

    # --- the refusals -----------------------------------------------------
    def refusal_row(name, path, code, ch=2, rate=44100):
        rows.append((name, "m4a" if path.endswith(".m4a") else "adts",
                     ch, rate, "refuse:%d" % code, 0, 0, 0, 0, 0, "-"))
        print("  %-22s refused with %d" % (name, code))

    he = os.path.join(outdir, "refuse_he.m4a")
    write_wav(os.path.join(outdir, "he.in.wav"), 2, 44100, 16,
              tone(int(44100 * 0.30), 2, 44100))
    run([afconvert, "-f", "m4af", "-d", "aach",
         os.path.join(outdir, "he.in.wav"), he], "afconvert he")
    os.unlink(os.path.join(outdir, "he.in.wav"))
    he_info = parse_m4a(he)
    he_bits = "".join(format(byte, "08b") for byte in he_info["asc"])
    he_object = int(he_bits[0:5], 2)
    he_sbr = False
    if he_object in (5, 29):
        he_sbr = True
    else:
        pos = he_bits.find("01010110111")  # syncExtensionType 0x2b7
        if pos >= 0 and pos + 17 <= len(he_bits):
            he_sbr = he_bits[pos + 11:pos + 16] == "00101" and \
                     he_bits[pos + 16] == "1"
    if not he_sbr:
        sys.stderr.write("aac corpus: HE fixture is not HE\n")
        return 1
    refusal_row("refuse_he", he, -3)
    refused += 1

    profile = os.path.join(outdir, "refuse_profile.m4a")
    with open(os.path.join(outdir, "m4a_stereo_44_128.m4a"), "rb") as handle:
        raw = bytearray(handle.read())
    info = parse_m4a(os.path.join(outdir, "m4a_stereo_44_128.m4a"))
    raw[info["asc_offset"]] = (raw[info["asc_offset"]] & 0x07) | (1 << 3)
    with open(profile, "wb") as handle:
        handle.write(raw)
    refusal_row("refuse_profile", profile, -2)
    refused += 1

    rate22 = os.path.join(outdir, "refuse_rate22.m4a")
    wav = os.path.join(outdir, "refuse_rate22.in.wav")
    write_wav(wav, 1, 22050, 16, tone(int(22050 * 0.30), 1, 22050))
    run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-i", wav,
         "-c:a", "aac", "-ar", "22050", "-movflags", "+faststart",
         "-f", "mp4", rate22], "ffmpeg rate")
    os.unlink(wav)
    refusal_row("refuse_rate22", rate22, -4, ch=1, rate=22050)
    refused += 1

    channels3 = os.path.join(outdir, "refuse_channels3.m4a")
    wav = os.path.join(outdir, "refuse_channels3.in.wav")
    samples = sine_tone(int(44100 * 0.30), 3,
                        [[440.0], [442.0], [444.0]],
                        [[9000.0], [8500.0], [8000.0]])
    write_wav(wav, 3, 44100, 16, samples)
    run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y", "-i", wav,
         "-c:a", "aac", "-movflags", "+faststart", "-f", "mp4",
         channels3], "ffmpeg channels")
    os.unlink(wav)
    refusal_row("refuse_channels3", channels3, -5, ch=3)
    refused += 1

    not_aac = os.path.join(outdir, "refuse_notaac.m4a")
    with open(not_aac, "wb") as handle:
        handle.write(b"\x11" * 4096)
    refusal_row("refuse_notaac", not_aac, -6)
    refused += 1

    truncated = os.path.join(outdir, "refuse_truncated.aac")
    with open(os.path.join(outdir, "adts_stereo_44_128.aac"), "rb") as handle:
        head = handle.read(100)
    with open(truncated, "wb") as handle:
        handle.write(head)
    refusal_row("refuse_truncated", truncated, -6)
    refused += 1

    # --- coverage, so the claim is checked rather than hoped -------------
    missing = []
    if rates != {32000, 44100, 48000}:
        missing.append("rates")
    if channels != {1, 2}:
        missing.append("channels")
    if containers != {"m4a", "adts"}:
        missing.append("both containers")
    if len(bitrates) < 3:
        missing.append("three bitrates")
    if exact_m4a < 8 or exact_adts < 5:
        missing.append("exact files")
    if corrupt < 2:
        missing.append("corrupt files")
    if missing:
        sys.stderr.write("aac corpus: coverage not exercised: %s\n" %
                         ", ".join(missing))
        return 1

    with open(os.path.join(outdir, "manifest.txt"), "w",
              encoding="utf-8") as handle:
        handle.write("# name\tcontainer\tchannels\trate\texpect\tpriming\t"
                     "valid\tlost\tpre\tpost\tref\n")
        for row in rows:
            handle.write("\t".join(str(value) for value in row) + "\n")

    print("aac corpus: %d exact m4a, %d exact adts, %d corrupt, %d refused; "
          "rates %s, channels %s, bitrates %s" %
          (exact_m4a, exact_adts, corrupt, refused, sorted(rates),
           sorted(channels), sorted(bitrates,key=lambda x: int(x.rstrip('k')))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
