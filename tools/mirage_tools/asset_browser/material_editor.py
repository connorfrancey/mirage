"""The browser's material tab and its offline shaded swatch."""

from __future__ import annotations

from functools import cache
from pathlib import Path

from PyQt6.QtCore import QSignalBlocker, Qt, pyqtSignal
from PyQt6.QtGui import QBrush, QColor, QImage, QPixmap
from PyQt6.QtWidgets import (
    QComboBox,
    QFileDialog,
    QHBoxLayout,
    QHeaderView,
    QLabel,
    QMessageBox,
    QPushButton,
    QTableWidget,
    QTableWidgetItem,
    QVBoxLayout,
    QWidget,
)

from .catalog import Catalog
from .cube import image_array, np
from .material import (
    Material,
    ParameterKey,
    Value,
    export_lua,
    format_value,
    parse_value,
    read_material,
)

SWATCH_SIZE = 176
TINT_NAMES = ("basecolor", "diffusecolor", "albedocolor", "tintcolor", "tint", "color")
DIFFUSE_NAMES = ("diffusetexture", "basecolortexture", "albedotexture", "diffuse", "basecolor", "albedo")


def normalized(name: str) -> str:
    return "".join(char for char in name.casefold() if char.isalnum())


@cache
def sphere():
    axis = np.linspace(-1.0, 1.0, SWATCH_SIZE, dtype=np.float32)
    x, y = np.meshgrid(axis, -axis)
    radius = x * x + y * y
    z = np.sqrt(np.maximum(0, 1 - radius))
    u = 0.5 + np.arctan2(x, z) / (2 * np.pi)
    v = 0.5 - np.arcsin(y) / np.pi
    diffuse = 0.36 + 0.64 * np.maximum(0, -0.43 * x + 0.49 * y + 0.76 * z)
    highlight = np.maximum(0, -0.23 * x + 0.26 * y + 0.94 * z)
    return u, v, diffuse, highlight, radius <= 1


def render_swatch(texture: QImage | None, tint: tuple[float, ...], roughness: float) -> QImage:
    u, v, diffuse, highlight, mask = sphere()
    rgb = 0.74
    alpha = 255
    if texture is not None:
        pixels = image_array(texture)
        height, width = pixels.shape[:2]
        sampled = pixels[(v * (height - 1)).astype(np.intp), (u * (width - 1)).astype(np.intp)]
        rgb = sampled[..., :3] / 255
        alpha = sampled[..., 3]
    specular = 0.24 * (1 - roughness) * highlight ** (10 + 70 * (1 - roughness))
    shaded = rgb * np.clip(tint[:3], 0, 4) * diffuse[..., None] + specular[..., None]
    rgba = np.empty((SWATCH_SIZE, SWATCH_SIZE, 4), np.uint8)
    rgba[..., :3] = np.clip(shaded * 255, 0, 255).astype(np.uint8)
    rgba[..., 3] = np.where(mask, alpha * min(1, max(0, tint[3])), 0).astype(np.uint8)
    return QImage(rgba.data, SWATCH_SIZE, SWATCH_SIZE, SWATCH_SIZE * 4, QImage.Format.Format_RGBA8888).copy()


class MaterialEditor(QWidget):
    texture_selected = pyqtSignal(str)
    asset_requested = pyqtSignal(int)

    def __init__(self, catalog: Catalog) -> None:
        super().__init__()
        self.catalog = catalog
        self.material: Material | None = None
        self.drafts: dict[str, dict[ParameterKey, Value]] = {}
        self.invalid: dict[int, str] = {}
        self.texture_image: QImage | None = None

        self.parent_link = QPushButton()
        self.parent_link.clicked.connect(self._open_parent)
        self.textures = QComboBox()
        self.textures.setSizeAdjustPolicy(QComboBox.SizeAdjustPolicy.AdjustToMinimumContentsLengthWithIcon)
        self.textures.setAccessibleName("Preview texture")
        self.textures.currentIndexChanged.connect(self._select_texture)
        self.open_texture = QPushButton("Open texture")
        self.open_texture.clicked.connect(self._open_texture)
        texture_row = QHBoxLayout()
        texture_row.addWidget(QLabel("Preview texture"))
        texture_row.addWidget(self.textures, 1)
        texture_row.addWidget(self.open_texture)

        self.parameters = QTableWidget(0, 4)
        self.parameters.setHorizontalHeaderLabels(["Parameter", "Type", "Defined by", "Value"])
        self.parameters.horizontalHeader().setSectionResizeMode(QHeaderView.ResizeMode.Interactive)
        self.parameters.horizontalHeader().setStretchLastSection(True)
        self.parameters.verticalHeader().hide()
        self.parameters.setColumnWidth(0, 135)
        self.parameters.setColumnWidth(1, 62)
        self.parameters.setColumnWidth(2, 108)
        self.parameters.itemChanged.connect(self._edit)
        self.swatch = QLabel(alignment=Qt.AlignmentFlag.AlignCenter)
        self.swatch.setFixedSize(SWATCH_SIZE, SWATCH_SIZE)
        self.swatch.setToolTip("Approximate shading using the selected texture, tint and roughness.")
        self.swatch.setAccessibleName("Approximate material preview")
        body = QHBoxLayout()
        body.addWidget(self.swatch, alignment=Qt.AlignmentFlag.AlignTop)
        body.addWidget(self.parameters, 1)

        self.status = QLabel(wordWrap=True)
        self.reset = QPushButton("Reset edits")
        self.reset.clicked.connect(self._reset)
        self.save = QPushButton("Export Lua…")
        self.save.clicked.connect(self._export)
        footer = QHBoxLayout()
        footer.addWidget(self.status, 1)
        footer.addWidget(self.reset)
        footer.addWidget(self.save)
        layout = QVBoxLayout(self)
        layout.addWidget(self.parent_link)
        layout.addLayout(texture_row)
        layout.addLayout(body, 1)
        layout.addLayout(footer)

    def set_material(self, asset: dict | None) -> None:
        self.material = read_material(self.catalog, asset) if asset else None
        self.invalid.clear()
        material = self.material
        self.parent_link.setVisible(bool(material and material.parent))
        if material and material.parent:
            self.parent_link.setText(f"Parent: {material.parent}")
            self.parent_link.setEnabled(self.catalog.find(material.parent, kind="Material") is not None)
        self._fill_parameters()
        self._fill_textures()
        self._select_texture()
        self._update_status()

    def set_texture_image(self, path: str, image: QImage) -> None:
        selected = self.textures.currentData() or ""
        if self.material and selected.casefold() == path.casefold() and self._texture_class(path) != "TextureCube":
            self.texture_image = image
            self._draw_swatch()

    def _fill_parameters(self) -> None:
        material = self.material
        parameters = material.parameters if material else []
        edits = self.drafts.get(material.path, {}) if material else {}
        with QSignalBlocker(self.parameters):
            self.parameters.setRowCount(len(parameters))
            for row, parameter in enumerate(parameters):
                source = "This material" if parameter.source == material.path else parameter.source
                value = format_value(edits.get(parameter.key, parameter.value))
                for col, text in enumerate((parameter.name, parameter.kind, source, value)):
                    item = QTableWidgetItem(text)
                    if col < 3 or not material.editable:
                        item.setFlags(item.flags() & ~Qt.ItemFlag.ItemIsEditable)
                    hint = "Use a catalog texture path or None." if col == 3 and parameter.kind == "Texture" else text
                    item.setToolTip(hint)
                    self.parameters.setItem(row, col, item)

    def _fill_textures(self, previous: str | None = None) -> None:
        material = self.material
        textures: dict[str, str] = {}
        preferred = ""
        if material:
            edits = self.drafts.get(material.path, {})
            for parameter in material.parameters:
                value = edits.get(parameter.key, parameter.value)
                if parameter.kind == "Texture" and value:
                    textures.setdefault(value.casefold(), value)
                    if not preferred and normalized(parameter.name) in DIFFUSE_NAMES:
                        preferred = value
            for path in material.textures:
                textures.setdefault(path.casefold(), path)
        if not preferred:
            candidates = [path for path in textures.values() if self._texture_class(path) != "TextureCube"]
            preferred = next((path for path in candidates if path.lower().endswith(("_d", "_da", "diffuse"))),
                             candidates[0] if candidates else "")
        with QSignalBlocker(self.textures):
            self.textures.clear()
            self.textures.addItem("None", "")
            for path in textures.values():
                self.textures.addItem(path, path)
            selected = preferred
            if previous is not None:
                selected = textures.get(previous.casefold(), preferred) if previous else ""
            self.textures.setCurrentIndex(max(0, self.textures.findData(selected)))

    def _texture_class(self, path: str) -> str:
        rowid = self.catalog.find(path, kind="Texture") if path else None
        return self.catalog.row(rowid)["class"] if rowid is not None else ""

    def _select_texture(self) -> None:
        path = self.textures.currentData() or ""
        self.textures.setToolTip(path)
        self.open_texture.setEnabled(bool(self._texture_class(path)))
        self.texture_image = None
        self._draw_swatch()
        self.texture_selected.emit(path)

    def _open_texture(self) -> None:
        path = self.textures.currentData()
        if path and (rowid := self.catalog.find(path, kind="Texture")):
            self.asset_requested.emit(rowid)

    def _open_parent(self) -> None:
        if self.material and (rowid := self.catalog.find(self.material.parent, kind="Material")):
            self.asset_requested.emit(rowid)

    def _edit(self, item: QTableWidgetItem) -> None:
        material = self.material
        if not material or not material.editable or item.column() != 3:
            return
        row = item.row()
        parameter = material.parameters[row]
        edits = self.drafts.setdefault(material.path, {})
        previous = edits.get(parameter.key, parameter.value)
        try:
            value = parse_value(parameter.kind, item.text())
            if parameter.kind == "Texture" and value:
                rowid = self.catalog.find(value, kind="Texture")
                if rowid is None:
                    raise ValueError("Choose a texture path from the catalog.")
                asset = self.catalog.row(rowid)
                old_class = self._texture_class(parameter.value)
                if old_class and ((old_class == "TextureCube") != (asset["class"] == "TextureCube")):
                    raise ValueError("The replacement must match the original texture's dimensionality.")
                value = asset["full"]
        except ValueError as exc:
            self.invalid[row] = str(exc)
            with QSignalBlocker(self.parameters):
                item.setForeground(QBrush(QColor("#d05252")))
                item.setToolTip(str(exc))
            self._update_status()
            return
        self.invalid.pop(row, None)
        with QSignalBlocker(self.parameters):
            item.setForeground(QBrush())
            item.setToolTip("Use a catalog texture path or None." if parameter.kind == "Texture" else format_value(value))
        if value == parameter.value:
            edits.pop(parameter.key, None)
        else:
            edits[parameter.key] = value
        if parameter.kind == "Texture":
            selected = self.textures.currentData()
            self._fill_textures(value if selected == previous else selected)
            if self.textures.currentData() != selected:
                self._select_texture()
        self._draw_swatch()
        self._update_status()

    def _draw_swatch(self) -> None:
        if self.material is None:
            self.swatch.clear()
            return
        if np is None:
            self.swatch.setText("Swatch requires NumPy")
            return
        edits = self.drafts.get(self.material.path, {})
        values = {normalized(p.name): edits.get(p.key, p.value) for p in self.material.parameters if p.kind != "Texture"}
        tint = next((values[name] for name in TINT_NAMES if isinstance(values.get(name), tuple)), (1., 1., 1., 1.))
        roughness = values.get("roughness", 0.6)
        roughness = min(1, max(0, roughness)) if isinstance(roughness, float) else 0.6
        self.swatch.setPixmap(QPixmap.fromImage(render_swatch(self.texture_image, tint, roughness)))

    def _update_status(self) -> None:
        material = self.material
        edits = self.drafts.get(material.path, {}) if material else {}
        self.reset.setEnabled(bool(edits or self.invalid))
        self.save.setEnabled(bool(material and material.editable and edits and not self.invalid))
        if self.invalid:
            self.status.setText(next(iter(self.invalid.values())))
        elif edits:
            self.status.setText(f"{len(edits)} edited parameter(s) · Approximate preview")
        elif material and material.editable and material.parameters:
            self.status.setText("Double-click a value to edit it. Preview uses texture, tint and roughness.")
        elif material:
            self.status.setText("No editable instance parameters in the catalog. Approximate preview.")
        else:
            self.status.clear()

    def _reset(self) -> None:
        if self.material:
            self.drafts.pop(self.material.path, None)
        self.invalid.clear()
        self._fill_parameters()
        self._fill_textures()
        self._select_texture()
        self._update_status()

    def _export(self) -> None:
        material = self.material
        if not material or not self.save.isEnabled():
            return
        edits = self.drafts[material.path]
        texture_names = {value: f"{self._texture_class(value)} {value}"
                         for value in edits.values() if isinstance(value, str) and value}
        path, _ = QFileDialog.getSaveFileName(self, "Export material changes", "apply_material.lua", "Lua files (*.lua)")
        if path:
            try:
                Path(path).write_text(export_lua(material, edits, texture_names), encoding="utf-8")
            except OSError as exc:
                QMessageBox.warning(self, "Could not export material edits", str(exc))
