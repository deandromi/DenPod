#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""test_gallery.py -- the screen gallery's own contract.

The gallery is a measuring instrument, so these cases check the instrument
before they check a picture: every frame the specification names is produced at
320x240 RGBA, a lit screen is not a blank field, the backlight-off frame really
has the light off, the five accents are five different images, two captures are
byte-identical, and a baseline refuses exactly one mutated hash while naming
the frame.

What a green run proves is that the firmware's existing screens can be captured
and compared deterministically. It decides no visual of its own (AGENTS.md
§3.2): the expected frames are the ones the firmware already draws.
"""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from PIL import Image

REPO_ROOT = Path(__file__).resolve().parents[3]
GALLERY = REPO_ROOT / "tools" / "render" / "den_screen_gallery.py"
DYLIB = REPO_ROOT / "build" / "firmware" / "libdenpod_sim.dylib"
REPO_BASELINE = REPO_ROOT / "tools" / "render" / "baseline_hashes.json"

SCREEN_IDS = [
    "00_root",
    "01_albums",
    "02_album_info",
    "03_artists",
    "04_artist_detail",
    "05_playlists",
    "06_playlist_detail",
    "07_podcasts",
    "08_podcast_detail",
    "09_audiobooks",
    "10_audiobook_detail",
    "12_settings",
    "13_equalizer",
    "14_now_playing",
    "15_charging",
    "16_sync",
    "17_error",
]
STATE_IDS = ["state_hold", "state_low_battery", "state_backlight_off"]
ACCENT_IDS = [f"accent_{index}" for index in range(5)]
# The sub-views and states captured after the seventeen screens, in capture
# order: the Albums letter ladder, two deeper Settings states, an adjusted
# equalizer curve, and Now Playing's Minimal/Lyrics/Queue views plus the
# volume overlay.
EXTRA_IDS = [
    "01b_albums_letter_ladder",
    "12b_settings_lower",
    "12c_settings_album_list",
    "13b_equalizer_custom",
    "14b_np_minimal",
    "14c_np_lyrics",
    "14d_np_queue",
    "14e_np_volume",
    "14_np_beside_playhead",
    "14_np_beside_waveform",
    "14_np_sleeve_waveform",
    "14_np_sleeve_studio",
    "14_np_sleeve_playhead",
]
EXPECTED_IDS = SCREEN_IDS + STATE_IDS + ACCENT_IDS + EXTRA_IDS


def ensure_dylib() -> None:
    if DYLIB.exists():
        return
    subprocess.run(
        ["make", "-f", "mk/firmware.mk", "firmware-sim"],
        cwd=REPO_ROOT,
        check=True,
    )


def run_gallery(out_dir: Path, *extra: str) -> subprocess.CompletedProcess:
    return subprocess.run(
        [
            sys.executable,
            str(GALLERY),
            "--dylib",
            str(DYLIB),
            "--out-dir",
            str(out_dir),
            *extra,
        ],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
    )


def read_manifest(out_dir: Path) -> dict:
    return json.loads((out_dir / "manifest.json").read_text())


class GalleryTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        ensure_dylib()
        cls._tmp = tempfile.TemporaryDirectory()
        cls.out_dir = Path(cls._tmp.name) / "gallery"
        result = run_gallery(cls.out_dir)
        if result.returncode != 0:
            raise RuntimeError(
                f"the gallery refused ({result.returncode}):\n"
                f"{result.stdout}\n{result.stderr}"
            )
        cls.manifest = read_manifest(cls.out_dir)
        cls.frames = {frame["id"]: frame for frame in cls.manifest["frames"]}

    @classmethod
    def tearDownClass(cls) -> None:
        cls._tmp.cleanup()

    def test_every_expected_frame_is_captured_in_order(self) -> None:
        ids = [frame["id"] for frame in self.manifest["frames"]]
        self.assertEqual(ids, EXPECTED_IDS)

    def test_every_frame_is_a_320x240_rgba_png(self) -> None:
        for frame in self.manifest["frames"]:
            path = self.out_dir / f"{frame['id']}.png"
            self.assertTrue(path.exists(), frame["id"])
            with Image.open(path) as image:
                self.assertEqual(image.size, (320, 240), frame["id"])
                self.assertEqual(image.mode, "RGBA", frame["id"])
            self.assertEqual(frame["width"], 320)
            self.assertEqual(frame["height"], 240)

    def test_contact_sheet_exists_and_is_not_empty(self) -> None:
        sheet = self.out_dir / "contact_sheet.png"
        self.assertTrue(sheet.exists())
        self.assertGreater(sheet.stat().st_size, 0)
        with Image.open(sheet) as image:
            self.assertGreater(image.size[0], 320)
            self.assertGreater(image.size[1], 240)

    def test_lit_frames_have_content_and_the_dark_frame_is_dark(self) -> None:
        off = self.frames["state_backlight_off"]
        self.assertEqual(off["backlight_on"], 0)
        # The panel's light-off fill is one uniform colour, not a picture.
        self.assertEqual(off["unique_colors"], 1)

        for frame in self.manifest["frames"]:
            if frame["id"] == "state_backlight_off":
                continue
            self.assertEqual(frame["backlight_on"], 1, frame["id"])
            self.assertGreater(frame["unique_colors"], 1, frame["id"])

    def test_the_five_accents_are_five_different_frames(self) -> None:
        hashes = {self.frames[frame_id]["sha256"] for frame_id in ACCENT_IDS}
        self.assertEqual(len(hashes), len(ACCENT_IDS))

    def test_expanded_states_differ_from_the_screen_they_extend(self) -> None:
        bases = {
            "01b_albums_letter_ladder": "01_albums",
            "12b_settings_lower": "12_settings",
            "12c_settings_album_list": "12_settings",
            "13b_equalizer_custom": "13_equalizer",
            "14b_np_minimal": "14_now_playing",
            "14c_np_lyrics": "14_now_playing",
            "14d_np_queue": "14_now_playing",
            "14e_np_volume": "14_now_playing",
            "14_np_beside_playhead": "14_now_playing",
            "14_np_beside_waveform": "14_now_playing",
            "14_np_sleeve_waveform": "14_now_playing",
            "14_np_sleeve_studio": "14_now_playing",
            "14_np_sleeve_playhead": "14_now_playing",
        }
        self.assertEqual(set(bases), set(EXTRA_IDS))
        for extra, base in bases.items():
            self.assertNotEqual(
                self.frames[extra]["sha256"],
                self.frames[base]["sha256"],
                f"{extra} is the same picture as {base}",
            )

        # Every added frame is a different picture, and the four Now Playing
        # views in particular are four of them.
        hashes = [self.frames[frame_id]["sha256"] for frame_id in EXTRA_IDS]
        self.assertEqual(len(set(hashes)), len(hashes))
        np_ids = [
            "14_now_playing",
            "14b_np_minimal",
            "14c_np_lyrics",
            "14d_np_queue",
        ]
        self.assertEqual(
            len({self.frames[frame_id]["sha256"] for frame_id in np_ids}),
            len(np_ids),
        )

    def test_two_captures_are_byte_identical(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            second_out = Path(tmp) / "gallery"
            result = run_gallery(second_out)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            second = read_manifest(second_out)
            second_frames = {frame["id"]: frame for frame in second["frames"]}
            self.assertEqual(set(second_frames), set(self.frames))
            for frame_id in EXPECTED_IDS:
                self.assertEqual(
                    second_frames[frame_id]["sha256"],
                    self.frames[frame_id]["sha256"],
                    frame_id,
                )

    def test_baseline_round_trip_and_one_mutation_is_refused(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            baseline = tmp_dir / "baseline.json"
            out_dir = tmp_dir / "gallery"

            written = run_gallery(out_dir, "--write-baseline", str(baseline))
            self.assertEqual(
                written.returncode, 0, written.stdout + written.stderr
            )
            self.assertTrue(baseline.exists())
            data = json.loads(baseline.read_text())
            self.assertEqual(data["version"], 1)
            self.assertEqual(set(data["frames"]), set(EXPECTED_IDS))

            checked = run_gallery(out_dir, "--check-baseline", str(baseline))
            self.assertEqual(
                checked.returncode, 0, checked.stdout + checked.stderr
            )

            victim = "14_now_playing"
            data["frames"][victim]["sha256"] = "0" * 64
            mutated = tmp_dir / "mutated.json"
            mutated.write_text(
                json.dumps(data, indent=2, sort_keys=True) + "\n"
            )

            refused = run_gallery(out_dir, "--check-baseline", str(mutated))
            self.assertNotEqual(refused.returncode, 0)
            self.assertIn(victim, refused.stdout + refused.stderr)

    def test_repository_baseline_when_one_exists(self) -> None:
        if not REPO_BASELINE.exists():
            self.skipTest(f"no baseline at {REPO_BASELINE}")
        with tempfile.TemporaryDirectory() as tmp:
            result = run_gallery(
                Path(tmp) / "gallery", "--check-baseline", str(REPO_BASELINE)
            )
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


def load_gallery_module():
    """The gallery as a module; its PIL imports are function-local."""
    import importlib.util

    spec = importlib.util.spec_from_file_location("den_screen_gallery", GALLERY)
    module = importlib.util.module_from_spec(spec)
    sys.modules["den_screen_gallery"] = module
    spec.loader.exec_module(module)
    return module


den_screen_gallery = load_gallery_module()


class BaselineStateComparison(unittest.TestCase):
    """The baseline compares the state beside the pixels, not only the pixels.

    A frame that draws the same picture for the wrong reason -- the wrong
    screen, the light off, a track playing that should be paused -- used to
    pass on its sha256 alone. These cases drive check_baseline directly with
    crafted records; prev_dir is None so no PNG and no PIL is involved.
    """

    def record(self, **overrides):
        record = {
            "label": "boot",
            "sha256": "a" * 64,
            "sim_hash": 12345,
            "unique_colors": 7,
            "screen": 1,
            "backlight_on": 1,
            "playing": 0,
            "battery_percent": 80,
        }
        record.update(overrides)
        return record

    def check(self, directory, baseline_record, current_record):
        baseline_path = Path(directory) / "baseline.json"
        baseline_path.write_text(json.dumps(
            {"version": 1, "frames": {"boot": baseline_record}}))
        frame = dict(current_record, id="boot")
        return den_screen_gallery.check_baseline(
            baseline_path, [(frame, None)], None, None, Path(directory))

    def test_an_identical_frame_passes(self):
        with tempfile.TemporaryDirectory() as directory:
            code = self.check(directory, self.record(), self.record())
        self.assertEqual(0, code)

    def test_a_sim_hash_only_mutation_is_refused(self):
        # Same pixels, same colors -- only the simulator hash moved.
        with tempfile.TemporaryDirectory() as directory:
            code = self.check(directory, self.record(),
                              self.record(sim_hash=999))
        self.assertEqual(1, code)

    def test_a_backlight_state_mutation_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            code = self.check(directory, self.record(),
                              self.record(backlight_on=0))
        self.assertEqual(1, code)

    def test_a_screen_state_mutation_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            code = self.check(directory, self.record(), self.record(screen=2))
        self.assertEqual(1, code)

    def test_a_battery_state_mutation_is_refused(self):
        with tempfile.TemporaryDirectory() as directory:
            code = self.check(directory, self.record(),
                              self.record(battery_percent=5))
        self.assertEqual(1, code)

    def test_an_old_format_baseline_keeps_its_meaning(self):
        # Records written before the state fields existed carry only these
        # four; the check skips what a record does not record.
        old_format = {key: self.record()[key]
                      for key in ("label", "sha256", "sim_hash", "unique_colors")}
        with tempfile.TemporaryDirectory() as directory:
            code = self.check(directory, old_format,
                              self.record(screen=99, backlight_on=0,
                                          playing=1, battery_percent=0))
        self.assertEqual(0, code)

    def test_the_tracked_baseline_records_no_state_fields_yet(self):
        # Documents where the tracked baseline stands: regenerating it would
        # add the state comparison, and that is the owner's call.
        if not REPO_BASELINE.exists():
            self.skipTest(f"no baseline at {REPO_BASELINE}")
        baseline = json.loads(REPO_BASELINE.read_text())
        for frame_id, record in baseline["frames"].items():
            self.assertNotIn("screen", record, frame_id)


if __name__ == "__main__":
    unittest.main()
