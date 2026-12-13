"""Desktop window for browsing the game's asset catalog."""

from __future__ import annotations

import csv
import html
import json
from pathlib import Path

from PyQt6.QtCore import QModelIndex, QPoint, QProcess, QSettings, Qt, QTimer
from PyQt6.QtGui import QAction, QFont, QKeySequence
from PyQt6.QtWidgets import (
    QAbstractItemView,
    QApplication,
    QComboBox,
    QFileDialog,
    QHBoxLayout,
    QHeaderView,
    QLabel,
    QLineEdit,
    QListWidget,
    QListWidgetItem,
    QMainWindow,
    QMenu,
    QMessageBox,
    QPushButton,
    QSplitter,
    QTableView,
    QTableWidget,
    QTableWidgetItem,
    QTabWidget,
    QVBoxLayout,
    QWidget,
)

from ..qt_theme import add_theme_menu, apply_theme
from .catalog import Catalog
from .config import COLUMNS, KINDS, MAX_ROWS, MAX_USERS, TEXTURE_TYPES
from .material_editor import MaterialEditor
from .model import Rows
from .preview import AssetPreview

CONTENT_HINTS = {
    "texture": "A replacement image in the mod's content folder (PNG, TGA, BMP, JPG or DDS), named by the texture's "
               "full path",
    "mesh": "A replacement model in the mod's content folder (glTF, FBX or OBJ; `mirage model <file> --convert`), "
            "named by the mesh's full path",
    "defaults": "Property overrides: this table in the mod's content/defaults.toml",
}


def content_kind(a: dict) -> str:
    if a["kind"] == "Texture" and a["class"] != "TextureCube":
        return "texture"
    return "mesh" if a["kind"] == "Mesh" else "defaults"


def content_path(a: dict) -> str:
    """Where a content mod replaces or changes this asset (see loader/src/runtime/content/content.h)."""
    return {"texture": f"content/textures/{a['full']}.png", "mesh": f"content/meshes/{a['full']}.glb",
            "defaults": f'content/defaults.toml: ["{a["full"]}"]'}[content_kind(a)]


class AssetBrowser(QMainWindow):
    def __init__(self, db_path: Path, tool: Path, cooked: Path, previews: Path) -> None:
        super().__init__()
        self.catalog = Catalog(db_path)
        self.settings = QSettings("mirage", "asset-browser")
        self.tool, self.cooked = tool, cooked
        self.dump_process: QProcess | None = None
        self.history: list[int] = []
        self.position = -1
        total = self.catalog.count()
        self.setWindowTitle(f"Mirage asset catalog: {total:,} assets")
        self.resize(1500, 900)
        mono = QFont("Consolas")
        mono.setStyleHint(QFont.StyleHint.Monospace)

        # ---- Left: search and results
        self.search = QLineEdit(placeholderText='Search names, classes, packages and summaries (Ctrl+F). '
                                                'Try "two words", -exclude, kind:sound, pkg:name')
        self.search.setClearButtonEnabled(True)
        self.kind = QComboBox()
        self.kind.addItems(KINDS)
        self.texture_type = QComboBox()
        self.texture_type.addItems(list(TEXTURE_TYPES))
        self.texture_type.setToolTip("Which textures (picking one shows textures only)")
        self.model = Rows()
        self.table = QTableView()
        self.table.setModel(self.model)
        self.table.setAlternatingRowColors(True)
        self.table.setContextMenuPolicy(Qt.ContextMenuPolicy.CustomContextMenu)
        # Sorted by the database, so the order covers every match, not only the rows shown
        header = self.table.horizontalHeader()
        header.setSortIndicatorShown(True)
        header.setSectionsClickable(True)
        header.setSortIndicator(0, Qt.SortOrder.AscendingOrder)
        header.setSectionResizeMode(QHeaderView.ResizeMode.Interactive)
        header.setStretchLastSection(True)
        self.table.setSelectionBehavior(QAbstractItemView.SelectionBehavior.SelectRows)
        self.table.setSelectionMode(QAbstractItemView.SelectionMode.SingleSelection)
        self.table.verticalHeader().setVisible(False)
        self.table.verticalHeader().setDefaultSectionSize(20)
        self.count = QLabel()
        left = QWidget()
        lv = QVBoxLayout(left)
        lv.setContentsMargins(0, 0, 0, 0)
        row = QHBoxLayout()
        row.addWidget(self.search, 1)
        row.addWidget(self.kind)
        row.addWidget(self.texture_type)
        lv.addLayout(row)
        lv.addWidget(self.table)
        footer = QHBoxLayout()
        footer.addWidget(self.count, 1)
        lv.addLayout(footer)

        # ---- Right: the asset
        self.title = QLabel(textFormat=Qt.TextFormat.RichText)
        self.title.setWordWrap(True)
        self.title.setTextInteractionFlags(Qt.TextInteractionFlag.TextSelectableByMouse)
        # Where a content mod puts its replacement of this asset (runtime/content/content.h names files by the full path)
        self.content_path = QLineEdit(readOnly=True)
        self.content_path.setFont(mono)
        self.copy_path = QPushButton("Copy")
        content_row = QHBoxLayout()
        content_row.addWidget(QLabel("Content mod:"))
        content_row.addWidget(self.content_path, 1)
        content_row.addWidget(self.copy_path)
        self.info = QTableWidget(0, 2)
        self.info.setHorizontalHeaderLabels(["Property", "Value"])
        self.info.setFont(mono)
        self.info.verticalHeader().setVisible(False)
        self.info.verticalHeader().setDefaultSectionSize(20)
        self.info.setEditTriggers(QAbstractItemView.EditTrigger.NoEditTriggers)
        self.info.horizontalHeader().setStretchLastSection(True)
        self.info.setWordWrap(True)
        self.uses = QListWidget()
        self.used_by = QListWidget()
        for lst in (self.uses, self.used_by):
            lst.setFont(mono)
        self.tabs = QTabWidget()
        self.tabs.addTab(self.info, "Details")
        self.tabs.addTab(self.uses, "Uses")
        self.tabs.addTab(self.used_by, "Used by")
        self.material_editor = MaterialEditor(self.catalog)
        self.material_tab = self.tabs.addTab(self.material_editor, "Material")
        self.tabs.setTabVisible(self.material_tab, False)

        right = QWidget()
        rv = QVBoxLayout(right)
        rv.setContentsMargins(0, 0, 0, 0)
        rv.addWidget(self.title)
        rv.addLayout(content_row)
        self.preview = AssetPreview(right, rv, tool, cooked, previews)
        self.preview.image_ready.connect(self.material_editor.set_texture_image)
        self.material_editor.texture_selected.connect(self._preview_material_texture)
        self.material_editor.asset_requested.connect(self.open)
        rv.addWidget(self.tabs, 3)

        self.split = QSplitter()
        self.split.addWidget(left)
        self.split.addWidget(right)
        self.split.setSizes([800, 700])
        self.setCentralWidget(self.split)

        add_theme_menu(self)
        toolbar = self.addToolBar("Navigation")
        toolbar.setMovable(False)
        self.back = QAction("◀ Back", self, shortcut=QKeySequence("Alt+Left"), triggered=lambda: self._step(-1))
        self.forward = QAction("Forward ▶", self, shortcut=QKeySequence("Alt+Right"), triggered=lambda: self._step(1))
        toolbar.addAction(self.back)
        toolbar.addAction(self.forward)
        toolbar.addSeparator()
        self.export = QAction("Export CSV…", self, triggered=self._export_results)
        self.export.setToolTip("Export every matching asset in the current sort order")
        self.dump = QAction("Dump all textures…", self, triggered=self._dump_textures)
        self.dump.setToolTip("Write every game texture, full resolution, as PNG plus a mirage-textures.json manifest "
                             "(the input of `mirage pack`)")
        toolbar.addAction(self.export)
        toolbar.addAction(self.dump)
        self.addAction(QAction(self, shortcut=QKeySequence("Ctrl+F"), triggered=self._focus_search))
        copy_name = QAction(self.table, shortcut=QKeySequence.StandardKey.Copy, triggered=self._copy_name)
        copy_name.setShortcutContext(Qt.ShortcutContext.WidgetShortcut)
        self.table.addAction(copy_name)

        # What the last session left: window, splitter, columns, sort and filters (before the signals, so restoring
        # the sort does not search)
        self._restore_settings()

        self.search_timer = QTimer(self, singleShot=True, interval=150)
        self.search_timer.timeout.connect(self.refresh)
        self.search.returnPressed.connect(self.refresh)
        self.search.textChanged.connect(lambda: self.search_timer.start())
        self.kind.currentIndexChanged.connect(self.refresh)
        self.texture_type.currentIndexChanged.connect(self.refresh)
        self.copy_path.clicked.connect(lambda: QApplication.clipboard().setText(self.content_path.text()))
        header.sortIndicatorChanged.connect(lambda _column, _order: self.refresh())
        self.table.selectionModel().currentRowChanged.connect(self._picked)
        self.table.customContextMenuRequested.connect(self._table_menu)
        self.uses.itemActivated.connect(self._ref_activated)
        self.used_by.itemActivated.connect(self._ref_activated)
        self.refresh()
        self.show_asset(None)
        self._update_nav()

    # ---- Window -----------------------------------------------------------------------------------------------------

    def _restore_settings(self) -> None:
        if (geometry := self.settings.value("geometry")) is not None:
            self.restoreGeometry(geometry)
        if (splitter := self.settings.value("splitter")) is not None:
            self.split.restoreState(splitter)
        self.has_column_widths = False
        if (columns := self.settings.value("columns")) is not None:
            self.has_column_widths = self.table.horizontalHeader().restoreState(columns)
        kind = self.settings.value("kind", "All")
        if kind in KINDS:
            self.kind.setCurrentText(kind)

    def _save_settings(self) -> None:
        self.settings.setValue("geometry", self.saveGeometry())
        self.settings.setValue("splitter", self.split.saveState())
        self.settings.setValue("columns", self.table.horizontalHeader().saveState())
        self.settings.setValue("kind", self.kind.currentText())

    def _focus_search(self) -> None:
        self.search.setFocus()
        self.search.selectAll()

    def closeEvent(self, event) -> None:
        self._save_settings()
        self.search_timer.stop()
        self.preview.close()
        self.catalog.close()
        super().closeEvent(event)

    # ---- Results ----------------------------------------------------------------------------------------------------

    def _search_options(self) -> tuple[str, str, str, int, bool]:
        header = self.table.horizontalHeader()
        return (
            self.search.text(),
            self.kind.currentText(),
            self.texture_type.currentText(),
            header.sortIndicatorSection(),
            header.sortIndicatorOrder() == Qt.SortOrder.DescendingOrder,
        )

    def refresh(self) -> None:
        self.search_timer.stop()
        self.texture_type.setEnabled(self.kind.currentText() in ("All", "Texture"))
        total, rows = self.catalog.results(*self._search_options())
        self.model.set_rows(rows)
        if not self.has_column_widths and self.model.rows:
            for column in range(3):
                self.table.resizeColumnToContents(column)
            self.has_column_widths = True
        self.count.setText(f"{total:,} asset(s)" + (f", the first {MAX_ROWS:,} shown" if total > MAX_ROWS else ""))
        self.export.setEnabled(total > 0)

    def _export_results(self) -> None:
        target, _ = QFileDialog.getSaveFileName(self, "Export matching assets", "assets.csv", "CSV files (*.csv)")
        if not target:
            return
        try:
            with Path(target).open("w", encoding="utf-8-sig", newline="") as file:
                writer = csv.writer(file)
                writer.writerow([*COLUMNS[:-1], "Size (bytes)", "Object path in package", "Copies"])
                writer.writerows(self.catalog.export_rows(*self._search_options()))
        except OSError as exc:
            QMessageBox.warning(self, "Could not export assets", str(exc))

    def _dump_textures(self) -> None:
        target = QFileDialog.getExistingDirectory(self, "Dump every game texture into this folder")
        if not target:
            return
        self.dump.setEnabled(False)
        process = self.dump_process = QProcess(self)
        process.setProcessChannelMode(QProcess.ProcessChannelMode.MergedChannels)
        process.readyReadStandardOutput.connect(lambda: self._dump_progress(process))
        process.finished.connect(lambda code, _status: self._dump_finished(code, target))
        process.start(str(self.tool), ["dump-textures", str(self.cooked), target, "--format", "png"])

    def _dump_progress(self, process: QProcess) -> None:
        lines = bytes(process.readAllStandardOutput()).decode(errors="replace").strip().splitlines()
        if lines:
            self.count.setText(lines[-1][:120])

    def _dump_finished(self, code: int, target: str) -> None:
        self.dump.setEnabled(True)
        self.dump_process = None
        if code == 0:
            self.count.setText(f"Dumped textures to {target}")
        else:
            QMessageBox.warning(self, "Texture dump failed", f"mirage_assets exited with code {code}.")
            self.refresh()

    def _picked(self, current: QModelIndex, _previous: QModelIndex) -> None:
        if current.isValid():
            self.open(self.model.rows[current.row()][0])

    def _copy_name(self) -> None:
        index = self.table.currentIndex()
        if index.isValid():
            QApplication.clipboard().setText(self.model.rows[index.row()][1])

    def _table_menu(self, point: QPoint) -> None:
        index = self.table.indexAt(point)
        if not index.isValid():
            return
        rowid, name, *_ = self.model.rows[index.row()]
        menu = QMenu(self.table)
        menu.addAction("Copy asset name", lambda: QApplication.clipboard().setText(name))
        menu.addAction("Copy content mod path", lambda: self._copy_content_path(rowid))
        menu.exec(self.table.viewport().mapToGlobal(point))

    def _copy_content_path(self, rowid: int) -> None:
        if asset := self.catalog.row(rowid):
            QApplication.clipboard().setText(content_path(asset))

    # ---- One asset --------------------------------------------------------------------------------------------------

    def open(self, rowid: int, record: bool = True) -> None:
        if record and (not self.history or self.history[self.position] != rowid):
            del self.history[self.position + 1:]
            self.history.append(rowid)
            self.position = len(self.history) - 1
        self.show_asset(self.catalog.row(rowid))
        self._update_nav()

    def _step(self, delta: int) -> None:
        if 0 <= self.position + delta < len(self.history):
            self.position += delta
            self.open(self.history[self.position], record=False)

    def _update_nav(self) -> None:
        self.back.setEnabled(self.position > 0)
        self.forward.setEnabled(self.position < len(self.history) - 1)

    def show_asset(self, a: dict | None) -> None:
        self.preview.clear()
        is_material = bool(a and a["kind"] == "Material")
        self.tabs.setTabVisible(self.material_tab, is_material)
        if not is_material and self.material_editor.material is not None:
            self.material_editor.set_material(None)
        if not a:
            self.title.setText("<i>Pick an asset on the left</i>")
            self.content_path.clear()
            return
        self.content_path.setText(content_path(a))
        self.content_path.setToolTip(CONTENT_HINTS.get(content_kind(a), ""))
        copies = f", in {a['copies']} packages" if a["copies"] > 1 else ""
        self.title.setText(f"<b style='font-size:15px'>{html.escape(a['full'])}</b><br>{a['kind']} · {a['class']} · "
                           f"read from <b>{html.escape(a['package'])}</b> · {a['bytes'] / 1024:,.1f} KB{copies}<br>"
                           f"{html.escape(a['summary'])}")
        info = json.loads(a["info"])
        self.info.setRowCount(len(info))
        for i, (name, value) in enumerate(info):
            self.info.setItem(i, 0, QTableWidgetItem(name))
            self.info.setItem(i, 1, QTableWidgetItem(f"{value:g}" if isinstance(value, float) else str(value)))
        self.info.resizeColumnToContents(0)
        self.info.resizeRowsToContents()

        refs = json.loads(a["refs"])
        self.uses.clear()
        for ref in refs:
            rowid = self.catalog.find(ref)
            item = QListWidgetItem(ref if rowid else f"{ref}   (not in the catalog)")
            item.setData(Qt.ItemDataRole.UserRole, rowid)
            self.uses.addItem(item)
        self.used_by.clear()
        users = self.catalog.users_of(a["full"])
        for rowid, full, kind in users[:MAX_USERS]:
            item = QListWidgetItem(f"{kind:<10} {full}")
            item.setData(Qt.ItemDataRole.UserRole, rowid)
            self.used_by.addItem(item)
        self.tabs.setTabText(1, f"Uses ({self.uses.count()})")
        self.tabs.setTabText(2, f"Used by ({self.used_by.count()}{'+' if len(users) > MAX_USERS else ''})")

        if is_material:
            self.material_editor.set_material(a)
            self.tabs.setCurrentIndex(self.material_tab)
        else:
            self.preview.show(a, a["full"])

    def _preview_material_texture(self, path: str) -> None:
        material = self.material_editor.material
        if material is None:
            return
        self.preview.clear()
        if path and (rowid := self.catalog.find(path, kind="Texture")) is not None:
            self.preview.show(self.catalog.row(rowid), material.path)

    def _ref_activated(self, item: QListWidgetItem) -> None:
        if rowid := item.data(Qt.ItemDataRole.UserRole):
            self.open(rowid)

def run(db_path: Path, tool: Path, cooked: Path, previews: Path, query: str | None = None) -> int:
    app = QApplication.instance() or QApplication([])
    apply_theme()
    previews.mkdir(parents=True, exist_ok=True)
    window = AssetBrowser(db_path, tool, cooked, previews)
    if query:
        window.search.setText(query)
    window.show()
    return app.exec()
