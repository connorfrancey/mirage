"""`mirage tas`: inspect, convert, and headlessly render TAS demos (.demo / .json) with FFmpeg.

Supports MTAS binary demos (v1 and v2, 62 Hz) and Mirage JSON replays:
  uv run mirage tas info tas-demos/Chapter_3C_chain.demo
  uv run mirage tas convert tas-demos/Chapter_3C_chain.demo out.json
  uv run mirage tas render tas-demos/Chapter_3C_chain.demo -o out.mp4 --res 1920x1080 --fps 60 --quality ultra
"""

from __future__ import annotations

import html
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path

import click
from rich.console import Console
from rich.progress import BarColumn, Progress, TextColumn, TimeElapsedColumn
from rich.table import Table

try:
    from loguru import logger as _loguru_logger
except ImportError:  # pragma: no cover - fallback when running outside uv venv
    _loguru_logger = None

_LOGURU_CONFIGURED = False


def _get_logger(source: str = "tas"):
    global _LOGURU_CONFIGURED
    if _loguru_logger is None:
        return None
    if not _LOGURU_CONFIGURED:
        _loguru_logger.remove()
        _loguru_logger.add(
            sys.stderr,
            colorize=True,
            format=(
                "<green>{time:HH:mm:ss}</green> | "
                "<level>{level: <7}</level> | "
                "<cyan>{extra[source]}</cyan> - <level>{message}</level>"
            ),
            level="INFO",
        )
        _LOGURU_CONFIGURED = True
    return _loguru_logger.bind(source=source)


_LOG_COLORS: dict[str, str] = {
    "ERROR": "#ff6b7a",
    "CRITICAL": "#ff4d6d",
    "WARNING": "#ffd166",
    "SUCCESS": "#7ee787",
    "STAGE": "#56d4ff",
    "DEBUG": "#6c7a96",
    "INFO": "#cfd8e8",
}

_SOURCE_COLORS: dict[str, str] = {
    "mirage": "#82aaff",
    "ffmpeg": "#c792ea",
    "stage": "#56d4ff",
    "ui": "#7ee787",
    "launch": "#a6e3a1",
    "tas": "#56d4ff",
}


def classify_log_level(line: str, default: str = "INFO") -> str:
    low = line.lower()
    if any(tok in low for tok in ("[error]", "error:", "failed", "stalled", "hang:", "conversion failed", "cannot load")):
        return "ERROR"
    if any(tok in low for tok in ("[warning]", "[warn]", "warning:", "stuck on frame")):
        return "WARNING"
    if "[debug]" in low:
        return "DEBUG"
    if any(tok in low for tok in ("render complete", "done (", "resumed progress")):
        return "SUCCESS"
    if low.startswith("[stage]") or low.startswith("==="):
        return "STAGE"
    return default.upper()


def format_log_html(line: str, level: str = "INFO", source: str = "tas") -> str:
    """Format a log line as escaped, syntax-colored HTML for the PySide6 QPlainTextEdit log viewer."""
    lvl = classify_log_level(line, default=level)
    msg_color = _LOG_COLORS.get(lvl, _LOG_COLORS["INFO"])
    src_color = _SOURCE_COLORS.get(source.lower(), "#9eb0cc")
    ts = time.strftime("%H:%M:%S")
    escaped_msg = html.escape(line.rstrip())
    escaped_src = html.escape(source)
    weight = "600" if lvl in ("ERROR", "CRITICAL", "STAGE", "SUCCESS") else "400"
    return (
        f'<span style="color:#5c6a82;">{ts}</span> '
        f'<span style="color:{src_color};font-weight:600;">[{escaped_src}]</span> '
        f'<span style="color:{msg_color};font-weight:{weight};">{escaped_msg}</span>'
    )

MTAS_FIXED_HZ = 62.0
MTAS_FRAME_DT = 1.0 / MTAS_FIXED_HZ
MTAS_MOUSE_SLOTS = 16
MTAS_KEY_SLOTS = 100
MTAS_RAW_FRAME_SIZE = MTAS_MOUSE_SLOTS * 8 + MTAS_KEY_SLOTS * 66  # 128 + 6600 = 6728 bytes
MTAS_CMD_OFFSET = 4
MTAS_CMD_BYTES = 0xFF * 2  # 510 bytes (+ 2 bytes alignment pad)
MTAS_V1_COUNT_OFFSET = 0x204
MTAS_V1_FRAMES_OFFSET = 0x208
MTAS_V2_POS_OFFSET = 0x204
MTAS_V2_COUNT_OFFSET = 0x218
MTAS_V2_FRAMES_OFFSET = 0x21C


@dataclass
class DemoSummary:
    format: str
    command: str
    frames: int
    fixed_hz: float
    duration: float
    key_events: int
    mouse_events: int
    has_start_pos: bool = False
    start_pos: tuple[float, ...] = ()
    top_keys: list[tuple[str, int]] = field(default_factory=list)


def _decode_utf16z(raw: bytes) -> str:
    text = raw.decode("utf-16le", errors="replace")
    nul = text.find("\x00")
    return text[:nul] if nul >= 0 else text


def parse_mtas_demo(path: Path) -> tuple[DemoSummary, list[dict]]:
    """Parse an MTAS v1 or v2 .demo file and return (summary, json_inputs)."""
    data = path.read_bytes()
    if len(data) < MTAS_V1_FRAMES_OFFSET:
        raise ValueError(f"{path}: file too small ({len(data)} bytes)")

    version = struct.unpack_from("<I", data, 0)[0]
    if version not in (1, 2):
        raise ValueError(f"{path}: unsupported mtas demo version {version} (expected 1 or 2)")

    cmd = _decode_utf16z(data[MTAS_CMD_OFFSET : MTAS_CMD_OFFSET + MTAS_CMD_BYTES])
    if version == 1:
        frame_count = struct.unpack_from("<I", data, MTAS_V1_COUNT_OFFSET)[0]
        frames_off = MTAS_V1_FRAMES_OFFSET
        start_pos: tuple[float, ...] = ()
        has_pos = False
    else:
        if len(data) < MTAS_V2_FRAMES_OFFSET:
            raise ValueError(f"{path}: v2 header truncated")
        start_pos = struct.unpack_from("<5f", data, MTAS_V2_POS_OFFSET)
        has_pos = any(v != 0.0 for v in start_pos)
        frame_count = struct.unpack_from("<I", data, MTAS_V2_COUNT_OFFSET)[0]
        frames_off = MTAS_V2_FRAMES_OFFSET

    needed = frames_off + frame_count * MTAS_RAW_FRAME_SIZE
    if len(data) < needed:
        raise ValueError(f"{path}: truncated ({len(data)} < {needed} bytes for {frame_count} frames)")

    inputs: list[dict] = []
    key_counts: dict[str, int] = {}
    key_events = 0
    mouse_events = 0

    for fi in range(frame_count):
        base = frames_off + fi * MTAS_RAW_FRAME_SIZE
        # Keys (offset +128, 100 slots of 66 bytes)
        for ki in range(MTAS_KEY_SLOTS):
            koff = base + 128 + ki * 66
            vk = struct.unpack_from("<h", data, koff)[0]
            if vk == 0:
                break
            alias = _decode_utf16z(data[koff + 2 : koff + 66])
            key_name = alias or f"VK_{abs(vk):02X}"
            kind = "pressed" if vk > 0 else "released"
            inputs.append({"frame": fi, "key": key_name, "kind": kind, "value": 1.0, "vk": abs(vk)})
            key_events += 1
            if vk > 0:
                key_counts[key_name] = key_counts.get(key_name, 0) + 1

        # Mouse moves (offset +0, 16 slots of 8 bytes)
        for mi in range(MTAS_MOUSE_SLOTS):
            moff = base + mi * 8
            change, delta = struct.unpack_from("<2f", data, moff)
            if delta == 0.0:
                break
            axis_name = "MouseX" if delta > 0.0 else "MouseY"
            inputs.append({"frame": fi, "key": axis_name, "kind": "axis", "value": change, "dt": delta})
            mouse_events += 1

    top_keys = sorted(key_counts.items(), key=lambda kv: (-kv[1], kv[0]))[:8]
    summary = DemoSummary(
        format=f"mtas-v{version}",
        command=cmd,
        frames=frame_count,
        fixed_hz=MTAS_FIXED_HZ,
        duration=frame_count * MTAS_FRAME_DT,
        key_events=key_events,
        mouse_events=mouse_events,
        has_start_pos=has_pos,
        start_pos=start_pos,
        top_keys=top_keys,
    )
    return summary, inputs


def inspect_demo(path: Path) -> DemoSummary:
    if path.suffix.lower() == ".json":
        obj = json.loads(path.read_text(encoding="utf-8"))
        hz = float(obj.get("framerate", 60.0)) or 60.0
        frames = int(obj.get("frames", 0))
        inputs = obj.get("inputs", [])
        key_counts: dict[str, int] = {}
        key_events = 0
        mouse_events = 0
        for ev in inputs:
            if ev.get("kind") == "axis":
                mouse_events += 1
            else:
                key_events += 1
                if ev.get("kind", "pressed") == "pressed":
                    k = str(ev.get("key", ""))
                    key_counts[k] = key_counts.get(k, 0) + 1
        top_keys = sorted(key_counts.items(), key=lambda kv: (-kv[1], kv[0]))[:8]
        return DemoSummary(
            format=str(obj.get("format", "mirage-json")),
            command=str(obj.get("command", "")),
            frames=frames,
            fixed_hz=hz,
            duration=frames / hz,
            key_events=key_events,
            mouse_events=mouse_events,
            top_keys=top_keys,
        )
    summary, _ = parse_mtas_demo(path)
    return summary


def convert_mtas_to_json(src: Path, dst: Path) -> DemoSummary:
    summary, inputs = parse_mtas_demo(src)
    payload: dict = {
        "format": summary.format,
        "command": summary.command,
        "framerate": summary.fixed_hz,
        "frames": summary.frames,
        "mtasFixedRand": True,
        "inputs": inputs,
    }
    if summary.has_start_pos:
        payload["startPos"] = list(summary.start_pos)
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_text(json.dumps(payload, indent=2), encoding="utf-8")
    return summary


def parse_resolution(res: str) -> tuple[int, int]:
    m = re.fullmatch(r"\s*(\d+)\s*[xX]\s*(\d+)\s*", res)
    if not m:
        raise click.BadParameter(f"expected WxH (e.g. 1920x1080), got '{res}'")
    w, h = int(m.group(1)), int(m.group(2))
    if w < 16 or h < 16 or w > 15360 or h > 8640:
        raise click.BadParameter(f"resolution out of range: {w}x{h}")
    return w, h


_CODEC_FAMILIES: dict[str, dict[str, str]] = {
    "h264": {"nvidia": "h264_nvenc", "amd": "h264_amf", "intel": "h264_qsv", "cpu": "libx264"},
    "hevc": {"nvidia": "hevc_nvenc", "amd": "hevc_amf", "intel": "hevc_qsv", "cpu": "libx265"},
    "h265": {"nvidia": "hevc_nvenc", "amd": "hevc_amf", "intel": "hevc_qsv", "cpu": "libx265"},
    "av1": {"nvidia": "av1_nvenc", "amd": "av1_amf", "intel": "av1_qsv", "cpu": "libsvtav1"},
}


def probe_encoder(ffmpeg_bin: str, encoder: str, pix_fmt: str = "yuv420p") -> bool:
    """Return True if `ffmpeg_bin` can actually initialize `encoder` on this machine's hardware."""
    try:
        res = subprocess.run(
            [
                ffmpeg_bin,
                "-hide_banner",
                "-loglevel",
                "error",
                "-f",
                "lavfi",
                "-i",
                "color=c=black:s=256x256:d=0.04",
                "-frames:v",
                "1",
                "-c:v",
                encoder,
                "-pix_fmt",
                pix_fmt,
                "-f",
                "null",
                "-",
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            timeout=8,
        )
        return res.returncode == 0
    except Exception:
        return False


def list_working_gpu_encoders(ffmpeg_bin: str, family: str = "h264") -> list[tuple[str, str]]:
    """Probe and return [(vendor, encoder), ...] that actually work on this machine for `family`."""
    fam = _CODEC_FAMILIES.get(family.lower(), _CODEC_FAMILIES["h264"])
    try:
        out = subprocess.check_output(
            [ffmpeg_bin, "-hide_banner", "-encoders"],
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=5,
        )
    except Exception:
        return []
    working: list[tuple[str, str]] = []
    for vendor in ("nvidia", "amd", "intel"):
        enc = fam[vendor]
        if enc in out and probe_encoder(ffmpeg_bin, enc):
            working.append((vendor, enc))
    return working


def resolve_codec(ffmpeg_bin: str | None, codec: str = "auto", gpu: str = "auto") -> str:
    """Resolve `--codec` + `--gpu` into a working FFmpeg encoder (NVIDIA NVENC, AMD AMF, Intel QSV, or CPU).

    Supports:
      - Explicit FFmpeg encoder names (e.g. `h264_amf`, `hevc_nvenc`, `av1_amf`, `libx264`).
      - Codec family shorthands (`auto`, `h264`, `hevc`/`h265`, `av1`) combined with `--gpu`
        (`auto`, `nvidia`, `amd`, `intel`, `cpu`).
    """
    c = (codec or "auto").strip().lower()
    g = (gpu or "auto").strip().lower()

    if c not in ("auto", *_CODEC_FAMILIES):
        return codec  # explicit FFmpeg encoder name

    family = "h264" if c == "auto" else c
    fam = _CODEC_FAMILIES[family]

    if g == "cpu":
        return fam["cpu"]
    if g in ("nvidia", "amd", "intel"):
        enc = fam[g]
        if not ffmpeg_bin or probe_encoder(ffmpeg_bin, enc):
            return enc
        return fam["cpu"]

    # gpu == "auto": probe NVIDIA NVENC, AMD AMF, Intel QSV in order, else CPU
    if not ffmpeg_bin:
        return fam["cpu"]
    try:
        out = subprocess.check_output(
            [ffmpeg_bin, "-hide_banner", "-encoders"],
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=5,
        )
    except Exception:
        return fam["cpu"]
    for vendor in ("nvidia", "amd", "intel"):
        enc = fam[vendor]
        if enc in out and probe_encoder(ffmpeg_bin, enc):
            return enc
    return fam["cpu"]


def detect_best_codec(ffmpeg_bin: str) -> str:
    """Probe FFmpeg for a *working* GPU hardware H.264 encoder (NVIDIA NVENC / AMD AMF / Intel QSV), else libx264."""
    return resolve_codec(ffmpeg_bin, codec="auto", gpu="auto")


def parse_checkpoint_slot(spec: str) -> dict:
    """Parse 'SLOT:SAVE_KEY:LOAD_KEY' (e.g. '1:F5:F6') into a checkpoint binding dict."""
    parts = [p.strip() for p in spec.split(":")]
    if len(parts) != 3 or not parts[0].isdigit() or (not parts[1] and not parts[2]):
        raise click.BadParameter(f"expected SLOT:SAVE_KEY:LOAD_KEY (e.g. 1:F5:F6), got '{spec}'")
    return {"slot": int(parts[0]), "saveKey": parts[1], "loadKey": parts[2]}


def build_render_job(
    demo: Path,
    output: Path,
    width: int = 1920,
    height: int = 1080,
    fps: float = 62.0,
    fps_mode: str = "cfr",
    quality: str = "high",
    fov: float = 0.0,
    msaa: int = 0,
    hud: bool = True,
    shadows: bool | None = None,
    bloom: bool | None = None,
    motion_blur: bool | None = None,
    post_process: bool | None = None,
    fog: bool | None = None,
    decals: bool | None = None,
    particles: bool | None = None,
    gamma: float = 0.0,
    screen_percentage: int = 0,
    exec_commands: tuple[str, ...] = (),
    ffmpeg: str = "ffmpeg",
    codec: str = "libx264",
    crf: int = 19,
    preset: str = "fast",
    pix_fmt: str = "yuv420p",
    extra_args: tuple[str, ...] = (),
    headless: bool = True,
    deterministic: bool = True,
    quit_after: bool = True,
    start_frame: int = 0,
    end_frame: int = 0,
    checkpoints: list[dict] | None = None,
    checkpoint_passthrough: bool = False,
) -> dict:
    def tri(val: bool | None) -> int:
        return -1 if val is None else (1 if val else 0)

    return {
        "demo": str(demo.resolve()),
        "output": str(output.resolve()),
        "width": width,
        "height": height,
        "fps": fps,
        "fpsMode": fps_mode,
        "ffmpeg": ffmpeg,
        "codec": codec,
        "crf": crf,
        "preset": preset,
        "pixFmt": pix_fmt,
        "extraArgs": list(extra_args),
        "headless": headless,
        "deterministic": deterministic,
        "quit": quit_after,
        "startFrame": start_frame,
        "endFrame": end_frame,
        "checkpoints": checkpoints or [],
        "checkpointPassthrough": checkpoint_passthrough,
        "graphics": {
            "preset": quality,
            "fov": fov,
            "msaa": msaa,
            "hud": hud,
            "shadows": tri(shadows),
            "bloom": tri(bloom),
            "motionBlur": tri(motion_blur),
            "postProcess": tri(post_process),
            "fog": tri(fog),
            "decals": tri(decals),
            "particles": tri(particles),
            "gamma": gamma,
            "screenPercentage": screen_percentage,
            "exec": list(exec_commands),
        },
    }


@dataclass(frozen=True)
class StallStatus:
    level: str  # "ok", "warn", or "critical"
    stuck_seconds: float
    frame: int
    stage: str
    message: str
    newly_triggered: bool = False
    recovered: bool = False


class StallTracker:
    """Detects when rendering has been stuck on the same frame/stage for too long."""

    def __init__(self, warn_after: float = 10.0, critical_after: float = 30.0) -> None:
        self.warn_after = warn_after
        self.critical_after = critical_after
        self._last_frame: int | None = None
        self._last_stage: str = ""
        self._last_change: float = time.monotonic()
        self._active_level: str = "ok"

    def reset(self, now: float | None = None) -> None:
        self._last_frame = None
        self._last_stage = ""
        self._last_change = time.monotonic() if now is None else now
        self._active_level = "ok"

    def update(self, stage: str, frame: int, now: float | None = None) -> StallStatus:
        t = time.monotonic() if now is None else now
        if self._last_frame is None or frame != self._last_frame or stage != self._last_stage:
            was_stalled = self._active_level != "ok"
            self._last_frame = frame
            self._last_stage = stage
            self._last_change = t
            self._active_level = "ok"
            return StallStatus("ok", 0.0, frame, stage, "", recovered=was_stalled)

        stuck = max(0.0, t - self._last_change)
        if stuck >= self.critical_after:
            level = "critical"
            msg = f"STALLED on frame {frame} for {stuck:.1f}s (stage: {stage or 'starting'}) — check log or Cancel"
        elif stuck >= self.warn_after:
            level = "warn"
            msg = f"Stuck on frame {frame} for {stuck:.1f}s (stage: {stage or 'starting'})"
        else:
            level = "ok"
            msg = ""

        newly = (level != "ok" and level != self._active_level)
        self._active_level = level
        return StallStatus(level, stuck, frame, stage, msg, newly_triggered=newly)


class RenderProgressWindow:
    """PySide6 (with PyQt6 fallback) GUI progress window with live Mirage/FFmpeg log viewer.

    Keeps the UI responsive while Mirror's Edge renders invisibly in the background so users always see
    live frame progress, stage, render speed, ETA, live logs, and a Cancel button.
    """

    def __init__(self, title: str = "Mirage TAS — FFmpeg Renderer", enabled: bool = True) -> None:
        self.cancelled = False
        self._closing_programmatically = False
        self._app = None
        self._win = None
        self._header = None
        self._stage = None
        self._bar = None
        self._detail = None
        self._stall_banner = None
        self._stall_tracker = StallTracker()
        self._bar_state = "ok"
        self._log_box = None
        self._log_toggle = None
        self._log_visible = True
        self._started = time.monotonic()
        self._last_stage = ""
        self._log_offsets: dict[Path, int] = {}
        if not enabled:
            return

        qt_widgets = None
        qt_core = None
        try:
            from PySide6 import QtCore, QtWidgets
            qt_core, qt_widgets = QtCore, QtWidgets
        except Exception:
            try:
                from PyQt6 import QtCore, QtWidgets
                qt_core, qt_widgets = QtCore, QtWidgets
            except Exception:
                return

        try:
            app = qt_widgets.QApplication.instance() or qt_widgets.QApplication(sys.argv[:1])
            win = qt_widgets.QWidget()
            win.setWindowTitle(title)
            win.resize(680, 420)
            win.setStyleSheet(
                """
                QWidget { background: #14171f; color: #e8eef8; font-family: "Segoe UI", sans-serif; }
                QLabel#header { font-size: 15px; font-weight: 600; color: #ffffff; }
                QLabel#stage { font-size: 12px; color: #9eb0cc; }
                QLabel#detail { font-family: "Consolas", monospace; font-size: 11px; color: #cfd8e8; }
                QLabel#stall_warn {
                    background: #3d2f14; color: #ffd166; border: 1px solid #8a6a1f;
                    border-radius: 4px; padding: 6px 10px; font-weight: 600; font-size: 11px;
                }
                QLabel#stall_critical {
                    background: #4a1c24; color: #ff8593; border: 1px solid #a83244;
                    border-radius: 4px; padding: 6px 10px; font-weight: 600; font-size: 11px;
                }
                QProgressBar {
                    background: #232836; border: 1px solid #32394c; border-radius: 4px;
                    height: 20px; text-align: center; color: #ffffff; font-weight: 600;
                }
                QProgressBar::chunk { background: #38b6ff; border-radius: 3px; }
                QPlainTextEdit {
                    background: #0d1016; color: #c7d2e4; border: 1px solid #2b3244;
                    border-radius: 4px; font-family: "Consolas", monospace; font-size: 10px;
                }
                QPushButton {
                    background: #242a38; color: #e2e8f4; border: 1px solid #353d52;
                    border-radius: 4px; padding: 5px 12px;
                }
                QPushButton:hover { background: #2e3648; }
                QPushButton#cancel { background: #442228; color: #ff9ea6; border-color: #6b303a; }
                QPushButton#cancel:hover { background: #5c2b33; }
                """
            )

            layout = qt_widgets.QVBoxLayout(win)
            layout.setContentsMargins(16, 14, 16, 14)
            layout.setSpacing(8)

            self._header = qt_widgets.QLabel("Preparing TAS render...")
            self._header.setObjectName("header")
            layout.addWidget(self._header)

            self._stage = qt_widgets.QLabel("Stage: initializing")
            self._stage.setObjectName("stage")
            layout.addWidget(self._stage)

            self._bar = qt_widgets.QProgressBar()
            self._bar.setRange(0, 1000)
            self._bar.setValue(0)
            self._bar.setFormat("0.0%")
            layout.addWidget(self._bar)

            self._detail = qt_widgets.QLabel("0 / 0 frames (0.0%)  |  0.0 fps  |  Elapsed: 0.0s  |  ETA: --")
            self._detail.setObjectName("detail")
            layout.addWidget(self._detail)

            self._stall_banner = qt_widgets.QLabel("")
            self._stall_banner.setObjectName("stall_warn")
            self._stall_banner.setVisible(False)
            layout.addWidget(self._stall_banner)

            btn_row = qt_widgets.QHBoxLayout()
            self._log_toggle = qt_widgets.QPushButton("Hide Log")
            self._log_toggle.clicked.connect(self._toggle_log)
            clear_btn = qt_widgets.QPushButton("Clear Log")
            clear_btn.clicked.connect(self._clear_log)
            cancel_btn = qt_widgets.QPushButton("Cancel Render")
            cancel_btn.setObjectName("cancel")
            cancel_btn.clicked.connect(self._on_cancel)
            btn_row.addWidget(self._log_toggle)
            btn_row.addWidget(clear_btn)
            btn_row.addStretch(1)
            btn_row.addWidget(cancel_btn)
            layout.addLayout(btn_row)

            self._log_box = qt_widgets.QPlainTextEdit()
            self._log_box.setReadOnly(True)
            self._log_box.setMaximumBlockCount(1500)
            layout.addWidget(self._log_box, stretch=1)

            orig_close = win.closeEvent

            def _handle_close(event) -> None:
                if not self._closing_programmatically:
                    self._on_cancel()
                orig_close(event)

            win.closeEvent = _handle_close  # type: ignore[method-assign]
            win.show()
            app.processEvents()
            self._app = app
            self._win = win
        except Exception:
            self._app = None
            self._win = None

    def _toggle_log(self) -> None:
        if self._log_box is None or self._log_toggle is None:
            return
        self._log_visible = not self._log_visible
        self._log_box.setVisible(self._log_visible)
        self._log_toggle.setText("Hide Log" if self._log_visible else "Show Log")

    def _clear_log(self) -> None:
        if self._log_box is not None:
            self._log_box.clear()

    def _on_cancel(self) -> None:
        self.cancelled = True
        if self._stage is not None:
            self._stage.setText("Cancelling render...")
        self.log("Cancel requested by user.", level="WARNING", source="ui")

    def log(self, line: str, level: str = "INFO", source: str = "tas", emit_console: bool = False) -> None:
        if not line:
            return
        text = line.rstrip()
        lvl = classify_log_level(text, default=level)
        if emit_console:
            lg = _get_logger(source)
            if lg is not None:
                lg.log("INFO" if lvl == "STAGE" else lvl, text)
        if self._log_box is not None:
            self._log_box.appendHtml(format_log_html(text, level=lvl, source=source))
            sb = self._log_box.verticalScrollBar()
            if sb is not None:
                sb.setValue(sb.maximum())

    def tail_file(self, path: Path, prefix: str) -> None:
        if self._log_box is None or not path.is_file():
            return
        try:
            size = path.stat().st_size
            pos = self._log_offsets.get(path, 0)
            if size < pos:
                pos = 0
            if size == pos:
                return
            with path.open("rb") as f:
                f.seek(pos)
                chunk = f.read(65536)
                self._log_offsets[path] = f.tell()
            text = chunk.decode("utf-8", errors="replace")
            for ln in text.splitlines():
                if ln.strip():
                    self.log(ln, source=prefix, emit_console=False)
        except OSError:
            pass

    def reset_log_tails(self, mirage_dir: Path) -> None:
        self._log_offsets.clear()
        for p in (mirage_dir / "logs" / "mirage.log", mirage_dir / "mirage.log", mirage_dir / "tas-render-ffmpeg.log"):
            if p.is_file():
                try:
                    self._log_offsets[p] = p.stat().st_size
                except OSError:
                    self._log_offsets[p] = 0

    def set_job(self, header: str) -> None:
        self._started = time.monotonic()
        self._last_stage = ""
        self._stall_tracker.reset()
        self._apply_stall_ui(StallStatus("ok", 0.0, 0, "", ""))
        if self._header is not None:
            self._header.setText(header)
        if self._bar is not None:
            self._bar.setValue(0)
            self._bar.setFormat("0.0%")
        self.log(f"=== {header} ===", level="STAGE", source="tas", emit_console=True)
        self.pump()

    def _apply_stall_ui(self, status: StallStatus) -> None:
        if self._stall_banner is not None:
            if status.level == "ok":
                if self._stall_banner.isVisible():
                    self._stall_banner.setVisible(False)
            else:
                want_name = "stall_critical" if status.level == "critical" else "stall_warn"
                if self._stall_banner.objectName() != want_name:
                    self._stall_banner.setObjectName(want_name)
                    self._stall_banner.style().unpolish(self._stall_banner)
                    self._stall_banner.style().polish(self._stall_banner)
                self._stall_banner.setText(f"⚠  {status.message}")
                if not self._stall_banner.isVisible():
                    self._stall_banner.setVisible(True)
        if self._bar is not None and status.level != self._bar_state:
            self._bar_state = status.level
            if status.level == "critical":
                self._bar.setStyleSheet("QProgressBar::chunk { background: #e0485a; border-radius: 3px; }")
            elif status.level == "warn":
                self._bar.setStyleSheet("QProgressBar::chunk { background: #e6a825; border-radius: 3px; }")
            else:
                self._bar.setStyleSheet("")

    def update(self, stage: str, frame: int, total_frames: int, captured: int, output_name: str = "") -> None:
        if self._win is None:
            return
        total = max(1, total_frames)
        pct = min(100.0, (frame / total) * 100.0)
        elapsed = max(0.001, time.monotonic() - self._started)
        fps_rate = captured / elapsed if captured > 0 else 0.0
        eta = ((total - frame) / fps_rate) if fps_rate > 0.05 and frame < total else 0.0
        eta_str = f"{eta:.0f}s" if eta > 0 else "--"
        if stage and stage != self._last_stage:
            self._last_stage = stage
            self.log(f"[stage] {stage}", level="STAGE", source="stage")
        stall = self._stall_tracker.update(stage, frame)
        if stall.newly_triggered:
            lvl = "ERROR" if stall.level == "critical" else "WARNING"
            self.log(stall.message, level=lvl, source="tas", emit_console=True)
        elif stall.recovered:
            self.log(f"Resumed progress (frame {frame}, stage: {stage or 'starting'})", level="SUCCESS", source="tas", emit_console=True)
        self._apply_stall_ui(stall)
        if self._stage is not None:
            self._stage.setText(f"Stage: {stage or 'starting'}   |   Output: {output_name}")
        if self._bar is not None:
            self._bar.setValue(int(pct * 10.0))
            self._bar.setFormat(f"{pct:.1f}%")
        if self._detail is not None:
            self._detail.setText(
                f"{frame}/{total} frames ({pct:5.1f}%)  |  {fps_rate:4.1f} fps  |  Elapsed: {elapsed:.1f}s  |  ETA: {eta_str}"
            )
        self.pump()

    def pump(self) -> None:
        if self._app is not None:
            try:
                self._app.processEvents()
            except Exception:
                self._app = None

    def close(self) -> None:
        self._closing_programmatically = True
        if self._win is not None:
            try:
                self._win.close()
            except Exception:
                pass
            self._win = None
        self._app = None


def _kill_process_tree(proc: subprocess.Popen) -> None:
    """Terminate Mirror's Edge AND any child processes (e.g. ffmpeg.exe) cleanly so nothing lingers."""
    if proc.poll() is None:
        if sys.platform == "win32":
            try:
                subprocess.run(
                    ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    timeout=10,
                )
            except Exception:
                pass
        if proc.poll() is None:
            try:
                proc.terminate()
                proc.wait(timeout=3)
            except Exception:
                try:
                    proc.kill()
                    proc.wait(timeout=3)
                except Exception:
                    pass


def _cleanup_cancelled_render(
    proc: subprocess.Popen | None,
    job_path: Path,
    result_path: Path,
    output_path: Path | None,
) -> None:
    """Ensure cancelling never leaves orphan game/ffmpeg processes, stale job files, or corrupt partial videos."""
    if proc is not None:
        _kill_process_tree(proc)
    for stale in (job_path, result_path, Path(str(result_path) + ".tmp")):
        try:
            stale.unlink(missing_ok=True)
        except OSError:
            pass
    if output_path is not None and output_path.is_file():
        # Retry briefly in case Windows takes a moment to release ffmpeg's file handle after process exit.
        for _ in range(10):
            try:
                output_path.unlink(missing_ok=True)
                break
            except OSError:
                time.sleep(0.1)


def run_render_job(
    job: dict,
    total_frames: int,
    game_dir: Path,
    console: Console | None = None,
    progress_window: RenderProgressWindow | None = None,
) -> dict:
    """Write tas-render.json, launch MirrorsEdge.exe, wait for completion, and return tas-render-result.json."""
    mirage_dir = game_dir / "mirage"
    mirage_dir.mkdir(exist_ok=True)
    job_path = mirage_dir / "tas-render.json"
    result_path = mirage_dir / "tas-render-result.json"
    if result_path.exists():
        result_path.unlink()
    job_path.write_text(json.dumps(job, indent=2), encoding="utf-8")

    if progress_window is not None:
        progress_window.reset_log_tails(mirage_dir)

    exe = game_dir / "MirrorsEdge.exe"
    cmd = [str(exe)]
    popen_kwargs: dict = {"cwd": str(game_dir)}
    if job.get("headless", True):
        # Force UE3 to start windowed and skip intro movies so PlayerController is ready in ~2-3 s.
        cmd += ["-windowed", "-nosplash", "-nomoviestartup", "-ResX=640", "-ResY=360"]
        if sys.platform == "win32":
            si = subprocess.STARTUPINFO()
            si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
            si.wShowWindow = 7  # SW_SHOWMINNOACTIVE: never steals focus or flashes over the progress window
            popen_kwargs["startupinfo"] = si
    if job.get("deterministic", True):
        # Single-threaded UE3 rendering eliminates Game<->Render thread fence races during TAS playback/capture.
        cmd.append("-onethread")

    if progress_window is not None:
        progress_window.log(" ".join(cmd), level="INFO", source="launch")
    else:
        lg = _get_logger("launch")
        if lg is not None:
            lg.info(" ".join(cmd))
    proc = subprocess.Popen(cmd, **popen_kwargs)
    out_path = Path(job["output"]) if job.get("output") else None
    out_name = out_path.name if out_path else ""

    def _poll_logs() -> None:
        if progress_window is not None:
            mirage_log = mirage_dir / "logs" / "mirage.log"
            if not mirage_log.is_file():
                mirage_log = mirage_dir / "mirage.log"
            progress_window.tail_file(mirage_log, "mirage")
            progress_window.tail_file(mirage_dir / "tas-render-ffmpeg.log", "ffmpeg")

    def _cancel(reason: str = "Cancelled by user") -> dict:
        if progress_window is not None:
            progress_window.log("Cleaning up Mirror's Edge, FFmpeg, and partial output...", level="WARNING", source="ui", emit_console=True)
            progress_window.pump()
        _cleanup_cancelled_render(proc, job_path, result_path, out_path)
        return {"finished": True, "ok": False, "cancelled": True, "stage": "cancelled", "error": reason}

    last_result: dict = {}
    cli_stall = StallTracker()
    try:
        if console is not None:
            with Progress(
                TextColumn("[progress.description]{task.description}"),
                BarColumn(),
                TextColumn("{task.completed}/{task.total} frames"),
                TimeElapsedColumn(),
                console=console,
            ) as progress:
                task = progress.add_task("Starting game...", total=max(1, total_frames))
                while True:
                    _poll_logs()
                    if progress_window is not None:
                        progress_window.pump()
                        if progress_window.cancelled:
                            return _cancel()
                    if result_path.exists():
                        try:
                            last_result = json.loads(result_path.read_text(encoding="utf-8"))
                        except (OSError, json.JSONDecodeError):
                            pass
                    if last_result:
                        stage = last_result.get("stage", "")
                        frame = int(last_result.get("frame", 0))
                        captured = int(last_result.get("captured", 0))
                        st = cli_stall.update(stage, frame)
                        if st.level == "critical":
                            desc = f"[bold red]TAS render ({stage}) — STALLED on frame {frame} ({st.stuck_seconds:.0f}s)[/]"
                        elif st.level == "warn":
                            desc = f"[yellow]TAS render ({stage}) — stuck on frame {frame} ({st.stuck_seconds:.0f}s)[/]"
                        else:
                            desc = f"TAS render ({stage})"
                        progress.update(task, description=desc, completed=min(frame, total_frames))
                        if progress_window is not None:
                            progress_window.update(stage, frame, total_frames, captured, out_name)
                        if last_result.get("finished"):
                            break
                    elif progress_window is not None:
                        progress_window.update("starting Mirror's Edge (hidden)", 0, total_frames, 0, out_name)
                    if proc.poll() is not None:
                        break
                    time.sleep(0.1)
        else:
            while True:
                _poll_logs()
                if progress_window is not None:
                    progress_window.pump()
                    if progress_window.cancelled:
                        return _cancel()
                if result_path.exists():
                    try:
                        last_result = json.loads(result_path.read_text(encoding="utf-8"))
                    except (OSError, json.JSONDecodeError):
                        pass
                if last_result:
                    if progress_window is not None:
                        progress_window.update(
                            last_result.get("stage", ""),
                            int(last_result.get("frame", 0)),
                            total_frames,
                            int(last_result.get("captured", 0)),
                            out_name,
                        )
                    if last_result.get("finished"):
                        break
                if proc.poll() is not None:
                    break
                time.sleep(0.1)
    except KeyboardInterrupt:
        if progress_window is not None:
            progress_window.cancelled = True
        return _cancel("Cancelled by user (Ctrl+C)")

    _poll_logs()
    try:
        proc.wait(timeout=15)
    except subprocess.TimeoutExpired:
        _kill_process_tree(proc)

    # Always clean up any unconsumed job file so the next normal game launch never enters headless render mode.
    try:
        job_path.unlink(missing_ok=True)
    except OSError:
        pass

    if not last_result:
        last_result = {
            "finished": True,
            "ok": False,
            "stage": "process-exit",
            "error": f"MirrorsEdge.exe exited with code {proc.returncode} without writing tas-render-result.json",
        }
    return last_result


def register(cli: click.Group, console: Console, find_game_dir) -> None:
    @cli.group("tas")
    def tas_group() -> None:
        """Inspect, convert, and headlessly render TAS demos (.demo / .json) via FFmpeg."""

    @tas_group.command("info")
    @click.argument("demo", type=click.Path(exists=True, dir_okay=False, path_type=Path))
    def info_cmd(demo: Path) -> None:
        """Show metadata, frame count, and input summary for an MTAS .demo or Mirage .json replay."""
        s = inspect_demo(demo)
        table = Table(title=demo.name, show_header=False)
        table.add_column("Field", style="bold cyan")
        table.add_column("Value")
        table.add_row("Format", s.format)
        table.add_row("Frames", f"{s.frames} ({s.duration:.2f} s @ {s.fixed_hz:g} Hz)")
        table.add_row("Command", s.command or "(none — starts from current state)")
        table.add_row("Inputs", f"{s.key_events} key events, {s.mouse_events} mouse moves")
        if s.has_start_pos:
            x, y, z, p, yaw = s.start_pos
            table.add_row("Start pos", f"({x:.2f}, {y:.2f}, {z:.2f}) pitch={p:.2f} yaw={yaw:.2f}")
        if s.top_keys:
            table.add_row("Top keys", ", ".join(f"{k}×{n}" for k, n in s.top_keys))
        console.print(table)

    @tas_group.command("convert")
    @click.argument("src", type=click.Path(exists=True, dir_okay=False, path_type=Path))
    @click.argument("dst", type=click.Path(dir_okay=False, path_type=Path))
    def convert_cmd(src: Path, dst: Path) -> None:
        """Convert an MTAS .demo file into Mirage's human-readable JSON replay format."""
        s = convert_mtas_to_json(src, dst)
        console.print(f"Converted [bold]{src.name}[/] ({s.format}, {s.frames} frames) -> [green]{dst}[/]")

    @tas_group.command("encoders")
    @click.option("--ffmpeg", default=lambda: os.environ.get("FFMPEG_PATH") or os.environ.get("MIRAGE_FFMPEG_PATH") or "ffmpeg",
                  show_default="ffmpeg (or $FFMPEG_PATH)", help="Path to ffmpeg executable.")
    def encoders_cmd(ffmpeg: str) -> None:
        """Probe which GPU hardware encoders (NVIDIA NVENC, AMD AMF, Intel QSV) work on this PC."""
        ffmpeg_bin = shutil.which(ffmpeg) if not Path(ffmpeg).is_file() else str(Path(ffmpeg).resolve())
        if not ffmpeg_bin:
            console.print(f"[bold red]ffmpeg not found:[/] '{ffmpeg}'")
            sys.exit(1)
        table = Table(title="FFmpeg Hardware Encoders")
        table.add_column("Family", style="bold cyan")
        table.add_column("NVIDIA (NVENC)")
        table.add_column("AMD (AMF)")
        table.add_column("Intel (QSV)")
        table.add_column("Auto Pick", style="bold green")
        for fam in ("h264", "hevc", "av1"):
            row = [fam.upper()]
            for vendor in ("nvidia", "amd", "intel"):
                enc = _CODEC_FAMILIES[fam][vendor]
                ok = probe_encoder(ffmpeg_bin, enc)
                row.append(f"[green]{enc}[/]" if ok else f"[dim]{enc} (n/a)[/]")
            row.append(resolve_codec(ffmpeg_bin, codec=fam, gpu="auto"))
            table.add_row(*row)
        console.print(table)

    @tas_group.command("render")
    @click.argument("demo", type=click.Path(exists=True, dir_okay=False, path_type=Path))
    @click.option("-o", "--output", type=click.Path(dir_okay=False, path_type=Path), required=True,
                  help="Output video file path (e.g. out.mp4, out.mkv).")
    @click.option("--res", default="1920x1080", show_default=True, help="Render resolution as WxH (e.g. 3840x2160).")
    @click.option("--fps", type=float, default=62.0, show_default=True, help="Output video frame rate (capped at 62 fps).")
    @click.option("--fps-mode", type=click.Choice(["cfr", "blend", "interpolate", "native"]), default="cfr",
                  show_default=True, help="How to map demo Hz to output FPS (cfr/blend/interpolate keep exact demo physics).")
    @click.option("--quality", type=click.Choice(["keep", "low", "medium", "high", "ultra"]), default="high",
                  show_default=True, help="UE3 graphics quality preset.")
    @click.option("--fov", type=float, default=0.0, help="Override camera FOV in degrees (0 = keep).")
    @click.option("--msaa", type=click.Choice(["0", "2", "4", "8"]), default="0", show_default=True,
                  help="D3D9 MSAA sample count.")
    @click.option("--hud/--no-hud", default=True, show_default=True, help="Show or hide the in-game HUD.")
    @click.option("--shadows/--no-shadows", default=None, help="Override dynamic shadows.")
    @click.option("--bloom/--no-bloom", default=None, help="Override bloom.")
    @click.option("--motion-blur/--no-motion-blur", default=None, help="Override motion blur.")
    @click.option("--post-process/--no-post-process", default=None, help="Override post-processing.")
    @click.option("--fog/--no-fog", default=None, help="Override fog.")
    @click.option("--decals/--no-decals", default=None, help="Override decals.")
    @click.option("--particles/--no-particles", default=None, help="Override particles.")
    @click.option("--gamma", type=float, default=0.0, help="Override display gamma (0 = keep).")
    @click.option("--screen-percentage", type=int, default=0, help="UE3 ScreenPercentage (25-200, 0 = keep).")
    @click.option("--exec", "exec_commands", multiple=True, help="Extra UE3 console command(s) to run before capture.")
    @click.option("--ffmpeg", default=lambda: os.environ.get("FFMPEG_PATH") or os.environ.get("MIRAGE_FFMPEG_PATH") or "ffmpeg",
                  show_default="ffmpeg (or $FFMPEG_PATH)", help="Path to ffmpeg executable.")
    @click.option("--codec", default="auto", show_default=True,
                  help="Video codec: auto, h264, hevc, av1, or an explicit FFmpeg encoder (h264_amf, h264_nvenc, hevc_amf, hevc_nvenc, av1_amf, av1_nvenc, libx264).")
    @click.option("--gpu", type=click.Choice(["auto", "amd", "nvidia", "intel", "cpu"], case_sensitive=False),
                  default="auto", show_default=True,
                  help="Hardware encoder backend (auto probes NVIDIA NVENC, AMD AMF, Intel QSV, else CPU).")
    @click.option("--crf", type=int, default=19, show_default=True,
                  help="FFmpeg quality level: CRF (x264/x265), CQ (NVENC), or qvbr_quality_level (AMF, 18-20 recommended).")
    @click.option("--preset", default="fast", show_default=True, help="FFmpeg encoder preset.")
    @click.option("--pix-fmt", default="yuv420p", show_default=True, help="FFmpeg output pixel format.")
    @click.option("--ffmpeg-arg", "extra_args", multiple=True, help="Extra raw argument(s) passed to ffmpeg.")
    @click.option("--headless/--windowed", default=True, show_default=True,
                  help="Render offscreen without showing the game window or Mirage menu.")
    @click.option("--deterministic/--no-deterministic", default=True, show_default=True,
                  help="Force -onethread, synchronous sublevel streaming, and deterministic PhysX to prevent desyncs.")
    @click.option("--quit/--no-quit", "quit_after", default=True, show_default=True,
                  help="Close the game automatically when rendering completes.")
    @click.option("--start-frame", type=int, default=0, show_default=True, help="First demo frame to record.")
    @click.option("--end-frame", type=int, default=0, show_default=True, help="Last demo frame to record (0 = end).")
    @click.option("--checkpoint-save-key", default="",
                  help="Recorded key that saves checkpoint slot 0 (e.g. F5) during playback.")
    @click.option("--checkpoint-load-key", default="",
                  help="Recorded key that teleports to checkpoint slot 0 (e.g. F6) during playback.")
    @click.option("--checkpoint-slot", "checkpoint_slots", multiple=True,
                  help="Extra checkpoint slot binding as SLOT:SAVE_KEY:LOAD_KEY (repeatable, e.g. 1:F7:F8).")
    @click.option("--checkpoint-passthrough", is_flag=True,
                  help="Also forward matched checkpoint keys to UE3 instead of consuming them.")
    @click.option("--game-dir", type=click.Path(exists=True, file_okay=False, path_type=Path), default=None,
                  help="Mirror's Edge Binaries directory (auto-detected if omitted).")
    @click.option("--dry-run", is_flag=True, help="Print the generated tas-render.json without launching the game.")
    def render_cmd(
        demo: Path,
        output: Path,
        res: str,
        fps: float,
        fps_mode: str,
        quality: str,
        fov: float,
        msaa: str,
        hud: bool,
        shadows: bool | None,
        bloom: bool | None,
        motion_blur: bool | None,
        post_process: bool | None,
        fog: bool | None,
        decals: bool | None,
        particles: bool | None,
        gamma: float,
        screen_percentage: int,
        exec_commands: tuple[str, ...],
        ffmpeg: str,
        codec: str,
        gpu: str,
        crf: int,
        preset: str,
        pix_fmt: str,
        extra_args: tuple[str, ...],
        headless: bool,
        deterministic: bool,
        quit_after: bool,
        start_frame: int,
        end_frame: int,
        checkpoint_save_key: str,
        checkpoint_load_key: str,
        checkpoint_slots: tuple[str, ...],
        checkpoint_passthrough: bool,
        game_dir: Path | None,
        dry_run: bool,
    ) -> None:
        """Render a TAS demo (.demo or .json) headlessly into a video using FFmpeg."""
        w, h = parse_resolution(res)
        summary = inspect_demo(demo)

        checkpoints: list[dict] = []
        if checkpoint_save_key or checkpoint_load_key:
            checkpoints.append({"slot": 0, "saveKey": checkpoint_save_key, "loadKey": checkpoint_load_key})
        for spec in checkpoint_slots:
            checkpoints.append(parse_checkpoint_slot(spec))

        ffmpeg_bin = shutil.which(ffmpeg) if not Path(ffmpeg).is_file() else str(Path(ffmpeg).resolve())
        if not ffmpeg_bin and not dry_run:
            console.print(f"[bold red]ffmpeg not found:[/] '{ffmpeg}' (install ffmpeg or pass --ffmpeg <path>)")
            sys.exit(1)
        resolved_codec = resolve_codec(ffmpeg_bin, codec=codec, gpu=gpu)
        console.print(f"Encoder: [cyan]{resolved_codec}[/] (codec={codec}, gpu={gpu})")

        job = build_render_job(
            demo=demo,
            output=output,
            width=w,
            height=h,
            fps=fps,
            fps_mode=fps_mode,
            quality=quality,
            fov=fov,
            msaa=int(msaa),
            hud=hud,
            shadows=shadows,
            bloom=bloom,
            motion_blur=motion_blur,
            post_process=post_process,
            fog=fog,
            decals=decals,
            particles=particles,
            gamma=gamma,
            screen_percentage=screen_percentage,
            exec_commands=exec_commands,
            ffmpeg=ffmpeg_bin or ffmpeg,
            codec=resolved_codec,
            crf=crf,
            preset=preset,
            pix_fmt=pix_fmt,
            extra_args=extra_args,
            headless=headless,
            deterministic=deterministic,
            quit_after=quit_after,
            start_frame=start_frame,
            end_frame=end_frame,
            checkpoints=checkpoints,
            checkpoint_passthrough=checkpoint_passthrough,
        )

        if dry_run:
            console.print_json(json.dumps(job, indent=2))
            return

        gdir = game_dir or find_game_dir()
        if not gdir:
            console.print("[bold red]Mirror's Edge install not found.[/] Pass --game-dir <Binaries>.")
            sys.exit(1)

        console.print(
            f"Rendering [bold]{demo.name}[/] ({summary.frames} frames, {summary.format}) "
            f"-> [green]{output}[/] at {w}x{h} @ {fps:g} fps ({quality}, {resolved_codec})"
        )
        total_frames = end_frame if end_frame > 0 else summary.frames
        win = RenderProgressWindow(f"Mirage TAS Renderer — {w}x{h}", enabled=headless)
        win.set_job(f"{demo.name}  ({w}x{h} @ {fps:g} fps)")
        try:
            last_result = run_render_job(job, total_frames, gdir, console=console, progress_window=win)
        finally:
            win.close()

        if last_result.get("ok"):
            sync_hash = last_result.get("syncHash", "")
            sync_note = f", sync={sync_hash}" if sync_hash else ""
            console.print(
                f"[bold green]Render complete:[/] {last_result.get('captured', 0)} frames -> "
                f"{output} ({last_result.get('seconds', 0.0):.1f} s{sync_note})"
            )
            return

        if last_result.get("cancelled"):
            console.print(f"[yellow]Render cancelled:[/] {last_result.get('error', 'Cancelled by user')}")
            sys.exit(130)

        err = last_result.get("error") or "TAS render failed"
        console.print(f"[bold red]Render failed[/] ({last_result.get('stage', 'unknown')}): {err}")
        sys.exit(1)

    @tas_group.command("test-all")
    @click.option("--demos-dir", type=click.Path(exists=True, file_okay=False, path_type=Path),
                  default=Path("tas-demos"), show_default=True, help="Folder containing .demo files to test & record.")
    @click.option("-o", "--out-dir", type=click.Path(file_okay=False, path_type=Path),
                  default=Path("build/tas-renders-4k"), show_default=True, help="Output directory for 4K recordings.")
    @click.option("--res", default="3840x2160", show_default=True, help="Output resolution (default: 4K 3840x2160).")
    @click.option("--fps", type=float, default=62.0, show_default=True, help="Output video FPS (locked to 62 fps).")
    @click.option("--quality", type=click.Choice(["keep", "low", "medium", "high", "ultra"]), default="ultra",
                  show_default=True, help="UE3 graphics quality preset.")
    @click.option("--ffmpeg", default=lambda: os.environ.get("FFMPEG_PATH") or os.environ.get("MIRAGE_FFMPEG_PATH") or "ffmpeg",
                  show_default="ffmpeg (or $FFMPEG_PATH)", help="Path to ffmpeg executable.")
    @click.option("--codec", default="auto", show_default=True,
                  help="Video codec: auto, h264, hevc, av1, or an explicit FFmpeg encoder (h264_amf, h264_nvenc, hevc_amf, hevc_nvenc, av1_amf, av1_nvenc, libx264).")
    @click.option("--gpu", type=click.Choice(["auto", "amd", "nvidia", "intel", "cpu"], case_sensitive=False),
                  default="auto", show_default=True,
                  help="Hardware encoder backend (auto probes NVIDIA NVENC, AMD AMF, Intel QSV, else CPU).")
    @click.option("--crf", type=int, default=19, show_default=True,
                  help="FFmpeg quality level: CRF (x264/x265), CQ (NVENC), or qvbr_quality_level (AMF, 18-20 recommended).")
    @click.option("--preset", default="fast", show_default=True, help="FFmpeg encoder preset.")
    @click.option("--game-dir", type=click.Path(exists=True, file_okay=False, path_type=Path), default=None,
                  help="Mirror's Edge Binaries directory (auto-detected if omitted).")
    @click.option("--dry-run", is_flag=True, help="Validate every demo and print 4K job plans without launching the game.")
    def test_all_cmd(
        demos_dir: Path,
        out_dir: Path,
        res: str,
        fps: float,
        quality: str,
        ffmpeg: str,
        codec: str,
        gpu: str,
        crf: int,
        preset: str,
        game_dir: Path | None,
        dry_run: bool,
    ) -> None:
        """Test, run, and record every .demo file in tas-demos/ in 4K (3840x2160)."""
        w, h = parse_resolution(res)
        demos = sorted(demos_dir.glob("*.demo"))
        if not demos:
            console.print(f"[bold red]No .demo files found in {demos_dir}[/]")
            sys.exit(1)

        ffmpeg_bin = shutil.which(ffmpeg) if not Path(ffmpeg).is_file() else str(Path(ffmpeg).resolve())
        if not ffmpeg_bin and not dry_run:
            console.print(f"[bold red]ffmpeg not found:[/] '{ffmpeg}' (install ffmpeg or pass --ffmpeg <path>)")
            sys.exit(1)
        resolved_codec = resolve_codec(ffmpeg_bin, codec=codec, gpu=gpu)
        console.print(f"Encoder: [cyan]{resolved_codec}[/] (codec={codec}, gpu={gpu})")

        gdir = None if dry_run else (game_dir or find_game_dir())
        if not dry_run and not gdir:
            console.print("[bold red]Mirror's Edge install not found.[/] Pass --game-dir <Binaries>.")
            sys.exit(1)

        out_dir.mkdir(parents=True, exist_ok=True)
        records: list[dict] = []
        failures = 0
        win = RenderProgressWindow(f"Mirage TAS 4K Batch Renderer ({w}x{h})", enabled=not dry_run)
        try:
            for idx, demo in enumerate(demos, start=1):
                if win.cancelled:
                    break
                summary = inspect_demo(demo)
                out_video = out_dir / f"{demo.stem}.mp4"
                job = build_render_job(
                    demo=demo,
                    output=out_video,
                    width=w,
                    height=h,
                    fps=fps,
                    quality=quality,
                    ffmpeg=ffmpeg_bin or ffmpeg,
                    codec=resolved_codec,
                    crf=crf,
                    preset=preset,
                    headless=True,
                    quit_after=True,
                )
                console.print(
                    f"[{idx}/{len(demos)}] [bold]{demo.name}[/] ({summary.frames} frames, {summary.format}) "
                    f"-> [cyan]{out_video}[/] ({w}x{h} @ {fps:g}fps)"
                )
                if dry_run:
                    records.append({
                        "demo": demo.name,
                        "frames": summary.frames,
                        "format": summary.format,
                        "width": w,
                        "height": h,
                        "output": str(out_video),
                        "ok": True,
                        "dry_run": True,
                    })
                    continue

                assert gdir is not None
                win.set_job(f"Demo {idx}/{len(demos)}: {demo.name}  ({w}x{h} @ {fps:g} fps)")
                res_obj = run_render_job(job, summary.frames, gdir, console=console, progress_window=win)
                if res_obj.get("cancelled"):
                    console.print(f"[yellow]Batch render cancelled during {demo.name}.[/]")
                    break
                file_bytes = out_video.stat().st_size if out_video.is_file() else 0
                ok = bool(res_obj.get("ok")) and int(res_obj.get("captured", 0)) > 0 and file_bytes > 0
                if not ok:
                    failures += 1
                records.append({
                    "demo": demo.name,
                    "frames": summary.frames,
                    "format": summary.format,
                    "captured": int(res_obj.get("captured", 0)),
                    "width": int(res_obj.get("width", w)),
                    "height": int(res_obj.get("height", h)),
                    "seconds": float(res_obj.get("seconds", 0.0)),
                    "bytes": file_bytes,
                    "sync_hash": res_obj.get("syncHash", ""),
                    "output": str(out_video),
                    "ok": ok,
                    "error": res_obj.get("error", ""),
                })
        finally:
            win.close()

        report_path = out_dir / "report.json"
        report_path.write_text(json.dumps(records, indent=2), encoding="utf-8")

        table = Table(title=f"TAS 4K Batch Render Summary ({w}x{h})")
        table.add_column("Demo", style="bold")
        table.add_column("Frames", justify="right")
        table.add_column("Captured", justify="right")
        table.add_column("Size", justify="right")
        table.add_column("Time", justify="right")
        table.add_column("Status")
        for r in records:
            size_str = f"{r.get('bytes', 0) / (1024 * 1024):.1f} MB" if not dry_run else "-"
            time_str = f"{r.get('seconds', 0.0):.1f} s" if not dry_run else "-"
            cap_str = str(r.get("captured", "-")) if not dry_run else "dry-run"
            status = "[green]PASS[/]" if r["ok"] else f"[red]FAIL[/] ({r.get('error', 'unknown')})"
            table.add_row(r["demo"], str(r["frames"]), cap_str, size_str, time_str, status)
        console.print(table)
        console.print(f"Report written to [cyan]{report_path}[/]")

        if failures:
            sys.exit(1)
