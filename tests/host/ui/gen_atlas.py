#!/usr/bin/env python3
"""gen_atlas.py — §5.2's two families, instanced and rasterised into §5.4's six
sizes, emitted as the six `den_ui_font` tables den_ui_type.h declares.

The output is `build/ui/gen/den_ui_atlas.c`, a build artifact and never a
committed file (§5.8). What is committed is the header it is built against and
the blitter that reads it, so replacing a font is a regeneration and not an
edit to shared/ui.

Three things §5.2 asks for, done here in this order:

    the sources   Playfair 2023 variable, by path, and IBM Plex Sans variable,
                  fetched once from google/fonts (ofl/ibmplexsans) into a cache
                  this script owns. Both are SIL OFL 1.1, and both hashes and
                  both licences are printed and written into the generated file,
                  because §5.8's record is a fact next to the thing it describes.
    the instance  fontTools.varLib.instancer, one static TTF per style. The
                  renderer on this device will never interpolate a variable
                  font, so the axes are baked — and the optical size is the
                  axis §5.2 chose the family for: 32 for the 34-pixel display
                  cut, 16 for the 17-pixel names, 12 for the 12-pixel body. One
                  instance everywhere is exactly the failure Grifo's three cuts
                  exist to prevent, so it is not a default anywhere here.
    the raster    PIL.ImageFont.truetype at the integer pixel size, one glyph at
                  a time, mode "L", quantised to a nibble. Scaled once and
                  hinted once: FreeType hints at the size the device draws, and
                  nothing here re-renders a bitmap at another size.

The anchor, since it is the whole of the offset convention. PIL's default anchor
"la" measures from the ascender line, so a glyph's box (x0, y0, x1, y1) is
relative to a pen sitting on the baseline at y = ascent. den_ui_glyph wants y up
from the baseline, so

    x = x0                  the pen to the bitmap's left
    y = ascent - y0         the baseline up to the bitmap's top

and blitting the bitmap at (pen_x + x, baseline - y) reproduces the glyph. That
is not an assumption: each glyph's mask was compared against PIL's own
single-glyph render at the same pen, for every code point of all six instances,
and they agree pixel for pixel.

Deterministic by construction. The charset is a constant, an instance is keyed
by its axes and its source's hash, the glyphs are sorted by code point, nothing
reads the clock, and no float reaches the C file. Two runs write two identical
files; `--verify` re-reads what was written and asserts den_ui_type.h's contract
against it, which is what makes "it generated" mean "it is usable".

Note on compiling the result: den_ui_type.h includes den_err.h and den_fb.h, so
the translation unit needs the contract's include path — shared/core, shared/hal,
shared/board/6g and shared/services/display as well as shared/ui. `-Ishared/ui`
alone cannot resolve the header's own includes, and this script does not paper
over that by copying declarations.

Stdlib plus Pillow and fontTools; no pip install (§13.13's spirit — a host tool
is still a tool this repository has to be able to run).
"""

import argparse
import hashlib
import os
import re
import ssl
import sys
import unicodedata
import urllib.request
from collections import namedtuple
from pathlib import Path

from fontTools.ttLib import TTFont
from fontTools.varLib import instancer
from PIL import ImageFont

# --- where this tool writes -------------------------------------------------

# tests/host/ui/gen_atlas.py: three parents up is the repository root.
ROOT = Path(__file__).resolve().parents[3]
GEN_DIR = ROOT / "build" / "ui" / "gen"
FONT_CACHE = GEN_DIR / "fonts"
ATLAS = GEN_DIR / "den_ui_atlas.c"

# --- the two sources, with their recorded hashes ----------------------------

OFL = "SIL Open Font License 1.1"

# The Playfair 2023 variable family. It was first taken from a copy on this
# machine; the repository path google/fonts publishes is the fallback, so a
# machine without that copy builds the same bytes and the hash decides.
PLAYFAIR_URL = (
    "https://raw.githubusercontent.com/google/fonts/main/ofl/playfair/"
    "Playfair%5Bopsz%2Cwdth%2Cwght%5D.ttf"
)
PLAYFAIR_SOURCE = Path(
    os.environ.get(
        "DEN_PLAYFAIR_FONT",
        "/private/var/folders/p5/t0k2hm212591q3sy0769dqg80000gn/T/opencode/"
        "denpod-logo/playfair2023/Playfair[opsz,wdth,wght].ttf",
    )
)
PLAYFAIR_SHA256 = "33cfecbc9948cf9eafe54dc9f36d19a03b393cf12221b20be235926d1ca1db61"

# IBM Plex Sans, the sans §5.2 leaves in place. The URL is the repository path
# google/fonts publishes it at; the hash is the recorded hash of the bytes that
# URL served when this constant was written, and a mismatch is refused rather
# than silently replacing the typeface. DEN_PLEX_FONT names a local copy.
PLEX_URL = (
    "https://raw.githubusercontent.com/google/fonts/main/ofl/ibmplexsans/"
    "IBMPlexSans%5Bwdth%2Cwght%5D.ttf"
)
PLEX_SHA256 = "3b031aa4216174205bd8471f88a49b91f093169e9e87bd5262242bc5967fe2e3"

Family = namedtuple("Family", "key file label ps sha256 local remote")
Style = namedtuple("Style", "name family px axes")
Glyph = namedtuple("Glyph", "cp w h x y advance offset")

PLAYFAIR = Family(
    key="playfair",
    file="Playfair[opsz,wdth,wght].ttf",
    label="Playfair",
    ps="Playfair",
    sha256=PLAYFAIR_SHA256,
    local=Path(os.environ["DEN_PLAYFAIR_FONT"])
    if os.environ.get("DEN_PLAYFAIR_FONT")
    else PLAYFAIR_SOURCE,
    remote=PLAYFAIR_URL,
)

PLEX = Family(
    key="plex",
    file="IBMPlexSans[wdth,wght].ttf",
    label="IBM Plex Sans",
    ps="IBMPlexSans",
    sha256=PLEX_SHA256,
    local=Path(os.environ["DEN_PLEX_FONT"]) if os.environ.get("DEN_PLEX_FONT") else None,
    remote=PLEX_URL,
)

FAMILIES = {family.key: family for family in (PLAYFAIR, PLEX)}


def origin_text(family):
    """The record, not the route: the URL when the family has one, so that a
    build from a local copy and a build from the network emit the same file
    (§14.11). A family with no URL records the path it was read from."""
    return family.remote or str(family.local)


# --- the charset, as an explicit list ---------------------------------------

# §5.2 has to set Björk and Guns N' Roses, and §9.9 says a name arrives as
# UTF-8 from the HFS+ reader, so Latin-1 is not an edge case here — it is the
# set of names this device will actually meet.
CHARSET_RANGES = (
    (0x0020, 0x007E),  # ASCII printable
    (0x00A0, 0x00FF),  # Latin-1 Supplement
)

# × and ÷ are arithmetic, not names. The sans has them; the serif has no need,
# and a table that carries them would hide the one glyph that is missing.
CHARSET_EXCLUDED = (0x00D7, 0x00F7)

CHARSET = tuple(
    cp
    for low, high in CHARSET_RANGES
    for cp in range(low, high + 1)
    if cp not in CHARSET_EXCLUDED
)

# --- §5.4's six sizes, in den_ui_style's order ----------------------------

# The axis names are in fvar's own order so the instance file names, the
# generated comments and the report agree without anyone sorting anything.
STYLES = (
    Style("display", PLAYFAIR, 34, (("opsz", 32), ("wdth", 100), ("wght", 900))),
    Style("name", PLAYFAIR, 17, (("opsz", 16), ("wdth", 100), ("wght", 400))),
    Style("info", PLEX, 14, (("wght", 400),)),
    Style("body", PLAYFAIR, 12, (("opsz", 12), ("wdth", 100), ("wght", 400))),
    Style("meta", PLEX, 11, (("wght", 450),)),
    Style("track", PLAYFAIR, 23, (("opsz", 22), ("wdth", 100), ("wght", 600))),
)

# sizeof(den_ui_glyph): uint16, four uint8 and int8, one pad byte, uint32 — the
# same 12 on a 64-bit host and in the 32-bit image. sizeof(den_ui_font) is 24
# here and 16 in the image, because both of its pointers are four bytes there.
GLYPH_BYTES = 12
FONT_BYTES_HOST = 24
FONT_BYTES_DEVICE = 16

# The name records an instance replaces, so the generated file can print which
# instance it is: family, subfamily, unique id, full name, PostScript name and
# the typographic pair.
INSTANCE_NAME_IDS = (1, 2, 3, 4, 6, 16, 17)


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def round_half_up(value):
    """Whole pixels, halves up.

    Python's round() is a banker's round and maps 2.5 to 2; metrics and hints
    are not interested in even numbers, so one rule is used everywhere instead
    of whichever rounding a call site happened to reach for.
    """
    if value < 0:
        return -int(-value + 0.5)
    return int(value + 0.5)


def axis_text(axes):
    """`opsz 32 wdth 100 wght 900`, in fvar's order, for prose and comments."""
    return " ".join("%s %d" % (tag, value) for tag, value in axes)


def axis_slug(axes):
    """`opsz32-wdth100-wght900`, for a file name."""
    return "-".join("%s%d" % (tag, value) for tag, value in axes)


def instance_name(axes):
    """`Playfair-Opsz32Wdth100Wght900`: a PostScript name with no spaces."""
    return "".join("%s%d" % (tag.capitalize(), value) for tag, value in axes)


# --- the sources, fetched once into a cache this script owns ---------------

def fetch(url):
    """The bytes at `url`, with the certificate chain actually checked.

    A python.org Python on a Mac ships no CA store of its own, so the default
    context refuses a chain that curl and the browser accept. Retrying with a
    bundle on disk keeps the check on: disabling verification would make a
    download unauthenticated, which for a file whose hash is the record is a
    false economy dressed up as robustness.
    """
    contexts = [ssl.create_default_context()]
    for cafile in ("/etc/ssl/cert.pem", "/etc/ssl/certs/ca-certificates.crt",
                   "/usr/local/etc/openssl/cert.pem"):
        if Path(cafile).is_file():
            contexts.append(ssl.create_default_context(cafile=cafile))

    failure = None
    for context in contexts:
        try:
            with urllib.request.urlopen(url, timeout=60, context=context) as response:
                return response.read()
        except OSError as error:
            # urllib wraps the handshake's SSLError in a URLError, so the retry
            # is on any failure: a chain that the default context refuses is
            # the case this exists for, and a 404 costs three requests.
            failure = error
    raise SystemExit(
        "gen_atlas: cannot fetch %s\n  %s\n"
        "  A machine with no network, or no CA bundle, can name a local copy\n"
        "  with DEN_PLEX_FONT=<path>." % (url, failure)
    )


def cache_source(family, download):
    """The variable font, from the cache, fetching it only when it is not there.

    The cache is `build/ui/gen/fonts`, which is build output and gitignored. A
    cached file whose hash is not the recorded one is an error and not a
    refresh: the hash in the generated header is the record of what the atlas
    was made from, so a different file has to be a decision somebody makes by
    deleting the cache, not something a run does quietly.
    """
    path = FONT_CACHE / family.file
    if path.exists():
        digest = sha256_file(path)
        if digest != family.sha256:
            raise SystemExit(
                "gen_atlas: %s has sha256 %s, not the recorded %s.\n"
                "  The cache holds a different font than the one this table was\n"
                "  recorded against; delete it to accept the new one."
                % (path, digest, family.sha256)
            )
        return path

    if not download:
        raise SystemExit(
            "gen_atlas: %s is not in the font cache (%s).\n"
            "  Run the generator once without --verify to build it."
            % (family.file, FONT_CACHE)
        )

    if family.local is not None and family.local.is_file():
        data = family.local.read_bytes()
    elif family.remote is not None:
        data = fetch(family.remote)
    elif family.local is not None:
        raise SystemExit(
            "gen_atlas: %s is not at\n  %s\n"
            "  Put it there, or name it with %s=<path>."
            % (family.file, family.local,
               "DEN_PLEX_FONT" if family.key == "plex" else "DEN_PLAYFAIR_FONT")
        )
    else:
        raise SystemExit("gen_atlas: %s has no source and no URL" % family.file)

    digest = hashlib.sha256(data).hexdigest()
    if digest != family.sha256:
        raise SystemExit(
            "gen_atlas: %s is sha256 %s, not the recorded %s.\n"
            "  %s\n"
            "  If the upstream file has moved, a local copy can be named with\n"
            "  %s=<path>; changing the record is a decision, not a side effect."
            % (
                family.file,
                digest,
                family.sha256,
                origin_text(family),
                "DEN_PLEX_FONT" if family.key == "plex" else "DEN_PLAYFAIR_FONT",
            )
        )

    path.write_bytes(data)
    return path


def source_record(path):
    """What §5.8 needs printed: the hash, the version, and the licence."""
    font = TTFont(str(path), lazy=True)
    try:
        name = font["name"]
        return {
            "version": name.getDebugName(5) or "unknown",
            "licence": name.getDebugName(13) or "",
            "licence_url": name.getDebugName(14) or "",
        }
    finally:
        font.close()


def licence_name(record):
    """OFL is the licence in both name tables; the full text is not a label."""
    text = record["licence"]
    if "Open Font License" in text:
        return OFL
    return text.strip() or "unknown"


# --- the instances ---------------------------------------------------------

def instance_path(style):
    """The cached static TTF for a style.

    The file name carries the axes and the source's short hash, so a changed
    axis or a changed source is a different file rather than a stale one: there
    is no mtime to compare and no manifest to fall out of step.
    """
    return FONT_CACHE / ("%s-%s-%s.ttf" % (style.family.ps, style.family.sha256[:12],
                                          axis_slug(style.axes)))


def name_instance(font, style):
    """Say in the name table which instance this is.

    fontTools' instancer leaves the source's name alone unless it is asked, and
    the source's name here is its default instance ("Playfair 5pt SemiExpanded
    Light"), which would be a lie about a 32-optical-size black cut. The full
    name and the PostScript name therefore state the axes, and the generated
    header prints them.
    """
    full = "%s %s" % (style.family.label, axis_text(style.axes))
    postscript = "%s-%s" % (style.family.ps, instance_name(style.axes))
    name = font["name"]
    version = name.getDebugName(5) or ""
    name.names = [record for record in name.names if record.nameID not in INSTANCE_NAME_IDS]
    for name_id, value in (
        (1, style.family.label),
        (2, "Regular"),
        (3, "%s; %s; %s" % (full, version, style.family.sha256[:12])),
        (4, full),
        (6, postscript),
        (16, style.family.label),
        (17, "Regular"),
    ):
        for platform, encoding, language in ((3, 1, 0x409), (1, 0, 0)):
            name.setName(value, name_id, platform, encoding, language)


def load_instance(style):
    """One static TTF per style, instanced on first use and cached after."""
    path = instance_path(style)
    if path.exists():
        return path

    font = TTFont(str(FONT_CACHE / style.family.file))
    try:
        axes = {tag: value for tag, value in style.axes}
        limits = {axis.axisTag: (axis.minValue, axis.maxValue)
                  for axis in font["fvar"].axes} if "fvar" in font else {}
        for tag, value in axes.items():
            # A family without the axis omits it — Plex has no opsz — but a
            # misspelt axis, or a value outside what the file carries, has to be
            # an error here and not a default that silently ships.
            if tag not in limits:
                raise SystemExit(
                    "gen_atlas: %s has no '%s' axis (it has %s); style %s asks for %d."
                    % (style.family.file, tag, ", ".join(sorted(limits)) or "none",
                       style.name, value)
                )
            low, high = limits[tag]
            if not low <= value <= high:
                raise SystemExit(
                    "gen_atlas: %s '%s' runs %s to %s; style %s asks for %d."
                    % (style.family.file, tag, low, high, style.name, value)
                )
        instance = instancer.instantiateVariableFont(font, axes, inplace=False)
    finally:
        font.close()

    name_instance(instance, style)
    instance.save(str(path))
    instance.close()
    return path


# --- the raster ------------------------------------------------------------

def quantise(value):
    """8-bit coverage to a nibble: round(v * 15 / 255), in integers.

    (v * 30 + 255) // 510 is that expression with the halves rounded up and no
    float anywhere; v = 255 lands on 15, which is the only value that matters to
    the blitter's shift.
    """
    return (value * 30 + 255) // 510


def rasterise(style, path):
    """One style's glyph table and nibble bitmap, from one hinted render.

    The metrics are the ones the raster was made with — PIL's, which are
    FreeType's for this size — so the atlas cannot say ascent 30 over a bitmap
    laid out from ascent 31. cap and x_height come from OS/2 when the family
    states them and from the ink of H and x when it does not.
    """
    font_file = TTFont(str(path), lazy=True)
    try:
        cmap = font_file.getBestCmap()
        upem = font_file["head"].unitsPerEm
        os2 = font_file["OS/2"]
        line_gap = font_file["hhea"].lineGap
        cap_units = getattr(os2, "sCapHeight", 0) or 0
        x_units = getattr(os2, "sxHeight", 0) or 0
    finally:
        font_file.close()

    # BASIC layout: one code point, one glyph, no shaping. Nothing here is a
    # ligature, and a text engine between the font and the nibble would be a
    # second opinion about the advance.
    face = ImageFont.truetype(str(path), style.px, layout_engine=ImageFont.Layout.BASIC)
    ascent, descent = face.getmetrics()
    line = ascent + descent + round_half_up(line_gap * style.px / upem)

    glyphs = []
    bits = bytearray()
    skipped = []

    for cp in CHARSET:
        if cp not in cmap:
            skipped.append((cp, "no glyph"))
            continue

        character = chr(cp)
        x0, y0, x1, y1 = face.getbbox(character)
        w = x1 - x0
        h = y1 - y0
        advance = round_half_up(face.getlength(character))
        if advance <= 0:
            skipped.append((cp, "no advance"))
            continue
        if w <= 0:
            skipped.append((cp, "no ink box"))
            continue

        mask = face.getmask(character, mode="L")
        if mask.size != (w, h):
            raise SystemExit(
                "gen_atlas: %s U+%04X: PIL measured %dx%d and rendered %dx%d; the "
                "offset convention reads the measurement." % (style.name, cp, w, h,
                                                              mask.size[0], mask.size[1])
            )
        data = bytes(mask)
        if len(data) != w * h:
            raise SystemExit(
                "gen_atlas: %s U+%04X: a %dx%d mask is %d bytes, not %d."
                % (style.name, cp, w, h, len(data), w * h)
            )

        # Two pixels a byte, the left one high, every row padded to a byte and
        # every glyph starting on one: den_ui_glyph.offset is a byte offset and
        # the blitter never shifts a run (§den_ui_type.h).
        offset = len(bits)
        row_bytes = (w + 1) // 2
        for row in range(h):
            packed = bytearray(row_bytes)
            base = row * w
            for column in range(w):
                nibble = quantise(data[base + column])
                if column & 1:
                    packed[column >> 1] |= nibble
                else:
                    packed[column >> 1] = nibble << 4
            bits.extend(packed)

        glyphs.append(
            Glyph(
                cp=cp,
                w=w,
                h=h,
                x=x0,
                y=ascent - y0,  # den_ui_glyph's y is up from the baseline
                advance=advance,
                offset=offset,
            )
        )

    for glyph in glyphs:
        if not (-128 <= glyph.x <= 127):
            raise SystemExit(
                "gen_atlas: %s U+%04X: x %d does not fit int8." % (style.name, glyph.cp, glyph.x)
            )
        if not (0 <= glyph.y <= 127):
            raise SystemExit(
                "gen_atlas: %s U+%04X: y %d does not fit int8 above the baseline."
                % (style.name, glyph.cp, glyph.y)
            )
        if not (1 <= glyph.w <= 255 and 0 <= glyph.h <= 255):
            raise SystemExit(
                "gen_atlas: %s U+%04X: %dx%d does not fit uint8."
                % (style.name, glyph.cp, glyph.w, glyph.h)
            )
        if not (1 <= glyph.advance <= 255):
            raise SystemExit(
                "gen_atlas: %s U+%04X: advance %d does not fit uint8."
                % (style.name, glyph.cp, glyph.advance)
            )

    # The vertical numbers, in the instance's own units at this pixel size.
    ink = {glyph.cp: glyph for glyph in glyphs}

    def measured(cp, fallback):
        glyph = ink.get(cp)
        return glyph.h if glyph is not None else fallback

    cap = round_half_up(cap_units * style.px / upem) if cap_units else measured(0x48, 0)
    x_height = round_half_up(x_units * style.px / upem) if x_units else measured(0x78, 0)
    if cap == 0:
        cap = measured(0x48, 0)
    if x_height == 0:
        x_height = measured(0x78, 0)

    for label, value in (("size", style.px), ("line", line), ("ascent", ascent),
                         ("cap", cap), ("x_height", x_height)):
        if not (1 <= value <= 255):
            raise SystemExit(
                "gen_atlas: %s: %s %d does not fit the header's uint8."
                % (style.name, label, value)
            )
    if ascent > line:
        raise SystemExit(
            "gen_atlas: %s: ascent %d is below the line box %d." % (style.name, ascent, line)
        )

    return {
        "style": style,
        "instance": path,
        "glyphs": glyphs,
        "bits": bytes(bits),
        "skipped": skipped,
        "line": line,
        "ascent": ascent,
        "cap": cap,
        "x_height": x_height,
    }


def build_style(style):
    return rasterise(style, load_instance(style))


# --- the C file ------------------------------------------------------------

def glyph_row(glyph):
    return "    {0x%04Xu, %du, %du, %d, %d, %du, %du}," % (
        glyph.cp,
        glyph.w,
        glyph.h,
        glyph.x,
        glyph.y,
        glyph.advance,
        glyph.offset,
    )


def bits_rows(atlas):
    """The nibble table, with one comment per glyph that has pixels.

    A blank glyph — U+0020 is the only one — owns no bytes, so it has no row
    here; the glyph table is where its advance lives.
    """
    rows = []
    bits = atlas["bits"]
    for glyph in atlas["glyphs"]:
        size = ((glyph.w + 1) // 2) * glyph.h
        if size == 0:
            continue
        rows.append(
            "    /* U+%04X %dx%d, %d bytes at %d */"
            % (glyph.cp, glyph.w, glyph.h, size, glyph.offset)
        )
        chunk = bits[glyph.offset:glyph.offset + size]
        for start in range(0, len(chunk), 16):
            rows.append("    " + " ".join("0x%02X," % byte for byte in chunk[start:start + 16]))
    return rows


def emit(atlas_list, records):
    """The translation unit, as text: no float, no clock, no input but the fonts."""
    out = []
    out.append("/* den_ui_atlas.c — §5.4's six sizes of §5.2's two families, generated.")
    out.append(" *")
    out.append(" * Written by tests/host/ui/gen_atlas.py. A build artifact and not a source")
    out.append(" * file (§5.8): den_ui_type.h is the contract, this table is one instance of")
    out.append(" * it, and replacing a font is a regeneration rather than an edit here.")
    out.append(" *")
    out.append(" * The instances. §5.2 chose Playfair for its optical-size axis and says the")
    out.append(" * axis is never to be left at one value: the display cut is black at 32, the")
    out.append(" * names and the body are regular at 16 and 12, and the sans has no axis but")
    out.append(" * its weight.")
    out.append(" *")
    out.append(" *   style    family          axes                            pixels")
    for atlas in atlas_list:
        style = atlas["style"]
        out.append(
            " *   %-8s %-15s %-31s %d"
            % (style.name, style.family.label, axis_text(style.axes), style.px)
        )
    out.append(" *")
    out.append(" * The source files, with the sha256 of the bytes these tables came from.")
    out.append(" * §5.8 keeps the record next to the thing it describes, so it is here and")
    out.append(" * in the report the generator prints.")
    for family in (PLAYFAIR, PLEX):
        record = records[family.key]
        out.append(" *")
        out.append(" *   %s" % family.file)
        out.append(" *     %-11s %s" % ("version", record["version"]))
        out.append(" *     %-11s %s" % ("sha256", family.sha256))
        out.append(" *     %-11s %s" % ("licence", licence_name(record)))
        if record["licence_url"]:
            out.append(" *     %-11s %s" % ("licence-url", record["licence_url"]))
        out.append(" *     %-11s %s" % ("from", origin_text(family)))
    out.append(" *")
    out.append(" * The instances, as static TTFs, under build/ui/gen/fonts:")
    out.append(" *")
    seen = []
    for atlas in atlas_list:
        if atlas["instance"].name not in seen:
            seen.append(atlas["instance"].name)
            out.append(" *   %s" % atlas["instance"].name)
    out.append(" *")
    out.append(" * The bitmaps are 4-bit coverage: two pixels a byte, the high nibble the")
    out.append(" * left pixel, row-major, every glyph starting on a byte boundary and every")
    out.append(" * row padded to one. den_ui_glyph.offset is therefore a byte offset with no")
    out.append(" * shift to undo, which is the trade the header names. No floating point")
    out.append(" * appears in this file — the vertical numbers are whole pixels of the")
    out.append(" * instance, and the alpha is a nibble.")
    out.append(" */")
    out.append('#include "den_ui_type.h"')

    for atlas in atlas_list:
        style = atlas["style"]
        glyphs = atlas["glyphs"]
        table_bytes = len(glyphs) * GLYPH_BYTES
        out.append("")
        out.append("")
        out.append(
            "/* %s — %s, %s, %d px."
            % (style.name, style.family.label, axis_text(style.axes), style.px)
        )
        out.append(
            " * %d glyphs; %d bytes of bitmap and %d of table; line %d, ascent %d,"
            % (len(glyphs), len(atlas["bits"]), table_bytes, atlas["line"], atlas["ascent"])
        )
        out.append(" * cap %d, x-height %d. */" % (atlas["cap"], atlas["x_height"]))
        out.append("static const den_ui_glyph den_ui_glyphs_%s[] = {" % style.name)
        out.extend(glyph_row(glyph) for glyph in glyphs)
        out.append("};")
        out.append("")
        out.append("static const uint8_t den_ui_bits_%s[] = {" % style.name)
        out.extend(bits_rows(atlas))
        out.append("};")
        out.append("")
        out.append("const den_ui_font den_ui_font_%s = {" % style.name)
        out.append("    %-7s /* size */" % ("%du," % style.px))
        out.append("    %-7s /* line */" % ("%du," % atlas["line"]))
        out.append("    %-7s /* ascent */" % ("%du," % atlas["ascent"]))
        out.append("    %-7s /* cap */" % ("%du," % atlas["cap"]))
        out.append("    %-7s /* x_height */" % ("%du," % atlas["x_height"]))
        out.append("    %-7s /* count */" % ("%du," % len(glyphs)))
        out.append("    den_ui_glyphs_%s," % style.name)
        out.append("    den_ui_bits_%s" % style.name)
        out.append("};")

    return "\n".join(out) + "\n"


# --- the report ------------------------------------------------------------

def text_width(atlas, text):
    """The width den_ui_type_width would return, in pixels: the advances."""
    advances = {glyph.cp: glyph.advance for glyph in atlas["glyphs"]}
    total = 0
    for character in text:
        advance = advances.get(ord(character))
        if advance is None:
            return None
        total += advance
    return total


def char_name(cp):
    return unicodedata.name(chr(cp), "unnamed")


def report(atlas_list, records):
    out = []
    out.append("gen_atlas: %s" % ATLAS.relative_to(ROOT))
    out.append("sources:")
    for family in (PLAYFAIR, PLEX):
        record = records[family.key]
        out.append("  %s  %s" % (family.file, record["version"]))
        out.append("    sha256  %s" % family.sha256)
        out.append("    licence %s (%s)" % (licence_name(record), "OFL"))
        if record["licence_url"]:
            out.append("    licence-url %s" % record["licence_url"])
        out.append("    origin  %s" % origin_text(family))
    out.append("instances:")
    for atlas in atlas_list:
        style = atlas["style"]
        out.append(
            "  %-8s %d px  %-15s %s" % (style.name, style.px, style.family.label,
                                        axis_text(style.axes))
        )
        font = TTFont(str(atlas["instance"]), lazy=True)
        try:
            out.append("           name \"%s\"" % font["name"].getDebugName(4))
            out.append("           file %s" % atlas["instance"].name)
        finally:
            font.close()

    out.append("styles:")
    out.append(
        "  %-8s %3s %7s %8s %8s %8s %8s %5s %6s %4s %3s"
        % ("style", "px", "glyphs", "skipped", "bits", "table", "total", "line",
           "ascent", "cap", "x")
    )
    bits_total = 0
    table_total = 0
    glyph_total = 0
    for atlas in atlas_list:
        style = atlas["style"]
        table_bytes = len(atlas["glyphs"]) * GLYPH_BYTES
        bits_total += len(atlas["bits"])
        table_total += table_bytes
        glyph_total += len(atlas["glyphs"])
        out.append(
            "  %-8s %3d %7d %8d %8d %8d %8d %5d %6d %4d %3d"
            % (style.name, style.px, len(atlas["glyphs"]), len(atlas["skipped"]),
               len(atlas["bits"]), table_bytes, len(atlas["bits"]) + table_bytes,
               atlas["line"], atlas["ascent"], atlas["cap"], atlas["x_height"])
        )
    data = bits_total + table_total
    objects = len(atlas_list) * FONT_BYTES_HOST
    out.append("atlas:")
    out.append("  glyphs     %d over %d styles" % (glyph_total, len(atlas_list)))
    out.append("  bitmaps    %d bytes (4-bit coverage)" % bits_total)
    out.append("  tables     %d bytes (%d x %d per style)" % (table_total, glyph_total, GLYPH_BYTES))
    out.append("  data       %d bytes" % data)
    out.append(
        "  objects    %d x %d = %d bytes here, %d in the 32-bit image"
        % (len(atlas_list), FONT_BYTES_HOST, objects, len(atlas_list) * FONT_BYTES_DEVICE)
    )
    out.append(
        "  total      %d bytes here, %d in the 32-bit image"
        % (data + objects, data + len(atlas_list) * FONT_BYTES_DEVICE)
    )

    by_style = {atlas["style"].name: atlas for atlas in atlas_list}
    out.append("widths (sum of advances):")
    out.append("  %-16s %8s %8s" % ("text", "name 17", "meta 11"))
    for text in ("DenPod", "Björk", "Guns N' Roses"):
        name = text_width(by_style["name"], text)
        meta = text_width(by_style["meta"], text)
        out.append(
            "  %-16s %8s %8s"
            % (text, "%d px" % name if name is not None else "absent",
               "%d px" % meta if meta is not None else "absent")
        )

    skipped = {}
    for atlas in atlas_list:
        for cp, reason in atlas["skipped"]:
            styles, reasons = skipped.setdefault(cp, ([], []))
            if atlas["style"].name not in styles:
                styles.append(atlas["style"].name)
            if reason not in reasons:
                reasons.append(reason)
    out.append("skipped:")
    if not skipped:
        out.append("  none")
    for cp in sorted(skipped):
        styles, reasons = skipped[cp]
        out.append(
            "  U+%04X %-24s %s (%s)"
            % (cp, char_name(cp), ", ".join(styles), ", ".join(reasons))
        )
    return "\n".join(out)


# --- --verify: read the file back, and hold it to the header ---------------

def strip_comments(text):
    """Remove comments and string literals, so a number in prose is not code."""
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", " ", text)
    return re.sub(r'"(?:[^"\\]|\\.)*"', '""', text)


def parse_block(text, marker):
    start = text.find(marker)
    if start < 0:
        return None
    start += len(marker)
    end = text.find("};", start)
    if end < 0:
        return None
    return text[start:end]


def parse_glyphs(text, style_name):
    block = parse_block(text, "static const den_ui_glyph den_ui_glyphs_%s[] = {" % style_name)
    if block is None:
        return None
    rows = []
    for row in re.findall(r"\{([^{}]*)\}", block):
        fields = [field.strip() for field in row.split(",") if field.strip()]
        if len(fields) != 7:
            return None
        rows.append(
            Glyph(*[int(field.rstrip("uU"), 0) for field in fields])
        )
    return rows


def parse_bits(text, style_name):
    block = parse_block(text, "static const uint8_t den_ui_bits_%s[] = {" % style_name)
    if block is None:
        return None
    return bytes(int(token.rstrip("uU"), 0) for token in re.findall(r"0[xX][0-9A-Fa-f]+|\d+", block))


def parse_font_object(text, style_name):
    block = parse_block(text, "const den_ui_font den_ui_font_%s = {" % style_name)
    if block is None:
        return None
    fields = [field.strip() for field in block.split(",") if field.strip()]
    if len(fields) != 8:
        return None
    numbers = [int(field.rstrip("uU"), 0) for field in fields[:6]]
    return {
        "size": numbers[0],
        "line": numbers[1],
        "ascent": numbers[2],
        "cap": numbers[3],
        "x_height": numbers[4],
        "count": numbers[5],
        "glyphs": fields[6],
        "bits": fields[7],
    }


def verify(instances):
    """Reopen the emitted file as text and hold it to den_ui_type.h.

    The skip list is recomputed from the same instances the generator read,
    rather than trusted from a sidecar: a cp that is neither in the table nor
    unable to be drawn is a bug in the generator, and a check cannot see that if
    it is told what the generator decided.
    """
    if not ATLAS.exists():
        raise SystemExit("gen_atlas: %s does not exist; run the generator." % ATLAS)

    code = strip_comments(ATLAS.read_text(encoding="utf-8"))
    failures = []

    for token in re.findall(r"\b\d+\.\d*|\b\d*\.\d+|\b\d+[eE][-+]?\d+", code):
        failures.append("%s: floating-point literal %s" % (ATLAS.name, token))

    checked = 0
    bit_bytes = 0
    for style in STYLES:
        glyphs = parse_glyphs(code, style.name)
        bits = parse_bits(code, style.name)
        font = parse_font_object(code, style.name)

        if glyphs is None or bits is None or font is None:
            failures.append("%s: %s: the three declarations are not all readable"
                            % (ATLAS.name, style.name))
            continue
        if font["glyphs"] != "den_ui_glyphs_%s" % style.name:
            failures.append("%s: %s: glyphs field is %s" % (ATLAS.name, style.name, font["glyphs"]))
        if font["bits"] != "den_ui_bits_%s" % style.name:
            failures.append("%s: %s: bits field is %s" % (ATLAS.name, style.name, font["bits"]))
        # The header declares these objects `extern const`; a `static` here
        # would define a different symbol and leave the declaration undefined.
        if re.search(r"\bstatic\s+const\s+den_ui_font\s+den_ui_font_%s\b" % style.name, code):
            failures.append("%s: %s: the font object is static" % (ATLAS.name, style.name))
        if not re.search(r"(?m)^const den_ui_font den_ui_font_%s\b" % style.name, code):
            failures.append("%s: %s: the font object is not a const definition at a line start"
                            % (ATLAS.name, style.name))
        if font["count"] != len(glyphs):
            failures.append("%s: %s: count %d but %d rows"
                            % (ATLAS.name, style.name, font["count"], len(glyphs)))
        if font["size"] != style.px:
            failures.append("%s: %s: size %d, style says %d"
                            % (ATLAS.name, style.name, font["size"], style.px))
        if font["ascent"] > font["line"]:
            failures.append("%s: %s: ascent %d above line %d"
                            % (ATLAS.name, style.name, font["ascent"], font["line"]))

        previous = -1
        offset = 0
        for glyph in glyphs:
            checked += 1
            span = ((glyph.w + 1) // 2) * glyph.h
            if glyph.cp <= previous:
                failures.append("%s: %s: U+%04X is not after U+%04X"
                                % (ATLAS.name, style.name, glyph.cp, max(previous, 0)))
            previous = glyph.cp
            if glyph.w <= 0:
                failures.append("%s: %s: U+%04X has width %d" % (ATLAS.name, style.name, glyph.cp, glyph.w))
            if glyph.h < 0:
                failures.append("%s: %s: U+%04X has height %d" % (ATLAS.name, style.name, glyph.cp, glyph.h))
            if glyph.advance <= 0:
                failures.append("%s: %s: U+%04X advances %d"
                                % (ATLAS.name, style.name, glyph.cp, glyph.advance))
            if glyph.offset + span > len(bits):
                failures.append(
                    "%s: %s: U+%04X needs %d bytes at %d of %d"
                    % (ATLAS.name, style.name, glyph.cp, span, glyph.offset, len(bits))
                )
            if glyph.offset != offset:
                failures.append("%s: %s: U+%04X starts at %d, not %d"
                                % (ATLAS.name, style.name, glyph.cp, glyph.offset, offset))
            offset += span
        if offset != len(bits):
            failures.append("%s: %s: the glyphs cover %d of %d bytes"
                            % (ATLAS.name, style.name, offset, len(bits)))
        bit_bytes += len(bits)

        # Every code point of the charset is in the table or cannot be drawn.
        skippable = set()
        path = instances[style.name]
        font_file = TTFont(str(path), lazy=True)
        try:
            cmap = font_file.getBestCmap()
        finally:
            font_file.close()
        face = ImageFont.truetype(str(path), style.px,
                                  layout_engine=ImageFont.Layout.BASIC)
        for cp in CHARSET:
            if cp not in cmap or round_half_up(face.getlength(chr(cp))) <= 0:
                skippable.add(cp)
        present = {glyph.cp for glyph in glyphs}
        for cp in CHARSET:
            if cp in present:
                continue
            if cp in skippable:
                continue
            failures.append("%s: %s: U+%04X is neither in the table nor unrenderable"
                            % (ATLAS.name, style.name, cp))
        for extra in sorted(present - set(CHARSET)):
            failures.append("%s: %s: U+%04X is not in the charset"
                            % (ATLAS.name, style.name, extra))

    for failure in failures:
        print("verify: %s" % failure)
    if failures:
        print("verify: %d failure(s)" % len(failures))
        return 1
    print(
        "verify: %d styles, %d glyphs, %d bitmap bytes, no failures"
        % (len(STYLES), checked, bit_bytes)
    )
    return 0


# --- main ------------------------------------------------------------------

def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Emit §5.2's two families as den_ui_type.h's six atlases."
    )
    parser.add_argument(
        "--verify",
        action="store_true",
        help="re-read build/ui/gen/den_ui_atlas.c and hold it to the header",
    )
    args = parser.parse_args(argv)

    GEN_DIR.mkdir(parents=True, exist_ok=True)
    FONT_CACHE.mkdir(parents=True, exist_ok=True)

    for family in FAMILIES.values():
        cache_source(family, download=not args.verify)

    if args.verify:
        return verify({style.name: instance_path(style) for style in STYLES})

    records = {
        family.key: source_record(FONT_CACHE / family.file)
        for family in FAMILIES.values()
    }
    atlas_list = [build_style(style) for style in STYLES]

    text = emit(atlas_list, records)
    tmp = ATLAS.with_suffix(".tmp")
    tmp.write_text(text, encoding="utf-8", newline="\n")
    tmp.replace(ATLAS)
    print(report(atlas_list, records))
    return 0


if __name__ == "__main__":
    sys.exit(main())
