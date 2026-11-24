"""Asset preview extraction, caching, display, and playback."""

from __future__ import annotations

import shutil
from pathlib import Path

from PyQt6.QtCore import QEvent, QObject, QProcess, QSize, Qt, QUrl, pyqtSignal
from PyQt6.QtGui import QColor, QDesktopServices, QImage, QPainter, QPixmap
from PyQt6.QtWidgets import (
    QComboBox,
    QFileDialog,
    QHBoxLayout,
    QLabel,
    QPushButton,
    QSizePolicy,
    QVBoxLayout,
    QWidget,
)

from .config import MAX_UPSCALE
from .cube import CubeView, cross_image, split_cube

try:    # Qt's FFmpeg backend plays the game's Ogg Vorbis; without QtMultimedia, Play opens the system's player
    from PyQt6.QtMultimedia import QAudioOutput, QMediaPlayer
except ImportError:     # pragma: no cover
    QMediaPlayer = None


def open_externally(path: Path) -> None:
    """The system's default program for the file (QDesktopServices, so not only Windows)."""
    QDesktopServices.openUrl(QUrl.fromLocalFile(str(path)))


def checkerboard(size: QSize, cell: int = 8) -> QPixmap:
    """What a transparent texture is shown over."""
    board = QPixmap(size)
    board.fill(QColor(70, 70, 70))
    painter = QPainter(board)
    light = QColor(95, 95, 95)
    for y in range(0, size.height(), cell):
        for x in range(0, size.width(), cell):
            if (x // cell + y // cell) % 2:
                painter.fillRect(x, y, cell, cell, light)
    painter.end()
    return board


class AssetPreview(QObject):
    """Own the preview controls and the process for the current selection."""

    image_ready = pyqtSignal(str, QImage)

    def __init__(self, parent: QWidget, layout: QVBoxLayout, tool: Path, cooked: Path, previews: Path) -> None:
        super().__init__(parent)
        self.tool, self.cooked, self.previews = tool, cooked, previews
        self.process: QProcess | None = None
        self._processes: set[QProcess] = set()
        self.preview_file: Path | None = None
        self.source_pixmap: QPixmap | None = None
        self.image = QLabel(alignment=Qt.AlignmentFlag.AlignCenter)
        self.image.setMinimumSize(200, 200)
        self.image.setSizePolicy(QSizePolicy.Policy.Ignored, QSizePolicy.Policy.Ignored)   # Never sized by its pixmap
        self.status = QLabel()
        self.status.setWordWrap(True)
        # A cube map: unfolded into a cross, or looked around in
        self.cube_view = CubeView()
        self.cube_view.hide()
        self.cube_mode = QComboBox()
        self.cube_mode.addItems(["Cross", "Look around"])
        self.cube_mode.setToolTip("How the cube map is shown")
        self.play = QPushButton("▶ Play")
        self.stop = QPushButton("■ Stop")
        self.save = QPushButton("Save preview…")
        self.open_file = QPushButton("Open file")
        buttons = QHBoxLayout()
        for b_ in (self.play, self.stop, self.save, self.open_file, self.cube_mode):
            buttons.addWidget(b_)
        buttons.addStretch(1)
        layout.addWidget(self.image, 2)
        layout.addWidget(self.cube_view, 2)
        layout.addWidget(self.status)
        layout.addLayout(buttons)
        self.player = None
        if QMediaPlayer is not None:
            self.player = QMediaPlayer(self)
            self.audio = QAudioOutput(self)
            self.player.setAudioOutput(self.audio)
            self.player.errorOccurred.connect(lambda _e, text: self.status.setText(f"Can't play: {text}"))

        self.play.clicked.connect(self._play)
        self.stop.clicked.connect(lambda: self.player and self.player.stop())
        self.save.clicked.connect(self._save)
        self.open_file.clicked.connect(lambda: self.preview_file and open_externally(self.preview_file))
        self.cube_mode.currentIndexChanged.connect(self._apply_cube_mode)
        self.image.installEventFilter(self)  # Redraw from the original image when the preview is resized.

    def clear(self) -> None:
        self._stop_process()
        if self.player:
            self.player.stop()
        self.preview_file = None
        self.source_pixmap = None
        self.cube_view.set_faces(None)
        self._apply_cube_mode()
        self.image.clear()
        self.status.clear()
        for button in (self.play, self.stop, self.save, self.open_file):
            button.hide()

    def close(self) -> None:
        self._stop_process()
        for process in tuple(self._processes):
            if process in self._processes:
                process.waitForFinished(1000)
        if self.player:
            self.player.stop()

    def _stop_process(self) -> None:
        process, self.process = self.process, None
        if process:
            process.kill()

    def _dispose_process(self, process: QProcess) -> None:
        self._processes.discard(process)
        process.deleteLater()

    def eventFilter(self, obj, event) -> bool:
        if obj is self.image and event.type() == QEvent.Type.Resize:
            self._draw_image()
        return super().eventFilter(obj, event)

    def show(self, a: dict | None, selected_name: str) -> None:
        if a is None or a["kind"] not in ("Sound", "Mesh", "Texture"):
            self.status.setText("No preview for this kind of asset")
            return
        stem = f"{a['package']}.{a['path']}".translate(str.maketrans(":/\\", "___"))
        for ext in ("png", "ogg", "wav"):
            if (cached := self.previews / f"{stem}.{ext}").exists():
                self._show_preview(cached, a, selected_name)
                return
        self.status.setText(f"Making the preview of {a['full']}…")
        process = QProcess(self)
        self.process = process
        self._processes.add(process)
        target = dict(a)

        def finished(_code: int, _status: QProcess.ExitStatus) -> None:
            self._dispose_process(process)
            if process is not self.process:     # A newer asset was picked meanwhile
                return
            self.process = None
            out = bytes(process.readAllStandardOutput()).decode(errors="replace").strip().splitlines()
            err = bytes(process.readAllStandardError()).decode(errors="replace").strip()
            if process.exitCode() == 0 and out and Path(out[-1]).exists():
                self._show_preview(Path(out[-1]), target, selected_name)
            else:
                self.status.setText(f"No preview: {err or 'mirage_assets failed'}")

        def failed(error: QProcess.ProcessError) -> None:
            if error == QProcess.ProcessError.FailedToStart:
                if process is self.process:
                    self.process = None
                    self.status.setText(f"No preview: {process.errorString()}")
                self._dispose_process(process)

        process.finished.connect(finished)
        process.errorOccurred.connect(failed)
        process.start(str(self.tool), ["preview", str(self.cooked), a["package"], a["path"], str(self.previews)])

    def _show_preview(self, file: Path, a: dict, selected_name: str) -> None:
        if file.suffix.lower() == ".png":
            image = QImage(str(file))
            if image.isNull():
                self.status.setText(f"Could not open preview: {file.name}")
                return
            faces = split_cube(image) if a["class"] == "TextureCube" else None
            self.cube_view.set_faces(faces)
            self.source_pixmap = QPixmap.fromImage(cross_image(faces) if faces else image)
            self._apply_cube_mode()
            note = f" (from {a['full']})" if a["full"] != selected_name else ""
            what = "LOD 0, rendered" if a["kind"] == "Mesh" else f"{image.width()}x{image.height()} preview"
            self.status.setText(what + note)
        else:
            self.play.setVisible(True)
            self.stop.setVisible(self.player is not None)
            self.status.setText(f"{file.suffix[1:].upper()} sound, {file.stat().st_size / 1024:,.1f} KB")
        self.preview_file = file
        self.save.setVisible(True)
        self.open_file.setVisible(True)
        if file.suffix.lower() == ".png":
            self.image_ready.emit(a["full"], image)

    def _apply_cube_mode(self) -> None:
        interactive = bool(self.cube_view.faces)
        look_around = interactive and self.cube_mode.currentIndex() == 1
        self.cube_mode.setVisible(interactive)
        self.cube_view.setVisible(look_around)
        self.image.setVisible(not look_around)
        self._draw_image()

    def _draw_image(self) -> None:
        source = self.source_pixmap
        if source is None or self.image.isHidden():
            return
        bounds = self.image.contentsRect().size().boundedTo(source.size() * MAX_UPSCALE)
        if bounds.isEmpty():
            return
        scaled = source.scaled(bounds, Qt.AspectRatioMode.KeepAspectRatio, Qt.TransformationMode.SmoothTransformation)
        board = checkerboard(scaled.size())
        painter = QPainter(board)
        painter.drawPixmap(0, 0, scaled)
        painter.end()
        self.image.setPixmap(board)

    def _play(self) -> None:
        if not self.preview_file:
            return
        if self.player is None:
            open_externally(self.preview_file)
            return
        self.player.setSource(QUrl.fromLocalFile(str(self.preview_file)))
        self.player.play()

    def _save(self) -> None:
        if not self.preview_file:
            return
        target, _ = QFileDialog.getSaveFileName(self.parent(), "Save the preview", self.preview_file.name)
        if target:
            shutil.copyfile(self.preview_file, target)
