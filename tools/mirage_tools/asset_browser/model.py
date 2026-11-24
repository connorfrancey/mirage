"""Qt model for the catalog's search results."""

from PyQt6.QtCore import QAbstractTableModel, QModelIndex, Qt

from .config import COLUMNS

ROOT_INDEX = QModelIndex()


class Rows(QAbstractTableModel):
    def __init__(self) -> None:
        super().__init__()
        self.rows: list[tuple] = []     # rowid, then COLUMNS
        self.by_rowid: dict[int, int] = {}

    def set_rows(self, rows: list[tuple]) -> None:
        self.beginResetModel()
        self.rows = rows
        self.by_rowid = {row[0]: i for i, row in enumerate(rows)}
        self.endResetModel()

    def rowCount(self, parent: QModelIndex = ROOT_INDEX) -> int:
        return 0 if parent.isValid() else len(self.rows)

    def columnCount(self, parent: QModelIndex = ROOT_INDEX) -> int:
        return len(COLUMNS)

    def data(self, index: QModelIndex, role: int = Qt.ItemDataRole.DisplayRole):
        if not index.isValid():
            return None
        value = self.rows[index.row()][index.column() + 1]
        if role == Qt.ItemDataRole.DisplayRole:
            return f"{value / 1024:,.1f} KB" if index.column() == 5 and value is not None else value
        if role == Qt.ItemDataRole.TextAlignmentRole and index.column() == 5:
            return int(Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter)
        if role == Qt.ItemDataRole.ToolTipRole:     # The summary and names are cut off in a narrow column
            return str(value) if value is not None else None
        return None

    def headerData(self, section: int, orientation: Qt.Orientation, role: int = Qt.ItemDataRole.DisplayRole):
        if role == Qt.ItemDataRole.DisplayRole and orientation == Qt.Orientation.Horizontal:
            return COLUMNS[section]
        return None
