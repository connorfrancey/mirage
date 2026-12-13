"""Resource pack maker: a folder of textures (a `mirage assets --dump-textures` dump, edited) in, a .mrp pack out.

It drives mirage_respack (tools/sdkgen/pack.cpp), the same tool as `mirage pack build|verify|inspect`.
"""

from __future__ import annotations

import re
from pathlib import Path

from PyQt6.QtCore import QProcess, QSettings
from PyQt6.QtWidgets import (
    QApplication,
    QCheckBox,
    QComboBox,
    QFileDialog,
    QFormLayout,
    QHBoxLayout,
    QLabel,
    QLineEdit,
    QMainWindow,
    QPlainTextEdit,
    QPushButton,
    QSpinBox,
    QVBoxLayout,
    QWidget,
)

from ..qt_theme import add_theme_menu, apply_theme

FORMATS = ["Keep each texture's format", "DXT1", "DXT3", "DXT5", "A8R8G8B8", "G8"]
MAX_SIZES = ["Keep size", "1024", "2048", "4096"]


class PackMaker(QMainWindow):
    def __init__(self, tool: Path, cooked: Path | None, upscaler: Path | None = None,
                 models: Path | None = None) -> None:
        super().__init__()
        self.tool, self.cooked = tool, cooked
        self.upscaler, self.models = upscaler, models
        self.queue: list[tuple[Path, list[str]]] = []
        self.settings = QSettings("mirage", "pack-maker")
        self.process: QProcess | None = None
        self.setWindowTitle("Mirage resource pack maker")
        self.resize(820, 700)

        self.input = QLineEdit(placeholderText="Folder of textures, with mirage-textures.json from a dump")
        self.output = QLineEdit(placeholderText="Where to write the pack (.mrp)")
        self.found = QLabel()
        self.pack_id = QLineEdit(placeholderText="Letters, digits, - and _ (from the file name when empty)")
        self.name = QLineEdit()
        self.author = QLineEdit()
        self.version = QLineEdit("1.0.0")
        self.description = QLineEdit()
        self.only_modified = QCheckBox("Only textures changed since the dump")
        self.only_modified.setChecked(True)
        self.no_auto_alpha = QCheckBox("Keep DXT1 even when the image has transparency")
        self.format = QComboBox()
        self.format.addItems(FORMATS)
        self.max_size = QComboBox()
        self.max_size.addItems(MAX_SIZES)
        self.threads = QSpinBox(minimum=0, maximum=64, specialValueText="All cores")
        self.upscale = QCheckBox("Upscale first (AI for diffuse textures, careful resizing for the rest)")
        self.scale = QComboBox()
        self.scale.addItems(["2x", "4x"])
        self.model = QComboBox()
        self.model.addItems(["espcn", "fsrcnn", "lapsrn", "edsr", "none (resize only)"])
        if not upscaler:
            self.upscale.setEnabled(False)
            self.upscale.setToolTip("Build the upscaler first: `mirage pack upscale --help` (needs OpenCV, -DMIRAGE_OPENCV=ON)")
        self.log = QPlainTextEdit(readOnly=True)
        self.build = QPushButton("Build pack")
        self.verify = QPushButton("Verify")
        self.inspect = QPushButton("Inspect")

        form = QFormLayout()
        form.addRow("Textures", self._with_browse(self.input, self._pick_input))
        form.addRow("", self.found)
        form.addRow("Pack file", self._with_browse(self.output, self._pick_output))
        form.addRow("Id", self.pack_id)
        form.addRow("Name", self.name)
        form.addRow("Author", self.author)
        form.addRow("Version", self.version)
        form.addRow("Description", self.description)
        form.addRow("Format", self.format)
        form.addRow("Largest size", self.max_size)
        form.addRow("Threads", self.threads)
        form.addRow("", self.upscale)
        form.addRow("Upscale", self._pair(self.scale, self.model))
        form.addRow("", self.only_modified)
        form.addRow("", self.no_auto_alpha)
        buttons = QHBoxLayout()
        for button in (self.build, self.verify, self.inspect):
            buttons.addWidget(button)
        buttons.addStretch(1)
        body = QWidget()
        layout = QVBoxLayout(body)
        layout.addLayout(form)
        layout.addLayout(buttons)
        layout.addWidget(self.log, 1)
        self.setCentralWidget(body)
        add_theme_menu(self)

        if (geometry := self.settings.value("geometry")) is not None:
            self.restoreGeometry(geometry)
        self.input.setText(str(self.settings.value("input", "")))
        self.output.setText(str(self.settings.value("output", "")))
        self.author.setText(str(self.settings.value("author", "")))
        self.input.textChanged.connect(self._scan_input)
        self.output.textChanged.connect(self._update_buttons)
        self.build.clicked.connect(self._build)
        self.verify.clicked.connect(lambda: self._run(["verify", self.output.text()]))
        self.inspect.clicked.connect(lambda: self._run(["inspect", self.output.text()]))
        self._scan_input()

    def _pair(self, a: QWidget, b: QWidget) -> QWidget:
        row = QWidget()
        h = QHBoxLayout(row)
        h.setContentsMargins(0, 0, 0, 0)
        h.addWidget(a)
        h.addWidget(b, 1)
        return row

    def _with_browse(self, edit: QLineEdit, pick) -> QWidget:
        row = QWidget()
        h = QHBoxLayout(row)
        h.setContentsMargins(0, 0, 0, 0)
        button = QPushButton("Browse…")
        button.clicked.connect(pick)
        h.addWidget(edit, 1)
        h.addWidget(button)
        return row

    def _pick_input(self) -> None:
        if folder := QFileDialog.getExistingDirectory(self, "Folder of textures", self.input.text()):
            self.input.setText(folder)

    def _pick_output(self) -> None:
        path, _ = QFileDialog.getSaveFileName(self, "Resource pack", self.output.text(), "Resource packs (*.mrp)")
        if path:
            self.output.setText(path if path.lower().endswith(".mrp") else path + ".mrp")

    def _scan_input(self) -> None:
        folder = Path(self.input.text())
        if folder.is_dir():
            images = sum(1 for p in folder.rglob("*") if p.suffix.lower() in (".png", ".tga", ".bmp", ".jpg", ".dds"))
            manifest = (folder / "mirage-textures.json").is_file()
            self.found.setText(f"{images:,} images" + ("" if manifest else " (no mirage-textures.json: dump the "
                                                      "textures first, with the Asset browser)"))
            if images and not self.output.text():
                self.output.setText(str(folder.parent / f"{folder.name}.mrp"))
        else:
            self.found.setText("")
        self._update_buttons()

    def _update_buttons(self) -> None:
        idle = self.process is None
        self.build.setEnabled(idle and Path(self.input.text()).is_dir() and bool(self.output.text()))
        packed = Path(self.output.text()).is_file()
        self.verify.setEnabled(idle and packed)
        self.inspect.setEnabled(idle and packed)

    def _build(self) -> None:
        pid = self.pack_id.text() or re.sub(r"[^A-Za-z0-9_-]", "-", Path(self.output.text()).stem)
        args = ["build", self.input.text(), self.output.text(), "--id", pid,
                "--pack-version", self.version.text() or "1.0.0"]
        for flag, value in (("--name", self.name.text()), ("--author", self.author.text()),
                            ("--description", self.description.text())):
            if value:
                args += [flag, value]
        if self.cooked:
            args += ["--cooked", str(self.cooked)]
        if self.only_modified.isChecked():
            args.append("--only-modified")
        if self.no_auto_alpha.isChecked():
            args.append("--no-auto-alpha")
        if self.format.currentIndex() > 0:
            args += ["--format-override", self.format.currentText()]
        if self.max_size.currentIndex() > 0:
            args += ["--max-size", self.max_size.currentText()]
        if self.threads.value():
            args += ["--threads", str(self.threads.value())]
        self.settings.setValue("author", self.author.text())
        self.queue = []
        if self.upscale.isChecked() and self.upscaler:
            out = Path(self.output.text()).with_suffix(".upscaled")
            resize = self.model.currentIndex() == self.model.count() - 1
            self.queue.append((self.upscaler, ["run", self.input.text(), str(out), "--scale", self.scale.currentText()[0],
                                               "--backend", "resize" if resize else "dnn",
                                               "--model", "espcn" if resize else self.model.currentText(),
                                               "--models-dir", str(self.models), "--overwrite"]))
            args[1] = str(out)   # The pack is built from the upscaled copy
            args = [a for a in args if a != "--only-modified"]   # Every upscaled texture differs from the dump
        self.queue.append((self.tool, args))
        self._next()

    def _run(self, args: list[str]) -> None:
        self.log.clear()
        self.queue = [(self.tool, args)]
        self._next()

    def _next(self) -> None:
        program, args = self.queue.pop(0)
        process = self.process = QProcess(self)
        process.setProcessChannelMode(QProcess.ProcessChannelMode.MergedChannels)
        process.readyReadStandardOutput.connect(
            lambda: self.log.appendPlainText(bytes(process.readAllStandardOutput()).decode(errors="replace").rstrip()))
        process.finished.connect(self._finished)
        self._update_buttons()
        process.start(str(program), args)

    def _finished(self, code: int, _status) -> None:
        if code == 0 and self.queue:
            self._next()
            return
        self.queue = []
        self.log.appendPlainText("Done." if code == 0 else f"Failed (exit code {code}).")
        self.process = None
        self._update_buttons()

    def closeEvent(self, event) -> None:
        self.settings.setValue("geometry", self.saveGeometry())
        self.settings.setValue("input", self.input.text())
        self.settings.setValue("output", self.output.text())
        if self.process:
            self.process.kill()
        super().closeEvent(event)


def run(tool: Path, cooked: Path | None, upscaler: Path | None = None, models: Path | None = None) -> int:
    app = QApplication.instance() or QApplication([])
    apply_theme()
    window = PackMaker(tool, cooked, upscaler, models)
    window.show()
    return app.exec()
