"""Unit tests for tools/mirage_tools/tas_render.py (MTAS .demo parsing, conversion, job config)."""

from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path

from tools.mirage_tools.tas_render import (
    StallTracker,
    _cleanup_cancelled_render,
    build_render_job,
    classify_log_level,
    convert_mtas_to_json,
    format_log_html,
    inspect_demo,
    parse_checkpoint_slot,
    parse_mtas_demo,
    parse_resolution,
    resolve_codec,
)

ROOT = Path(__file__).resolve().parents[3]
TAS_DEMOS = ROOT / "tas-demos"


class TasRenderTests(unittest.TestCase):
    def test_parse_all_example_mtas_demos(self) -> None:
        expected = {
            "6A_Start_kind_of_slow.demo": (604, False, False),
            "Chapter_3C_chain.demo": (937, True, True),
            "The Boat TAS.demo": (2394, True, False),
            "flight inside beamer.demo": (884, True, True),
            "flight wallbost fence.demo": (812, True, True),
        }
        for name, (frames, has_cmd, has_pos) in expected.items():
            summary, inputs = parse_mtas_demo(TAS_DEMOS / name)
            self.assertEqual(summary.format, "mtas-v2", name)
            self.assertEqual(summary.frames, frames, name)
            self.assertEqual(bool(summary.command), has_cmd, name)
            self.assertEqual(summary.has_start_pos, has_pos, name)
            self.assertGreater(len(inputs), 0, name)

    def test_convert_mtas_to_json_and_inspect(self) -> None:
        src = TAS_DEMOS / "Chapter_3C_chain.demo"
        with tempfile.TemporaryDirectory() as td:
            dst = Path(td) / "chapter3c.json"
            s1 = convert_mtas_to_json(src, dst)
            self.assertTrue(dst.is_file())
            data = json.loads(dst.read_text(encoding="utf-8"))
            self.assertEqual(data["frames"], s1.frames)
            self.assertEqual(data["command"], s1.command)
            self.assertTrue(data["mtasFixedRand"])

            s2 = inspect_demo(dst)
            self.assertEqual(s2.frames, s1.frames)
            self.assertEqual(s2.key_events, s1.key_events)
            self.assertEqual(s2.mouse_events, s1.mouse_events)

    def test_parse_resolution(self) -> None:
        self.assertEqual(parse_resolution("1920x1080"), (1920, 1080))
        self.assertEqual(parse_resolution("3840X2160"), (3840, 2160))

    def test_build_render_job(self) -> None:
        job = build_render_job(
            demo=TAS_DEMOS / "Chapter_3C_chain.demo",
            output=Path("out.mp4"),
            width=2560,
            height=1440,
            fps=120.0,
            fps_mode="interpolate",
            quality="ultra",
            fov=110.0,
            msaa=4,
            hud=False,
            shadows=True,
            bloom=False,
            motion_blur=False,
            post_process=True,
            fog=None,
            decals=None,
            particles=None,
            gamma=2.2,
            screen_percentage=100,
            exec_commands=("stat none",),
            ffmpeg="ffmpeg",
            codec="libx264",
            crf=14,
            preset="slow",
            pix_fmt="yuv420p",
            extra_args=("-movflags", "+faststart"),
            headless=True,
            quit_after=True,
            start_frame=10,
            end_frame=500,
        )
        self.assertEqual(job["width"], 2560)
        self.assertEqual(job["height"], 1440)
        self.assertEqual(job["fps"], 120.0)
        self.assertEqual(job["fpsMode"], "interpolate")
        self.assertEqual(job["graphics"]["preset"], "ultra")
        self.assertEqual(job["graphics"]["msaa"], 4)
        self.assertFalse(job["graphics"]["hud"])
        self.assertEqual(job["graphics"]["shadows"], 1)
        self.assertEqual(job["graphics"]["bloom"], 0)
        self.assertEqual(job["graphics"]["fog"], -1)
        self.assertEqual(job["startFrame"], 10)
        self.assertEqual(job["endFrame"], 500)

    def test_checkpoint_slot_bindings(self) -> None:
        slot = parse_checkpoint_slot("2:F7:F8")
        self.assertEqual(slot, {"slot": 2, "saveKey": "F7", "loadKey": "F8"})
        job = build_render_job(
            demo=TAS_DEMOS / "Chapter_3C_chain.demo",
            output=Path("out.mp4"),
            width=1920,
            height=1080,
            fps=60.0,
            fps_mode="cfr",
            quality="high",
            fov=0.0,
            msaa=0,
            hud=True,
            shadows=None,
            bloom=None,
            motion_blur=None,
            post_process=None,
            fog=None,
            decals=None,
            particles=None,
            gamma=0.0,
            screen_percentage=0,
            exec_commands=(),
            ffmpeg="ffmpeg",
            codec="libx264",
            crf=16,
            preset="medium",
            pix_fmt="yuv420p",
            extra_args=(),
            headless=True,
            quit_after=True,
            start_frame=0,
            end_frame=0,
            checkpoints=[{"slot": 0, "saveKey": "F5", "loadKey": "F6"}, slot],
            checkpoint_passthrough=False,
        )
        self.assertEqual(len(job["checkpoints"]), 2)
        self.assertEqual(job["checkpoints"][0]["saveKey"], "F5")
        self.assertEqual(job["checkpoints"][1]["loadKey"], "F8")
        self.assertFalse(job["checkpointPassthrough"])

    def test_stall_tracker_detects_and_recovers(self) -> None:
        tr = StallTracker(warn_after=10.0, critical_after=30.0)
        s0 = tr.update("rendering", 12, now=100.0)
        self.assertEqual(s0.level, "ok")
        self.assertFalse(s0.newly_triggered)

        s1 = tr.update("rendering", 12, now=109.9)
        self.assertEqual(s1.level, "ok")

        s2 = tr.update("rendering", 12, now=110.5)
        self.assertEqual(s2.level, "warn")
        self.assertTrue(s2.newly_triggered)
        self.assertIn("frame 12", s2.message)

        # Staying in warn does not re-trigger log spam
        s3 = tr.update("rendering", 12, now=120.0)
        self.assertEqual(s3.level, "warn")
        self.assertFalse(s3.newly_triggered)

        # Escalates to critical at 30s
        s4 = tr.update("rendering", 12, now=131.0)
        self.assertEqual(s4.level, "critical")
        self.assertTrue(s4.newly_triggered)
        self.assertIn("STALLED", s4.message)

        # Advancing a frame clears the stall and marks recovery
        s5 = tr.update("rendering", 13, now=132.0)
        self.assertEqual(s5.level, "ok")
        self.assertTrue(s5.recovered)
        self.assertEqual(s5.message, "")

        # Changing stage also resets the stall timer
        tr.update("load-level", 0, now=200.0)
        self.assertEqual(tr.update("load-level", 0, now=215.0).level, "warn")
        s6 = tr.update("rendering", 0, now=216.0)
        self.assertEqual(s6.level, "ok")
        self.assertTrue(s6.recovered)

    def test_cleanup_cancelled_render_removes_stale_files(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            job_path = root / "tas-render.json"
            result_path = root / "tas-render-result.json"
            tmp_result = root / "tas-render-result.json.tmp"
            partial_mp4 = root / "partial.mp4"
            for p in (job_path, result_path, tmp_result, partial_mp4):
                p.write_bytes(b"partial")

            _cleanup_cancelled_render(None, job_path, result_path, partial_mp4)
            for p in (job_path, result_path, tmp_result, partial_mp4):
                self.assertFalse(p.exists(), f"Expected {p.name} to be cleaned up on cancel")

    def test_resolve_codec_amd_nvidia_cpu(self) -> None:
        # Offline / no ffmpeg_bin: explicit gpu vendor maps directly to AMD AMF / NVIDIA NVENC / CPU
        self.assertEqual(resolve_codec(None, codec="auto", gpu="amd"), "h264_amf")
        self.assertEqual(resolve_codec(None, codec="hevc", gpu="amd"), "hevc_amf")
        self.assertEqual(resolve_codec(None, codec="av1", gpu="amd"), "av1_amf")
        self.assertEqual(resolve_codec(None, codec="auto", gpu="nvidia"), "h264_nvenc")
        self.assertEqual(resolve_codec(None, codec="hevc", gpu="nvidia"), "hevc_nvenc")
        self.assertEqual(resolve_codec(None, codec="av1", gpu="nvidia"), "av1_nvenc")
        self.assertEqual(resolve_codec(None, codec="auto", gpu="cpu"), "libx264")
        self.assertEqual(resolve_codec(None, codec="hevc", gpu="cpu"), "libx265")
        self.assertEqual(resolve_codec(None, codec="hevc_amf", gpu="auto"), "hevc_amf")

    def test_colored_log_formatting(self) -> None:
        self.assertEqual(classify_log_level("[error] Cannot load nvcuda.dll"), "ERROR")
        self.assertEqual(classify_log_level("[warning] Stuck on frame 12 for 11.0s"), "WARNING")
        self.assertEqual(classify_log_level("[debug] created Inline hook #1"), "DEBUG")
        self.assertEqual(classify_log_level("=== Demo 1/6 ==="), "STAGE")
        self.assertEqual(classify_log_level("Resumed progress (frame 13)"), "SUCCESS")

        rendered = format_log_html("Conversion failed! <test>", source="ffmpeg")
        self.assertIn("[ffmpeg]", rendered)
        self.assertIn("#ff6b7a", rendered)
        self.assertIn("&lt;test&gt;", rendered)


if __name__ == "__main__":
    unittest.main()
