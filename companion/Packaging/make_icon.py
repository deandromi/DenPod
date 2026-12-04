#!/usr/bin/env python3
"""companion/Packaging/make_icon.py — DenPod.app's icon, drawn from §5.3's mark.

The artwork is §5.3's Vinyl Corner Studio (L3a-1), drawn once at 1024x1024 and
reduced to the ten sizes an `.iconset` needs. It is generated rather than stored:

  * a macOS squircle on a transparent field, so the icon sits on any desktop,
  * a terracotta surface with the one depth gradient the document allows,
  * the white isometric room corner, open at the roof, as on the splash, and
  * the charcoal record, its grooves, the terracotta label and the spindle hole.

Everything before the downscale is standard library only — `zlib` and `struct`
write the master PNG, so the script cannot fail on a machine without Pillow.
Downsampling uses `/usr/bin/sips` and packing uses `/usr/bin/iconutil` when they
exist (macOS, every CI runner the project uses); both have pure-Python
replacements, so a Linux host still produces a valid `.icns`.

Usage:
    python3 companion/Packaging/make_icon.py [output.icns]

The output defaults to `<repo>/build/companion/AppIcon.icns`.
"""

from __future__ import annotations

import argparse
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

# --- The canvas -------------------------------------------------------------

SIZE = 1024                     # the master; every icon size is a division of it
CX = CY = SIZE / 2.0
CORNER_RADIUS = SIZE * 0.2237   # Apple's icon grid: the corner is ~22.37% of the side

# --- §5.3's colours ---------------------------------------------------------

SURFACE = (0xB4, 0x55, 0x2A)
GRADIENT_TOP = (0xC2, 0x5E, 0x31)
GRADIENT_BOTTOM = (0x9E, 0x47, 0x21)
VINYL = (0x1A, 0x18, 0x16)
LABEL = SURFACE
LABEL_EDGE = (0x8F, 0x41, 0x1E)
WHITE = (0xFF, 0xFF, 0xFF)
SHADOW = (0x4A, 0x1F, 0x0D)

# --- The room, in §5.3's 100-unit design box -------------------------------

ROOM_SIDE = 620.0
ROOM_TOP = 148.0
ROOM_LEFT = (SIZE - ROOM_SIDE) / 2.0
STROKE_WIDTH = 21.0             # one crisp line at 620 units, ~3.4 design units

# --- The record -------------------------------------------------------------

RECORD_RADIUS = 214.0
RECORD_CX = RECORD_CY = SIZE / 2.0
LABEL_RADIUS = RECORD_RADIUS * 0.30
SPINDLE_RADIUS = 9.5
GROOVE_STEP = 8.5

# --- The ten iconset entries ------------------------------------------------

ICONSET_ENTRIES = (
    ("icon_16x16.png", 16),
    ("icon_16x16@2x.png", 32),
    ("icon_32x32.png", 32),
    ("icon_32x32@2x.png", 64),
    ("icon_128x128.png", 128),
    ("icon_128x128@2x.png", 256),
    ("icon_256x256.png", 256),
    ("icon_256x256@2x.png", 512),
    ("icon_512x512.png", 512),
    ("icon_512x512@2x.png", 1024),
)

# The `.icns` element types, for the fallback packer. Each entry is one PNG the
# iconset already carries; the pairs below are the conventional ten.
ICNS_ELEMENTS = (
    (b"icp4", "icon_16x16.png"),
    (b"icp5", "icon_32x32.png"),
    (b"icp6", "icon_32x32@2x.png"),
    (b"ic07", "icon_128x128.png"),
    (b"ic08", "icon_256x256.png"),
    (b"ic09", "icon_512x512.png"),
    (b"ic10", "icon_512x512@2x.png"),
    (b"ic11", "icon_16x16@2x.png"),
    (b"ic12", "icon_32x32@2x.png"),
    (b"ic13", "icon_128x128@2x.png"),
    (b"ic14", "icon_256x256@2x.png"),
)


# --- Pixel helpers ----------------------------------------------------------


def _mix(a, b, t):
    """Linear blend from `a` to `b`; t is clamped by the callers that need it."""
    return (
        a[0] + (b[0] - a[0]) * t,
        a[1] + (b[1] - a[1]) * t,
        a[2] + (b[2] - a[2]) * t,
    )


def _over(pixels, index, color, alpha):
    """Source-over one pixel. `alpha` is 0..1; the canvas is straight RGBA."""
    if alpha <= 0.0:
        return
    if alpha > 1.0:
        alpha = 1.0
    dst_a = pixels[index + 3] / 255.0
    out_a = alpha + dst_a * (1.0 - alpha)
    if out_a <= 0.0:
        return
    keep = dst_a * (1.0 - alpha)
    pixels[index] = int((color[0] * alpha + pixels[index] * keep) / out_a + 0.5)
    pixels[index + 1] = int((color[1] * alpha + pixels[index + 1] * keep) / out_a + 0.5)
    pixels[index + 2] = int((color[2] * alpha + pixels[index + 2] * keep) / out_a + 0.5)
    pixels[index + 3] = int(out_a * 255.0 + 0.5)


def _inside_polygon(x, y, points):
    """Even-odd point-in-polygon. The fills sit under a 21px stroke, so the
    one-sample answer is enough: no fill edge is ever the visible edge."""
    inside = False
    j = len(points) - 1
    for i in range(len(points)):
        xi, yi = points[i]
        xj, yj = points[j]
        if (yi > y) != (yj > y):
            x_cross = (xj - xi) * (y - yi) / (yj - yi) + xi
            if x < x_cross:
                inside = not inside
        j = i
    return inside


# --- The layers -------------------------------------------------------------


def draw_surface(pixels):
    """The squircle and its top-to-bottom terracotta depth gradient.

    The mask is a rounded rectangle of exactly §5.3's icon radius; coverage is
    `0.5 - signed_distance`, which is one pixel of analytic antialiasing at
    every edge and needs no supersampling.
    """
    half = SIZE / 2.0
    radius = CORNER_RADIUS
    inv = 1.0 / (SIZE - 1)
    top_r, top_g, top_b = GRADIENT_TOP
    bot_r, bot_g, bot_b = GRADIENT_BOTTOM
    sqrt = math.sqrt

    for y in range(SIZE):
        qy = abs(y + 0.5 - half) - half + radius
        t = y * inv
        # A touch of light where the surface meets the top edge; at most 5/255.
        sheen = 5.0 * max(0.0, (0.16 - t)) / 0.16
        r = top_r + (bot_r - top_r) * t + sheen
        g = top_g + (bot_g - top_g) * t + sheen
        b = top_b + (bot_b - top_b) * t + sheen
        row = y * SIZE * 4
        for x in range(SIZE):
            qx = abs(x + 0.5 - half) - half + radius
            if qx > 0.0 and qy > 0.0:
                distance = sqrt(qx * qx + qy * qy) - radius
            elif qx > qy:
                distance = qx - radius
            else:
                distance = qy - radius
            coverage = 0.5 - distance
            if coverage <= 0.0:
                continue
            if coverage > 1.0:
                coverage = 1.0
            index = row + x * 4
            pixels[index] = int(r + 0.5)
            pixels[index + 1] = int(g + 0.5)
            pixels[index + 2] = int(b + 0.5)
            pixels[index + 3] = int(coverage * 255.0 + 0.5)


def _room_point(x, y):
    """A point in the 100-unit design box, on the 1024 canvas."""
    return (
        ROOM_LEFT + x * ROOM_SIDE / 100.0,
        ROOM_TOP + y * ROOM_SIDE / 100.0,
    )


def _fill_polygon(pixels, points, color, alpha):
    xs = [p[0] for p in points]
    ys = [p[1] for p in points]
    x0 = max(0, int(min(xs)))
    x1 = min(SIZE - 1, int(max(xs)) + 1)
    y0 = max(0, int(min(ys)))
    y1 = min(SIZE - 1, int(max(ys)) + 1)
    for y in range(y0, y1 + 1):
        py = y + 0.5
        row = y * SIZE * 4
        for x in range(x0, x1 + 1):
            if _inside_polygon(x + 0.5, py, points):
                _over(pixels, row + x * 4, color, alpha)


def _stroke(pixels, start, end, half_width, color, alpha):
    """A capsule between two points, antialiased against the squared distance."""
    x0 = max(0, int(min(start[0], end[0]) - half_width - 2.0))
    x1 = min(SIZE - 1, int(max(start[0], end[0]) + half_width + 2.0))
    y0 = max(0, int(min(start[1], end[1]) - half_width - 2.0))
    y1 = min(SIZE - 1, int(max(start[1], end[1]) + half_width + 2.0))
    dx = end[0] - start[0]
    dy = end[1] - start[1]
    length_sq = dx * dx + dy * dy
    sqrt = math.sqrt
    for y in range(y0, y1 + 1):
        wy = y + 0.5 - start[1]
        row = y * SIZE * 4
        for x in range(x0, x1 + 1):
            wx = x + 0.5 - start[0]
            t = 0.0 if length_sq == 0.0 else (wx * dx + wy * dy) / length_sq
            if t < 0.0:
                t = 0.0
            elif t > 1.0:
                t = 1.0
            ex = wx - t * dx
            ey = wy - t * dy
            coverage = half_width + 0.5 - sqrt(ex * ex + ey * ey)
            if coverage > 0.0:
                _over(pixels, row + x * 4, color, alpha * min(coverage, 1.0))


def draw_room(pixels):
    """The open-roof isometric corner: three soft white faces, crisp white lines.

    The faces are white at low alpha so the terracotta still reads through them;
    the lines are the mark's own six shell points plus the corner crease and the
    floor's two front edges, exactly as VinylRoomView builds them.
    """
    roof = _room_point(50, 12)
    upper_left = _room_point(6, 34)
    lower_left = _room_point(6, 78)
    front = _room_point(50, 100)
    lower_right = _room_point(94, 78)
    upper_right = _room_point(94, 34)
    inner = _room_point(50, 56)

    _fill_polygon(pixels, [roof, upper_left, lower_left, inner], WHITE, 0.12)
    _fill_polygon(pixels, [roof, upper_right, lower_right, inner], WHITE, 0.24)
    _fill_polygon(pixels, [inner, lower_right, front, lower_left], WHITE, 0.28)

    half = STROKE_WIDTH / 2.0
    shell = (
        (roof, upper_left),
        (upper_left, lower_left),
        (lower_left, front),
        (front, lower_right),
        (lower_right, upper_right),
        (upper_right, roof),
        (roof, inner),
        (inner, lower_left),
        (inner, lower_right),
    )
    for start, end in shell:
        _stroke(pixels, start, end, half, WHITE, 0.94)


def draw_record_shadow(pixels):
    """One soft contact shadow under the disc; analytic, so it needs no blur."""
    offset = 14.0
    falloff = 26.0
    reach = RECORD_RADIUS + falloff + 2.0
    x0 = max(0, int(RECORD_CX - reach))
    x1 = min(SIZE - 1, int(RECORD_CX + reach))
    y0 = max(0, int(RECORD_CY + offset - reach))
    y1 = min(SIZE - 1, int(RECORD_CY + offset + reach))
    sqrt = math.sqrt
    for y in range(y0, y1 + 1):
        dy = y + 0.5 - (RECORD_CY + offset)
        row = y * SIZE * 4
        for x in range(x0, x1 + 1):
            dx = x + 0.5 - RECORD_CX
            distance = sqrt(dx * dx + dy * dy)
            t = (RECORD_RADIUS + falloff - distance) / falloff
            if t > 0.0:
                if t > 1.0:
                    t = 1.0
                _over(pixels, row + x * 4, SHADOW, 0.30 * t * t)


def draw_record(pixels):
    """The vinyl: grooves, a rim, §5.3's terracotta label and the white spindle."""
    reach = RECORD_RADIUS + 1.5
    x0 = max(0, int(RECORD_CX - reach))
    x1 = min(SIZE - 1, int(RECORD_CX + reach))
    y0 = max(0, int(RECORD_CY - reach))
    y1 = min(SIZE - 1, int(RECORD_CY + reach))
    sqrt = math.sqrt
    cos = math.cos
    pi2 = 2.0 * math.pi

    for y in range(y0, y1 + 1):
        dy = y + 0.5 - RECORD_CY
        row = y * SIZE * 4
        for x in range(x0, x1 + 1):
            dx = x + 0.5 - RECORD_CX
            distance = sqrt(dx * dx + dy * dy)
            coverage = RECORD_RADIUS + 0.5 - distance
            if coverage <= 0.0:
                continue
            if coverage > 1.0:
                coverage = 1.0

            # The grooves are a cosine in radius: light rings every 8.5 pixels,
            # never more than 7/255 away from the charcoal, so they read as
            # grooves at 512 and disappear cleanly at 16.
            phase = (max(distance, LABEL_RADIUS + 1.0) - LABEL_RADIUS) / GROOVE_STEP
            ring = 0.5 + 0.5 * cos(pi2 * phase)
            bump = 7.0 * ring * ring
            color = (
                VINYL[0] + bump,
                VINYL[1] + bump,
                VINYL[2] + bump,
            )

            # A hair of rim light keeps the disc from bleeding into the surface.
            rim = (distance - (RECORD_RADIUS - 3.5)) / 3.5
            if rim > 0.0:
                if rim > 1.0:
                    rim = 1.0
                color = _mix(color, (58.0, 53.0, 48.0), rim * 0.85)

            # The label, with its own dark rim, then the white spindle hole.
            label_coverage = LABEL_RADIUS + 1.0 - distance
            if label_coverage > 0.0:
                if label_coverage > 1.0:
                    label_coverage = 1.0
                edge = (distance - (LABEL_RADIUS - 2.0)) / 3.0
                if edge < 0.0:
                    edge = 0.0
                elif edge > 1.0:
                    edge = 1.0
                label = _mix(LABEL, LABEL_EDGE, edge * 0.55)
                color = _mix(color, label, label_coverage)

            hole_coverage = SPINDLE_RADIUS + 0.5 - distance
            if hole_coverage > 0.0:
                if hole_coverage > 1.0:
                    hole_coverage = 1.0
                color = _mix(color, WHITE, hole_coverage)

            _over(pixels, row + x * 4, color, coverage)


# --- PNG, downscale and pack ------------------------------------------------


def _png_chunk(tag, data):
    return (
        struct.pack(">I", len(data))
        + tag
        + data
        + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    )


def write_png(path, width, height, rgba):
    """An 8-bit RGBA PNG, filter type 0 per row, standard library only."""
    stride = width * 4
    raw = bytearray((stride + 1) * height)
    for y in range(height):
        src = y * stride
        dst = y * (stride + 1)
        raw[dst] = 0
        raw[dst + 1:dst + 1 + stride] = rgba[src:src + stride]
    header = _png_chunk(
        b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    )
    body = _png_chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + header + body + _png_chunk(b"IEND", b""))


def png_dimensions(path):
    data = Path(path).read_bytes()[:24]
    if len(data) < 24 or data[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    return struct.unpack(">II", data[16:24])


def box_downsample(source, source_size, target_size):
    """Area-average over an integer factor, in premultiplied alpha.

    Averaging straight RGBA fringes the rounded corners with their transparent
    neighbours; premultiplying first is what keeps the edge the same colour.
    """
    factor = source_size // target_size
    if factor * target_size != source_size:
        raise ValueError("the master size must divide evenly")
    samples = factor * factor
    target = bytearray(target_size * target_size * 4)
    for ty in range(target_size):
        for tx in range(target_size):
            red = green = blue = alpha_total = 0
            for sy in range(factor):
                src_row = ((ty * factor + sy) * source_size + tx * factor) * 4
                for sx in range(factor):
                    i = src_row + sx * 4
                    a = source[i + 3]
                    red += source[i] * a
                    green += source[i + 1] * a
                    blue += source[i + 2] * a
                    alpha_total += a
            out = (ty * target_size + tx) * 4
            if alpha_total:
                target[out] = red // alpha_total
                target[out + 1] = green // alpha_total
                target[out + 2] = blue // alpha_total
                target[out + 3] = alpha_total // samples
    return target


def _emit_with_sips(master, iconset, sizes):
    for size in sizes:
        destination = iconset / f"tmp-{size}.png"
        result = subprocess.run(
            ["/usr/bin/sips", "-z", str(size), str(size), str(master), "--out", str(destination)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        if result.returncode != 0 or not destination.exists():
            return False
        if png_dimensions(destination) != (size, size):
            return False
    return True


def _emit_with_python(master_pixels, iconset, sizes):
    for size in sizes:
        if size == SIZE:
            pixels = master_pixels
        else:
            pixels = box_downsample(master_pixels, SIZE, size)
        write_png(iconset / f"tmp-{size}.png", size, size, pixels)


def emit_iconset(master, master_pixels, iconset):
    """Write the ten entries, from one 1024 master through `sips` when present."""
    sizes = sorted({size for _, size in ICONSET_ENTRIES}, reverse=True)
    used_sips = shutil.which("sips") is not None and _emit_with_sips(
        master, iconset, sizes
    )
    if not used_sips:
        _emit_with_python(master_pixels, iconset, sizes)

    # Two entries can share a pixel size (16@2x and 32x32 are both 32px), so the
    # temporaries are cleaned up once, after every entry has copied its source.
    for name, size in ICONSET_ENTRIES:
        shutil.copyfile(iconset / f"tmp-{size}.png", iconset / name)
    for size in sizes:
        (iconset / f"tmp-{size}.png").unlink()
    return used_sips


def build_icns_fallback(iconset, destination):
    """A PNG-based `.icns`, for hosts without `iconutil` (Linux CI included)."""
    elements = []
    for element_type, name in ICNS_ELEMENTS:
        path = iconset / name
        if not path.exists():
            continue
        data = path.read_bytes()
        elements.append(element_type + struct.pack(">I", 8 + len(data)) + data)
    body = b"".join(elements)
    Path(destination).write_bytes(b"icns" + struct.pack(">I", 8 + len(body)) + body)


def pack_icns(iconset, destination):
    # iconutil refuses an output whose extension is not `.icns`, so the partial
    # file keeps the extension and the final copy lands on the requested path.
    produced = Path(destination).with_name(Path(destination).name + ".partial.icns")
    if shutil.which("iconutil"):
        result = subprocess.run(
            ["/usr/bin/iconutil", "-c", "icns", str(iconset), "-o", str(produced)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        if result.returncode == 0 and produced.exists() and produced.stat().st_size > 0:
            shutil.copyfile(produced, destination)
            produced.unlink()
            return True
        if produced.exists():
            produced.unlink()
    build_icns_fallback(iconset, produced)
    shutil.copyfile(produced, destination)
    produced.unlink()
    return False


# --- Entry point ------------------------------------------------------------


def main(argv):
    parser = argparse.ArgumentParser(
        description="Draw DenPod.app's icon and pack it as an .icns."
    )
    parser.add_argument(
        "output",
        nargs="?",
        default=None,
        help="output .icns path (default: <repo>/build/companion/AppIcon.icns)",
    )
    arguments = parser.parse_args(argv)

    if arguments.output:
        destination = Path(arguments.output).expanduser()
    else:
        repository_root = Path(__file__).resolve().parents[2]
        destination = repository_root / "build" / "companion" / "AppIcon.icns"
    os.makedirs(destination.parent, exist_ok=True)

    pixels = bytearray(SIZE * SIZE * 4)
    draw_surface(pixels)
    draw_room(pixels)
    draw_record_shadow(pixels)
    draw_record(pixels)

    with tempfile.TemporaryDirectory(prefix="denpod-icon-") as temporary:
        iconset = Path(temporary) / "AppIcon.iconset"
        iconset.mkdir()
        master = Path(temporary) / "master-1024.png"
        write_png(master, SIZE, SIZE, pixels)
        used_sips = emit_iconset(master, pixels, iconset)
        packed_by_iconutil = pack_icns(iconset, destination)

    size = destination.stat().st_size
    downscale = "sips" if used_sips else "python box filter"
    packer = "iconutil" if packed_by_iconutil else "python icns writer"
    print(f"wrote {destination} ({size:,} bytes; 10 PNGs, downscaled with {downscale}, packed with {packer})")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
