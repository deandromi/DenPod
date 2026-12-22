#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""den_screen_gallery.py -- capture DenPod's seventeen screens as RGBA frames.

Nothing here reimplements the firmware. Every frame is the real 320x240 panel
output of ``tests/host/firmware/den_host_sim.c`` -- den_app, the router and every
screen module over the fake board -- copied out through ``den_sim_copy_rgba``
and paired with the ``den_sim_status`` reading from the same instant.

The gallery is deterministic by construction: every transition is a fixed
sequence of wheel detents, button edges and simulated microseconds, and the
manifest records the SHA-256 of each raw frame so two runs can be compared byte
for byte.

Usage::

    python3 tools/render/den_screen_gallery.py
    python3 tools/render/den_screen_gallery.py --write-baseline /tmp/base.json
    python3 tools/render/den_screen_gallery.py --check-baseline /tmp/base.json
    python3 tools/render/den_screen_gallery.py --check-baseline /tmp/base.json \\
        --prev-dir /tmp/old-gallery --diff-dir /tmp/diffs

AGENTS.md §3.2's visual-design freeze is respected: this captures what the
firmware already draws and decides no colour, no type and no layout of its own.
Output defaults to ``build/tools/gallery``, which is gitignored -- no PNG or
baseline JSON is ever written into a tracked path by default.
"""

from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import subprocess
import sys
from pathlib import Path

WIDTH = 320
HEIGHT = 240
RGBA_BYTES = WIDTH * HEIGHT * 4

REPO_ROOT = Path(__file__).resolve().parents[2]

try:
    from PIL import Image, ImageDraw
except ImportError as _exc:  # pragma: no cover - the message is the test
    Image = None
    ImageDraw = None
    _PIL_ERROR = _exc
else:
    _PIL_ERROR = None


# --------------------------------------------------------------------------
# The C ABI, exactly as tests/host/firmware/den_host_sim.h declares it.
# --------------------------------------------------------------------------


class DenSimStatus(ctypes.Structure):
    """den_sim_status, field for field, with plain fixed-size C types only."""

    _fields_ = [
        ("screen", ctypes.c_uint32),
        ("sample_rate_hz", ctypes.c_uint32),
        ("elapsed_ms", ctypes.c_uint32),
        ("duration_ms", ctypes.c_uint32),
        ("watchdog_slips", ctypes.c_uint32),
        ("scrobble_count", ctypes.c_uint32),
        ("pcm_buffered_frames", ctypes.c_uint32),
        ("booted", ctypes.c_uint8),
        ("backlight_on", ctypes.c_uint8),
        ("display_on", ctypes.c_uint8),
        ("playing", ctypes.c_uint8),
        ("muted", ctypes.c_uint8),
        ("volume_255", ctypes.c_uint8),
        ("battery_percent", ctypes.c_uint8),
        ("safe_mode", ctypes.c_uint8),
        ("title", ctypes.c_char * 64),
        ("artist", ctypes.c_char * 64),
        ("album", ctypes.c_char * 64),
        ("format", ctypes.c_char * 64),
    ]


DEN_SIM_BTN_CENTRE = 0x0004
DEN_SIM_BTN_PLAY = 0x0008
DEN_SIM_BTN_MENU = 0x0010
DEN_SIM_BTN_HOLD = 0x0020
DEN_SIM_BTN_PREV = 0x0040
DEN_SIM_BTN_NEXT = 0x0080

# den_ui_screen, in den_ui_router.h's order.
ROOT = 0
ALBUMS = 1
ALBUM_INFO = 2
ARTISTS = 3
ARTIST_DETAIL = 4
PLAYLISTS = 5
PLAYLIST_DETAIL = 6
PODCASTS = 7
PODCAST_DETAIL = 8
AUDIOBOOKS = 9
AUDIOBOOK_DETAIL = 10
SETTINGS = 12
EQUALIZER = 13
NOW_PLAYING = 14
CHARGING = 15
SYNC = 16
ERROR = 17

# Customisation contains album style, format, accent, layout and progress.
def customisation(sim):
    show(sim, SETTINGS)
    sim.advance(600_000)
    sim.wheel(1)
    sim.press(DEN_SIM_BTN_CENTRE)
    sim.advance(SETTLE_US)


ACCENT_NAMES = ("Terracotta", "Blue", "Green", "Red", "Indigo")

# One fixed settle for every screen transition: ten 4 ms firmware slices. The
# same number everywhere is what makes the capture a replay and not a sample.
SETTLE_US = 40_000

# The drill-down screens whose table is filled by den_library_bridge_service
# during the settle. The service's own repaint happens inside the flush loop and
# does not reach the panel on this host model, so the screen is shown once more
# after the table exists: the second draw is the populated one. This is a
# capture detail only -- nothing about the firmware is changed or worked around.
DETAIL_SCREENS = frozenset(
    (ALBUM_INFO, ARTIST_DETAIL, PLAYLIST_DETAIL, PODCAST_DETAIL, AUDIOBOOK_DETAIL)
)


SCREEN_FRAMES = (
    (ROOT, "00_root", "Root"),
    (ALBUMS, "01_albums", "Albums"),
    (ALBUM_INFO, "02_album_info", "Album Info"),
    (ARTISTS, "03_artists", "Artists"),
    (ARTIST_DETAIL, "04_artist_detail", "Artist Detail"),
    (PLAYLISTS, "05_playlists", "Playlists"),
    (PLAYLIST_DETAIL, "06_playlist_detail", "Playlist Detail"),
    (PODCASTS, "07_podcasts", "Podcasts"),
    (PODCAST_DETAIL, "08_podcast_detail", "Podcast Detail"),
    (AUDIOBOOKS, "09_audiobooks", "Audiobooks"),
    (AUDIOBOOK_DETAIL, "10_audiobook_detail", "Audiobook Detail"),
    (SETTINGS, "12_settings", "Settings"),
    (EQUALIZER, "13_equalizer", "Equalizer"),
    (NOW_PLAYING, "14_now_playing", "Now Playing"),
    (CHARGING, "15_charging", "Charging"),
    (SYNC, "16_sync", "Sync"),
    (ERROR, "17_error", "Error"),
)

STATE_FRAMES = (
    ("state_hold", "Hold switch engaged"),
    ("state_low_battery", "Low battery"),
    ("state_backlight_off", "Backlight off"),
)


# --------------------------------------------------------------------------
# The simulator library.
# --------------------------------------------------------------------------


class Simulator:
    """The dlopen'd firmware library, with every prototype named once."""

    def __init__(self, dylib_path: Path):
        self._lib = ctypes.CDLL(str(dylib_path))
        self._rgba = (ctypes.c_uint8 * RGBA_BYTES)()
        self._status = DenSimStatus()
        self._started = False
        self._bind()

    def _bind(self) -> None:
        lib = self._lib

        lib.den_sim_status_size.argtypes = []
        lib.den_sim_status_size.restype = ctypes.c_uint32

        lib.den_sim_start.argtypes = []
        lib.den_sim_start.restype = ctypes.c_int
        lib.den_sim_stop.argtypes = []
        lib.den_sim_stop.restype = None

        lib.den_sim_set_audio_pacing.argtypes = [ctypes.c_int]
        lib.den_sim_set_audio_pacing.restype = None
        lib.den_sim_advance_us.argtypes = [ctypes.c_uint64]
        lib.den_sim_advance_us.restype = None
        lib.den_sim_wheel_turn.argtypes = [ctypes.c_int32]
        lib.den_sim_wheel_turn.restype = None
        lib.den_sim_button.argtypes = [ctypes.c_uint32, ctypes.c_int32]
        lib.den_sim_button.restype = None
        lib.den_sim_set_battery.argtypes = [
            ctypes.c_uint8,
            ctypes.c_uint8,
            ctypes.c_uint8,
        ]
        lib.den_sim_set_battery.restype = None
        lib.den_sim_show_screen.argtypes = [ctypes.c_uint32]
        lib.den_sim_show_screen.restype = None
        lib.den_sim_copy_rgba.argtypes = [
            ctypes.POINTER(ctypes.c_uint8),
            ctypes.c_uint32,
        ]
        lib.den_sim_copy_rgba.restype = ctypes.c_uint32
        lib.den_sim_get_state.argtypes = [ctypes.POINTER(DenSimStatus)]
        lib.den_sim_get_state.restype = None

    def status_size(self) -> int:
        return int(self._lib.den_sim_status_size())

    def start(self) -> None:
        if self._lib.den_sim_start() != 0:
            raise RuntimeError("den_sim_start refused: the firmware did not boot")
        self._started = True

    def stop(self) -> None:
        if self._started:
            self._lib.den_sim_stop()
            self._started = False

    def set_audio_pacing(self, enabled: bool) -> None:
        self._lib.den_sim_set_audio_pacing(1 if enabled else 0)

    def advance(self, microseconds: int) -> None:
        self._lib.den_sim_advance_us(int(microseconds))

    def wheel(self, detents: int) -> None:
        self._lib.den_sim_wheel_turn(int(detents))

    def button(self, mask: int, down: bool) -> None:
        self._lib.den_sim_button(int(mask), 1 if down else 0)

    def press(self, mask: int) -> None:
        self.button(mask, True)
        self.button(mask, False)

    def set_battery(self, percent: int, usb_present: int, charging: int) -> None:
        self._lib.den_sim_set_battery(
            int(percent), int(usb_present), int(charging)
        )

    def show_screen(self, screen: int) -> None:
        self._lib.den_sim_show_screen(int(screen))

    def copy_rgba(self) -> tuple[bytes, int]:
        sim_hash = self._lib.den_sim_copy_rgba(self._rgba, RGBA_BYTES)
        return bytes(self._rgba), int(sim_hash)

    def state(self) -> DenSimStatus:
        self._lib.den_sim_get_state(ctypes.byref(self._status))
        return self._status


# --------------------------------------------------------------------------
# The capture script.
# --------------------------------------------------------------------------


def show(sim: Simulator, screen: int) -> None:
    """Jump to a screen and let the firmware settle on it.

    ``den_sim_show_screen`` restarts from Root and pushes the named screen, so
    a detail screen is reached even from a deep stack. The settle pass is what
    lets ``den_library_bridge_service`` fill a detail table (Album Info, Artist
    Detail, Playlist/Podcast/Audiobook Detail) from the screen's selection --
    without it the first frame would be the empty table the loop was holding.
    """

    sim.show_screen(screen)
    sim.advance(SETTLE_US)
    if screen in DETAIL_SCREENS:
        # The table exists now; draw it again (see DETAIL_SCREENS).
        sim.show_screen(screen)


def prepare_playback(sim: Simulator) -> None:
    """Start the demo library's first album, second track, and open Now Playing.

    This is the product's own path -- Root -> Albums -> Album Info -> a track's
    Centre -- not a direct write into the model, so ``14_now_playing`` shows the
    real title, artist, duration and progress a person would see.
    """

    show(sim, ALBUMS)
    sim.press(DEN_SIM_BTN_CENTRE)  # Albums -> Album Info
    sim.advance(SETTLE_US)  # the library bridge fills the album table
    sim.wheel(1)  # the second track
    sim.press(DEN_SIM_BTN_CENTRE)  # starts it and pushes Now Playing


def capture(sim: Simulator, frames: list) -> dict:
    """Copy one frame and the status beside it, and append it to ``frames``."""

    raw, sim_hash = sim.copy_rgba()
    if not any(raw):
        raise RuntimeError("den_sim_copy_rgba returned an empty framebuffer")
    status = sim.state()

    image = Image.frombytes("RGBA", (WIDTH, HEIGHT), raw)
    colors = image.getcolors(maxcolors=WIDTH * HEIGHT)
    if colors is None:  # cannot happen: maxcolors is the pixel count
        raise RuntimeError("the frame has more colours than pixels")

    frame = {
        "id": "",
        "label": "",
        "width": WIDTH,
        "height": HEIGHT,
        "sha256": hashlib.sha256(raw).hexdigest(),
        "sim_hash": sim_hash,
        "screen": int(status.screen),
        "backlight_on": int(status.backlight_on),
        "playing": int(status.playing),
        "battery_percent": int(status.battery_percent),
        "unique_colors": len(colors),
        # A pixel is non-black when any of its RGB channels is non-zero. The
        # panel's own "light off" fill is (12, 12, 12), so a dark frame is
        # uniform but not black; unique_colors is what tells that apart.
        "non_black_pixels": sum(
            count for count, colour in colors if colour[0] or colour[1] or colour[2]
        ),
    }
    frames.append((frame, image))
    return frame


def capture_frame(
    sim: Simulator, frames: list, frame_id: str, label: str
) -> dict:
    # Capture settled endpoints. The ladder remains visible for 400 ms.
    wait_us = {"00_root": 400_000, "01b_albums_letter_ladder": 160_000,
               "13b_equalizer_custom": 260_000, "14e_np_volume": 260_000}
    if frame_id.startswith(("01_", "02_", "03_", "04_", "05_", "06_", "07_", "08_",
                            "09_", "10_", "12", "14b_", "14c_", "14d_", "14_np_", "accent_0")):
        sim.advance(260_000)
    if frame_id in wait_us:
        sim.advance(wait_us[frame_id])
    frame = capture(sim, frames)
    frame["id"] = frame_id
    frame["label"] = label
    return frame


def capture_gallery(sim: Simulator) -> list:
    """The whole deterministic gallery, in manifest order."""

    frames: list = []

    for screen, frame_id, label in SCREEN_FRAMES:
        if screen == CHARGING:
            # The charging screen is entered the way a cable enters it.
            sim.set_battery(50, 1, 1)
        if screen == NOW_PLAYING:
            prepare_playback(sim)
            sim.advance(200_000)  # real progress and decoded PCM
        else:
            show(sim, screen)
        capture_frame(sim, frames, frame_id, label)
        if screen == NOW_PLAYING:
            # Pause again: the long simulated advances below are then quiet
            # and the rest of the gallery does not depend on a track ending.
            sim.press(DEN_SIM_BTN_PLAY)
            sim.advance(SETTLE_US)
        if screen == CHARGING:
            sim.set_battery(92, 0, 0)
            sim.advance(SETTLE_US)

    # --- the hold switch ---------------------------------------------------
    show(sim, ROOT)
    sim.button(DEN_SIM_BTN_HOLD, True)
    sim.advance(20_000)
    capture_frame(sim, frames, *STATE_FRAMES[0])
    sim.button(DEN_SIM_BTN_HOLD, False)
    sim.advance(20_000)

    # --- low battery -------------------------------------------------------
    sim.set_battery(5, 0, 0)
    sim.advance(2_500_000)  # the battery cadence's own poll
    show(sim, ROOT)
    capture_frame(sim, frames, *STATE_FRAMES[1])
    sim.set_battery(92, 0, 0)
    sim.advance(2_500_000)

    # --- backlight timeout -------------------------------------------------
    # A contact first, so the idle clock starts from a known touch whichever
    # state the light is in; then past the router's 15 s default.
    sim.button(DEN_SIM_BTN_HOLD, True)
    sim.button(DEN_SIM_BTN_HOLD, False)
    sim.advance(16_000_000)
    if int(sim.state().backlight_on) != 0:
        raise RuntimeError("the backlight did not time out after 16 s")
    capture_frame(sim, frames, *STATE_FRAMES[2])
    # Wake it without moving anything (§3.6): the press is consumed by the
    # light and the next pass has a lit screen again.
    sim.button(DEN_SIM_BTN_HOLD, True)
    sim.button(DEN_SIM_BTN_HOLD, False)
    sim.advance(SETTLE_US)
    if int(sim.state().backlight_on) == 0:
        raise RuntimeError("the backlight did not wake on a contact")

    # --- §5.6's five accents ----------------------------------------------
    customisation(sim)
    sim.wheel(2)
    first_sha = None
    for index, name in enumerate(ACCENT_NAMES):
        frame = capture_frame(
            sim, frames, f"accent_{index}", f"Accent: {name}"
        )
        if index == 0:
            first_sha = frame["sha256"]
        sim.press(DEN_SIM_BTN_CENTRE)  # cycle to the next accent
        sim.advance(SETTLE_US)
    # Five presses wrapped the cycle; the screen must be the first frame again.
    raw, _ = sim.copy_rgba()
    if hashlib.sha256(raw).hexdigest() != first_sha:
        raise RuntimeError("the accent cycle did not return to its first frame")

    # --- sub-views and states beyond the seventeen screens -------------------
    # Everything below is captured after the frames above, so no existing
    # frame's timing changes. Each state is still reached by wheel detents
    # and button edges, never by a direct write into the router.

    # §6.5's letter ladder: one burst of seven detents covers more than six
    # rows inside the input service's 400 ms window, so the overlay appears.
    show(sim, ALBUMS)
    sim.wheel(7)
    capture_frame(sim, frames, "01b_albums_letter_ladder",
                  "Albums: letter ladder")

    customisation(sim)
    sim.wheel(4)
    capture_frame(sim, frames, "12b_settings_lower", "Customisation: Progress bar")
    sim.wheel(-4)
    # Album view is a persisted preference and the Albums screen draws a cover
    # grid in both values, so the row's own text is the state to capture.
    sim.press(DEN_SIM_BTN_CENTRE)
    sim.advance(SETTLE_US)
    capture_frame(sim, frames, "12c_settings_album_list",
                  "Settings: Album view List")
    sim.press(DEN_SIM_BTN_CENTRE)  # back to Covers
    sim.advance(SETTLE_US)

    # §4.4's equalizer: moving a band is what turns the header into "Custom".
    show(sim, EQUALIZER)
    sim.wheel(6)
    sim.press(DEN_SIM_BTN_CENTRE)  # the next band
    sim.wheel(-4)
    sim.press(DEN_SIM_BTN_CENTRE)
    sim.wheel(3)
    capture_frame(sim, frames, "13b_equalizer_custom",
                  "Equalizer: Custom curve")

    # §4.4's Now Playing stack: Centre steps Full -> Minimal -> Lyrics ->
    # Queue and Menu steps back to Full without leaving the screen. The track
    # was paused above, so nothing here waits on playback timing.
    show(sim, NOW_PLAYING)
    sim.press(DEN_SIM_BTN_CENTRE)
    capture_frame(sim, frames, "14b_np_minimal", "Now Playing: Minimal")
    sim.press(DEN_SIM_BTN_CENTRE)
    capture_frame(sim, frames, "14c_np_lyrics", "Now Playing: Lyrics")
    sim.press(DEN_SIM_BTN_CENTRE)
    capture_frame(sim, frames, "14d_np_queue", "Now Playing: Queue")
    sim.press(DEN_SIM_BTN_MENU)  # Queue -> Full, still Now Playing
    sim.wheel(10)  # the transient volume bar, drawn only in Full
    capture_frame(sim, frames, "14e_np_volume", "Now Playing: Volume")
    sim.wheel(-10)

    # Reach every other full-player combination via the actual settings rows.
    sim.advance(2_100_000)
    for layout, style in [
        ("beside", "playhead"), ("beside", "waveform"),
        ("sleeve", "waveform"), ("sleeve", "studio"), ("sleeve", "playhead")
    ]:
        customisation(sim)
        sim.wheel(4)
        if (layout, style) == ("sleeve", "waveform"):
            sim.advance(400_000)
            sim.wheel(-1)
        sim.press(DEN_SIM_BTN_CENTRE)
        show(sim, NOW_PLAYING)
        capture_frame(sim, frames, f"14_np_{layout}_{style}",
                      f"Now Playing: {layout}, {style}")

    return frames


# --------------------------------------------------------------------------
# Output: PNGs, the contact sheet, the manifest and baselines.
# --------------------------------------------------------------------------


def write_json(path: Path, data) -> None:
    path.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n")


def make_contact_sheet(frames: list, path: Path, columns: int = 4) -> None:
    label_height = 22
    pad = 8
    rows = (len(frames) + columns - 1) // columns
    sheet = Image.new(
        "RGB",
        (
            columns * WIDTH + (columns + 1) * pad,
            rows * (HEIGHT + label_height) + (rows + 1) * pad,
        ),
        (24, 24, 24),
    )
    draw = ImageDraw.Draw(sheet)
    for index, (frame, image) in enumerate(frames):
        column = index % columns
        row = index // columns
        x = pad + column * (WIDTH + pad)
        y = pad + row * (HEIGHT + label_height + pad)
        sheet.paste(image.convert("RGB"), (x, y))
        draw.text(
            (x, y + HEIGHT + 4),
            f"{frame['id']}  {frame['label']}  colors={frame['unique_colors']}",
            fill=(230, 230, 230),
        )
    sheet.save(path)


def write_gallery(frames: list, out_dir: Path) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    for frame, image in frames:
        image.save(out_dir / f"{frame['id']}.png")
    write_json(
        out_dir / "manifest.json",
        {"frames": [frame for frame, _ in frames]},
    )
    make_contact_sheet(frames, out_dir / "contact_sheet.png")


def baseline_of(frames: list) -> dict:
    return {
        "version": 1,
        "frames": {
            frame["id"]: {
                "label": frame["label"],
                "sha256": frame["sha256"],
                "sim_hash": frame["sim_hash"],
                "unique_colors": frame["unique_colors"],
                # The simulator state captured beside the pixels: the same
                # picture drawn for the wrong reason must not pass a check.
                # Baselines written before these fields existed simply do not
                # record them, and the check skips what a record does not
                # carry -- so old baselines keep their meaning.
                "screen": frame["screen"],
                "backlight_on": frame["backlight_on"],
                "playing": frame["playing"],
                "battery_percent": frame["battery_percent"],
            }
            for frame, _ in frames
        },
    }


def write_diff(previous_png: Path, current: "Image.Image", path: Path) -> bool:
    """Save a red-on-dim diff, or return False when there is no old PNG."""

    if not previous_png.exists():
        return False
    with Image.open(previous_png) as opened:
        previous = opened.convert("RGBA")
    if previous.size != current.size:
        return False
    from PIL import ImageChops

    difference = ImageChops.difference(previous, current).convert("L")
    mask = difference.point(lambda value: 255 if value else 0)
    grey = current.convert("L").point(lambda value: value // 3)
    base = Image.merge(
        "RGBA", (grey, grey, grey, Image.new("L", current.size, 255))
    )
    red = Image.new("RGBA", current.size, (255, 0, 0, 255))
    Image.composite(red, base, mask).save(path)
    return True


def check_baseline(
    baseline_path: Path,
    frames: list,
    prev_dir: Path | None,
    diff_dir: Path | None,
    fallback_diff_dir: Path,
) -> int:
    try:
        baseline = json.loads(baseline_path.read_text())
    except (OSError, json.JSONDecodeError) as exc:
        print(f"baseline: cannot read {baseline_path}: {exc}", file=sys.stderr)
        return 2
    if (
        not isinstance(baseline, dict)
        or not isinstance(baseline.get("frames"), dict)
        or type(baseline.get("version")) is not int
        or baseline.get("version") != 1
    ):
        print(
            f"baseline: {baseline_path} is not a version 1 baseline",
            file=sys.stderr,
        )
        return 2

    expected = baseline["frames"]
    current = {frame["id"]: (frame, image) for frame, image in frames}

    missing = sorted(set(expected) - set(current))
    extra = sorted(set(current) - set(expected))
    if missing:
        print("baseline: frames missing from this capture: " + ", ".join(missing))
    if extra:
        print("baseline: frames not in the baseline: " + ", ".join(extra))

    failed = []
    for frame_id in sorted(set(expected) & set(current)):
        record = expected[frame_id]
        wanted = record.get("sha256") if isinstance(record, dict) else None
        frame, image = current[frame_id]
        # Pixels are not the whole frame: the simulator hash and the state
        # captured beside the pixels are compared too, when the baseline
        # records them. A frame that draws the same picture for the wrong
        # reason -- the wrong screen, the light off, a track playing that
        # should be paused -- used to pass on its sha256 alone.
        mismatches = []
        if wanted != frame["sha256"]:
            mismatches.append(("sha256", wanted, frame["sha256"]))
        if isinstance(record, dict):
            for field in ("sim_hash", "unique_colors", "screen",
                          "backlight_on", "playing", "battery_percent"):
                if field in record and record[field] != frame.get(field):
                    mismatches.append((field, record[field], frame.get(field)))
        if mismatches:
            failed.append(frame_id)
            for field, expected_value, got in mismatches:
                print(
                    f"FAIL {frame_id}: {field} {got} "
                    f"!= baseline {expected_value}"
                )
            if prev_dir is not None and any(
                    field == "sha256" for field, _, _ in mismatches):
                target = (diff_dir or fallback_diff_dir) / f"diff_{frame_id}.png"
                target.parent.mkdir(parents=True, exist_ok=True)
                if not write_diff(prev_dir / f"{frame_id}.png", image, target):
                    print(f"     no previous PNG for {frame_id} in {prev_dir}")

    if not missing and not extra and not failed:
        print(f"baseline: {len(current)} frames match {baseline_path}")
        return 0
    print(
        f"baseline: {len(failed)} changed, {len(missing)} missing, "
        f"{len(extra)} extra"
    )
    return 1


# --------------------------------------------------------------------------
# The command line.
# --------------------------------------------------------------------------


def default_dylib() -> Path:
    return REPO_ROOT / "build" / "firmware" / "libdenpod_sim.dylib"


def default_out_dir() -> Path:
    return REPO_ROOT / "build" / "tools" / "gallery"


def parse_args(argv) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Capture DenPod's seventeen screens as deterministic RGBA frames."
    )
    parser.add_argument(
        "--dylib",
        type=Path,
        default=default_dylib(),
        help=f"the host simulator library (default: {default_dylib()})",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=default_out_dir(),
        help=f"where PNGs, the contact sheet and the manifest go "
        f"(default: {default_out_dir()})",
    )
    parser.add_argument(
        "--auto-build",
        action="store_true",
        help="run `make -f mk/firmware.mk firmware-sim` before capturing "
        "(incremental, run unconditionally)",
    )
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--write-baseline",
        type=Path,
        metavar="PATH",
        help="write a version 1 baseline JSON after capturing",
    )
    mode.add_argument(
        "--check-baseline",
        type=Path,
        metavar="PATH",
        help="compare this capture with a baseline JSON; non-zero on any change",
    )
    parser.add_argument(
        "--prev-dir",
        type=Path,
        help="directory of the previous PNGs, for pixel diffs on a mismatch",
    )
    parser.add_argument(
        "--baseline-dir",
        type=Path,
        help="alias for --prev-dir: a directory of previous PNGs to diff against",
    )
    parser.add_argument(
        "--diff-dir",
        type=Path,
        help="where diff_<id>.png goes (default: --out-dir)",
    )
    return parser.parse_args(argv)


def main(argv=None) -> int:
    args = parse_args(argv)

    if _PIL_ERROR is not None:
        print(
            "den_screen_gallery: Pillow is required for PNG output and the "
            f"contact sheet ({_PIL_ERROR}); install it with `pip install Pillow`",
            file=sys.stderr,
        )
        return 2

    dylib = args.dylib.expanduser()
    if not dylib.is_absolute():
        dylib = Path.cwd() / dylib
    out_dir = args.out_dir.expanduser()
    if not out_dir.is_absolute():
        out_dir = Path.cwd() / out_dir

    # TOOL-06: --auto-build invokes the incremental firmware-sim target
    # unconditionally; an existence-only guard would capture a stale dylib.
    if args.auto_build:
        try:
            subprocess.run(
                ["make", "-f", "mk/firmware.mk", "firmware-sim"],
                cwd=REPO_ROOT,
                check=True,
            )
        except (OSError, subprocess.CalledProcessError) as exc:
            print(
                f"den_screen_gallery: the simulator build failed: {exc}",
                file=sys.stderr,
            )
            return 2
    if not dylib.exists():
        print(
            f"den_screen_gallery: {dylib} is missing; build it with "
            "`make -f mk/firmware.mk firmware-sim` or pass --auto-build",
            file=sys.stderr,
        )
        return 2

    sim = Simulator(dylib)
    # The ABI check comes before every other call into the library.
    actual = sim.status_size()
    expected = ctypes.sizeof(DenSimStatus)
    if actual != expected:
        print(
            f"den_screen_gallery: den_sim_status_size() is {actual} but "
            f"ctypes says {expected}; the dylib and this script disagree",
            file=sys.stderr,
        )
        return 2

    # Decode on every slice: the capture never waits on an audio ring drain.
    sim.set_audio_pacing(False)
    try:
        sim.start()
        frames = capture_gallery(sim)
    finally:
        sim.stop()

    write_gallery(frames, out_dir)

    if args.write_baseline is not None:
        baseline_path = args.write_baseline.expanduser()
        if not baseline_path.is_absolute():
            baseline_path = Path.cwd() / baseline_path
        baseline_path.parent.mkdir(parents=True, exist_ok=True)
        write_json(baseline_path, baseline_of(frames))
        print(f"baseline: wrote {len(frames)} frames to {baseline_path}")

    if args.check_baseline is not None:
        baseline_path = args.check_baseline.expanduser()
        if not baseline_path.is_absolute():
            baseline_path = Path.cwd() / baseline_path
        prev_dir = args.prev_dir or args.baseline_dir
        if prev_dir is not None:
            prev_dir = prev_dir.expanduser()
            if not prev_dir.is_absolute():
                prev_dir = Path.cwd() / prev_dir
        diff_dir = args.diff_dir
        if diff_dir is not None:
            diff_dir = diff_dir.expanduser()
            if not diff_dir.is_absolute():
                diff_dir = Path.cwd() / diff_dir
        return check_baseline(baseline_path, frames, prev_dir, diff_dir, out_dir)

    print(f"gallery: {len(frames)} frames in {out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
