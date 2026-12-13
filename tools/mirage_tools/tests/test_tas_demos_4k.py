"""Test suite to validate, run, and record every .demo file in tas-demos/ in 4K (3840x2160).

Offline validation runs by default:
    python -m unittest tools/mirage_tools/tests/test_tas_demos_4k.py -v

Full live in-game 4K recording (launches MirrorsEdge.exe for every demo in tas-demos/):
    $env:MIRAGE_RUN_TAS_4K = "1"
    uv run python -m unittest tools/mirage_tools/tests/test_tas_demos_4k.py -v

Or directly via the Mirage CLI:
    uv run mirage tas test-all
"""

from __future__ import annotations

import os
import shutil
import unittest
from pathlib import Path

from tools.mirage_tools.tas_render import build_render_job, inspect_demo, run_render_job

ROOT = Path(__file__).resolve().parents[3]
DEMOS_DIR = ROOT / "tas-demos"
OUT_DIR_4K = ROOT / "build" / "tas-renders-4k"
WIDTH_4K = 3840
HEIGHT_4K = 2160


class TasDemos4KTests(unittest.TestCase):
    def _all_demos(self) -> list[Path]:
        self.assertTrue(DEMOS_DIR.is_dir(), f"Missing demos directory: {DEMOS_DIR}")
        demos = sorted(DEMOS_DIR.glob("*.demo"))
        self.assertGreater(len(demos), 0, f"No .demo files found in {DEMOS_DIR}")
        return demos

    def test_all_tas_demos_parse_and_build_4k_jobs(self) -> None:
        """Offline test: verify every .demo in tas-demos/ parses cleanly and produces a valid 4K render job."""
        demos = self._all_demos()
        for demo in demos:
            with self.subTest(demo=demo.name):
                summary = inspect_demo(demo)
                self.assertGreater(summary.frames, 0, f"{demo.name} has 0 frames")
                self.assertGreater(summary.duration, 0.0, f"{demo.name} has 0 duration")

                out_mp4 = OUT_DIR_4K / f"{demo.stem}.mp4"
                job = build_render_job(
                    demo=demo,
                    output=out_mp4,
                    width=WIDTH_4K,
                    height=HEIGHT_4K,
                    fps=60.0,
                    quality="ultra",
                    headless=True,
                    quit_after=True,
                )
                self.assertEqual(job["width"], WIDTH_4K)
                self.assertEqual(job["height"], HEIGHT_4K)
                self.assertEqual(job["demo"], str(demo.resolve()))
                self.assertEqual(job["output"], str(out_mp4.resolve()))
                self.assertTrue(job["headless"])
                self.assertTrue(job["quit"])

    @unittest.skipUnless(
        os.environ.get("MIRAGE_RUN_TAS_4K", "").strip().lower() in {"1", "true", "yes", "on"},
        "Set MIRAGE_RUN_TAS_4K=1 (or run `uv run mirage tas test-all`) to launch Mirror's Edge and record all demos in 4K.",
    )
    def test_run_and_record_all_tas_demos_4k(self) -> None:
        """Live in-game test: launch Mirror's Edge headlessly and record every .demo in tas-demos/ at 3840x2160."""
        from tools.mirage_tools.gametest import find_game_dir

        game_dir = Path(os.environ["MIRAGE_GAME_DIR"]) if os.environ.get("MIRAGE_GAME_DIR") else find_game_dir()
        self.assertIsNotNone(game_dir, "Mirror's Edge Binaries directory not found (set MIRAGE_GAME_DIR)")
        assert game_dir is not None

        ffmpeg = os.environ.get("FFMPEG_PATH") or os.environ.get("MIRAGE_FFMPEG_PATH") or "ffmpeg"
        ffmpeg_bin = shutil.which(ffmpeg) if not Path(ffmpeg).is_file() else str(Path(ffmpeg).resolve())
        self.assertIsNotNone(ffmpeg_bin, f"ffmpeg not found: {ffmpeg}")
        assert ffmpeg_bin is not None

        OUT_DIR_4K.mkdir(parents=True, exist_ok=True)
        for demo in self._all_demos():
            with self.subTest(demo=demo.name):
                summary = inspect_demo(demo)
                out_mp4 = OUT_DIR_4K / f"{demo.stem}.mp4"
                if out_mp4.exists():
                    out_mp4.unlink()

                job = build_render_job(
                    demo=demo,
                    output=out_mp4,
                    width=WIDTH_4K,
                    height=HEIGHT_4K,
                    fps=60.0,
                    quality="ultra",
                    ffmpeg=ffmpeg_bin,
                    headless=True,
                    quit_after=True,
                )
                result = run_render_job(job, summary.frames, game_dir)
                self.assertTrue(result.get("ok"), f"{demo.name} failed at {result.get('stage')}: {result.get('error')}")
                self.assertGreater(int(result.get("captured", 0)), 0, f"{demo.name} captured 0 frames")
                self.assertEqual(int(result.get("width", 0)), WIDTH_4K)
                self.assertEqual(int(result.get("height", 0)), HEIGHT_4K)
                self.assertTrue(out_mp4.is_file() and out_mp4.stat().st_size > 0, f"{out_mp4} missing or empty")


if __name__ == "__main__":
    unittest.main()
