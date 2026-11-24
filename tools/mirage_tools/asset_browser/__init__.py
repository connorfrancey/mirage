"""The desktop asset browser and its catalog builder."""

from pathlib import Path

from .catalog import load_catalog

__all__ = ["load_catalog", "run"]


def run(db_path: Path, tool: Path, cooked: Path, previews: Path, query: str | None = None) -> int:
    """Open the browser, importing Qt only when a window is requested."""
    from .window import run as run_window

    return run_window(db_path, tool, cooked, previews, query)
