"""Shared Qt theme for Mirage's desktop tools (qt-themes): a View > Theme menu that remembers the choice."""

from __future__ import annotations

import qt_themes
from PyQt6.QtCore import QSettings
from PyQt6.QtGui import QActionGroup
from PyQt6.QtWidgets import QMainWindow

DEFAULT_THEME = "catppuccin_macchiato"
_settings = QSettings("mirage", "ui")


def current_theme() -> str:
    name = str(_settings.value("theme", DEFAULT_THEME))
    return name if name in qt_themes.get_themes() else DEFAULT_THEME


def apply_theme(name: str | None = None) -> None:
    """Set the saved (or given) theme on the running QApplication."""
    name = name or current_theme()
    qt_themes.set_theme(name)
    _settings.setValue("theme", name)


def add_theme_menu(window: QMainWindow) -> None:
    """Add a View menu with Theme (one checkable entry per qt-themes theme) to the window's menu bar."""
    view = window.menuBar().addMenu("&View")
    menu = view.addMenu("&Theme")
    group = QActionGroup(menu)
    for name in qt_themes.get_themes():
        action = menu.addAction(name.replace("_", " ").title())
        action.setCheckable(True)
        action.setChecked(name == current_theme())
        action.triggered.connect(lambda _checked, n=name: apply_theme(n))
        group.addAction(action)
