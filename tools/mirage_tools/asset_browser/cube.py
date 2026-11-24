"""Cube map layouts and the interactive look-around view."""

from __future__ import annotations

import math

from PyQt6.QtCore import QPoint, QSize, Qt
from PyQt6.QtGui import QImage, QPainter
from PyQt6.QtWidgets import QSizePolicy, QWidget

try:        # The look-around view of a cube map reprojects its faces with numpy; without it only the cross is shown
    import numpy as np
except ImportError:         # pragma: no cover
    np = None


# A cube map's faces, in the order of the GL/DDS convention
FACES = ["+X", "-X", "+Y", "-Y", "+Z", "-Z"]
# Where each face sits (column, row) in the layouts a preview can come in
CROSS_CELLS = [(2, 1), (0, 1), (1, 0), (1, 2), (1, 1), (3, 1)]      # 4 x 3, the horizontal cross
CROSS_VERTICAL_CELLS = [(2, 1), (0, 1), (1, 0), (1, 2), (1, 1), (1, 3)]     # 3 x 4


def split_cube(image: QImage) -> list[QImage] | None:
    """The six faces of a cube map preview, or None when its size fits none of the usual layouts.

    A horizontal or vertical cross, a strip of six, or a grid of 3x2 or 2x3 (faces in the order of FACES).
    """
    w, h = image.width(), image.height()
    if w * 3 == h * 4:
        size, cells = w // 4, CROSS_CELLS
    elif w * 4 == h * 3:
        size, cells = w // 3, CROSS_VERTICAL_CELLS
    elif w == h * 6:
        size, cells = h, [(i, 0) for i in range(6)]
    elif h == w * 6:
        size, cells = w, [(0, i) for i in range(6)]
    elif w * 2 == h * 3:
        size, cells = w // 3, [(i % 3, i // 3) for i in range(6)]
    elif w * 3 == h * 2:
        size, cells = w // 2, [(i % 2, i // 2) for i in range(6)]
    else:
        return None
    return [image.copy(x * size, y * size, size, size) for x, y in cells]


def cross_image(faces: list[QImage]) -> QImage:
    """The faces unfolded into a horizontal cross, whatever layout they came in; the empty corners are transparent."""
    size = faces[0].width()
    cross = QImage(size * 4, size * 3, QImage.Format.Format_ARGB32)
    cross.fill(Qt.GlobalColor.transparent)
    painter = QPainter(cross)
    for face, (x, y) in zip(faces, CROSS_CELLS):
        painter.drawImage(x * size, y * size, face)
    painter.end()
    return cross


def image_array(image: QImage):
    """An image as a (height, width, 4) array of RGBA bytes."""
    image = image.convertToFormat(QImage.Format.Format_RGBA8888)
    pointer = image.constBits()
    pointer.setsize(image.sizeInBytes())
    rows = np.frombuffer(pointer, np.uint8).reshape(image.height(), image.bytesPerLine())
    return rows[:, :image.width() * 4].reshape(image.height(), image.width(), 4).copy()


class CubeView(QWidget):
    """The inside of a cube map seen from its centre: drag to turn, the wheel zooms, a double click resets."""

    def __init__(self) -> None:
        super().__init__()
        self.faces: list | None = None      # Six (size, size, 4) arrays
        self.frame: QImage | None = None
        self.frame_size = QSize()
        self.yaw, self.pitch, self.fov = 0.0, 0.0, 90.0
        self.last: QPoint | None = None
        self.setMinimumSize(200, 200)
        self.setSizePolicy(QSizePolicy.Policy.Ignored, QSizePolicy.Policy.Ignored)
        self.setCursor(Qt.CursorShape.OpenHandCursor)
        self.setToolTip("Drag to look around, wheel to zoom, double click to reset")

    def set_faces(self, images: list[QImage] | None) -> None:
        self.faces = None
        if images is not None and np is not None:
            self.faces = [image_array(image) for image in images]
            for face in self.faces:
                face[..., 3] = 255      # A cube map's alpha is not what is looked at
        self.reset()

    def reset(self) -> None:
        self.yaw, self.pitch, self.fov = 0.0, 0.0, 90.0
        self.frame = None
        self.update()

    def _render(self) -> None:
        """The view as an image, at half the widget's size (it is drawn smoothed, and dragging stays quick)."""
        w, h = max(1, self.width() // 2), max(1, self.height() // 2)
        half = math.tan(math.radians(self.fov) / 2)
        xs = np.linspace(-1, 1, w, dtype=np.float32) * half * (w / h)
        ys = np.linspace(1, -1, h, dtype=np.float32) * half
        x, y = np.meshgrid(xs, ys)
        z = np.full_like(x, -1.0)       # Looking down -Z, +Y up
        cy, sy = math.cos(math.radians(self.yaw)), math.sin(math.radians(self.yaw))
        cp, sp = math.cos(math.radians(self.pitch)), math.sin(math.radians(self.pitch))
        dy = y * cp - z * sp            # Pitch about X, then yaw about Y
        z2 = y * sp + z * cp
        dx = x * cy + z2 * sy
        dz = -x * sy + z2 * cy
        ax, ay, az = np.abs(dx), np.abs(dy), np.abs(dz)
        x_major = (ax >= ay) & (ax >= az)
        y_major = ~x_major & (ay > ax) & (ay >= az)
        z_major = ~x_major & ~y_major
        # Face index, where it is seen, and the GL cube map table's s, t and major axis for it
        picks = ((0, x_major & (dx > 0), -dz, -dy, ax), (1, x_major & (dx <= 0), dz, -dy, ax),
                 (2, y_major & (dy > 0), dx, dz, ay), (3, y_major & (dy <= 0), dx, -dz, ay),
                 (4, z_major & (dz > 0), dx, -dy, az), (5, z_major & (dz <= 0), -dx, -dy, az))
        size = self.faces[0].shape[0]
        out = np.zeros((h, w, 4), np.uint8)
        for index, mask, sc, tc, ma in picks:
            if not mask.any():
                continue
            axis = np.maximum(ma[mask], 1e-6)
            u = np.clip(((sc[mask] / axis + 1) * 0.5 * size).astype(np.int32), 0, size - 1)
            v = np.clip(((tc[mask] / axis + 1) * 0.5 * size).astype(np.int32), 0, size - 1)
            out[mask] = self.faces[index][v, u]
        self.frame = QImage(out.data, w, h, w * 4, QImage.Format.Format_RGBA8888).copy()
        self.frame_size = self.size()

    def paintEvent(self, _event) -> None:
        painter = QPainter(self)
        if not self.faces:
            painter.drawText(self.rect(), Qt.AlignmentFlag.AlignCenter, "No cube map")
            return
        if self.frame is None or self.frame_size != self.size():
            self._render()
        painter.setRenderHint(QPainter.RenderHint.SmoothPixmapTransform)
        painter.drawImage(self.rect(), self.frame)

    def mousePressEvent(self, event) -> None:
        self.last = event.position().toPoint()
        self.setCursor(Qt.CursorShape.ClosedHandCursor)

    def mouseReleaseEvent(self, _event) -> None:
        self.last = None
        self.setCursor(Qt.CursorShape.OpenHandCursor)

    def mouseMoveEvent(self, event) -> None:
        if self.last is None or not self.faces:
            return
        point = event.position().toPoint()
        scale = self.fov / max(1, self.height())    # Degrees per pixel: the picture follows the mouse
        self.yaw = (self.yaw + (point.x() - self.last.x()) * scale) % 360
        self.pitch = max(-89.0, min(89.0, self.pitch + (point.y() - self.last.y()) * scale))
        self.last = point
        self.frame = None
        self.update()

    def wheelEvent(self, event) -> None:
        self.fov = max(25.0, min(120.0, self.fov - event.angleDelta().y() / 120 * 5))
        self.frame = None
        self.update()

    def mouseDoubleClickEvent(self, _event) -> None:
        self.reset()
