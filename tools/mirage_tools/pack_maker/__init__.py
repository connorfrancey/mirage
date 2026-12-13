"""Desktop tool that turns a folder of edited textures into a Mirage resource pack."""

from __future__ import annotations

from pathlib import Path


def run(tool: Path, cooked: Path | None, upscaler: Path | None = None, models: Path | None = None) -> int:
    """Open the window, importing Qt only when it is requested."""
    from .window import run as run_window

    return run_window(tool, cooked, upscaler, models)
