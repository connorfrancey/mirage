"""Compatibility imports for the asset browser's former module."""

from .asset_browser import load_catalog, run
from .asset_browser.window import AssetBrowser

__all__ = ["AssetBrowser", "load_catalog", "run"]
