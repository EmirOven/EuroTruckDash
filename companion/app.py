#!/usr/bin/env python3
"""EuroTruckDash Companion App — configure button pages, SVG icons, and push to device."""

from __future__ import annotations

import hashlib
import os
import struct
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

from PySide6.QtCore import QRectF, QSize, Qt
from PySide6.QtGui import QColor, QImage, QPainter, QPixmap
from PySide6.QtSvg import QSvgRenderer
from PySide6.QtWidgets import (
    QApplication,
    QCheckBox,
    QColorDialog,
    QComboBox,
    QDialog,
    QFileDialog,
    QFormLayout,
    QGridLayout,
    QHBoxLayout,
    QInputDialog,
    QLabel,
    QLineEdit,
    QMainWindow,
    QMessageBox,
    QPlainTextEdit,
    QPushButton,
    QStatusBar,
    QVBoxLayout,
    QWidget,
)

REPO_ROOT = Path(__file__).resolve().parent.parent
CONFIG_DIR = REPO_ROOT / "config"
ICONS_OUT_DIR = CONFIG_DIR / "icons"
PRESET_ICONS_DIR = Path(__file__).resolve().parent / "icons"

GRID_COLS = 4
GRID_ROWS = 3
GRID_BTN_COUNT = GRID_COLS * GRID_ROWS
MAX_PAGES = 8
ICON_SIZE = 64

DARK_STYLESHEET = """
QMainWindow, QWidget {
    background-color: #0A0A0A;
    color: #EBEBEB;
    font-family: sans-serif;
    font-size: 13px;
}
QLineEdit, QComboBox {
    background-color: #141414;
    border: 1px solid #3A3A3A;
    padding: 5px 8px;
    color: #EBEBEB;
}
QLineEdit:focus, QComboBox:focus {
    border-color: #EBEBEB;
}
QPushButton {
    background-color: #141414;
    border: 1px solid #3A3A3A;
    padding: 6px 12px;
    color: #EBEBEB;
}
QPushButton:hover {
    border-color: #888888;
}
QPushButton:pressed, QPushButton:checked {
    background-color: #E8E8E8;
    color: #0A0A0A;
    border-color: #EBEBEB;
}
QPushButton#primaryBtn {
    background-color: #EBEBEB;
    color: #0A0A0A;
    font-weight: bold;
}
QPushButton#primaryBtn:hover {
    background-color: #FFFFFF;
}
QStatusBar {
    background-color: #141414;
    border-top: 1px solid #3A3A3A;
    color: #888888;
}
"""


@dataclass
class ButtonCfg:
    label: str = ""
    hid: int = -1  # -1 unassigned, 0..15
    icon_file: str = ""  # filename inside config/icons/ (ETDI .rgba)
    icon_src: str = ""   # source path for preview/re-export
    color: str = "EBEBEB"
    tint: bool = True


@dataclass
class PageCfg:
    name: str = "PAGE 1"
    buttons: list[ButtonCfg] = field(
        default_factory=lambda: [ButtonCfg() for _ in range(GRID_BTN_COUNT)]
    )


def default_pages() -> list[PageCfg]:
    p1 = PageCfg(name="PAGE 1")
    for i in range(GRID_BTN_COUNT):
        p1.buttons[i] = ButtonCfg(label=f"BTN {i + 1}", hid=i)
    p2 = PageCfg(name="PAGE 2")
    for i in range(GRID_BTN_COUNT):
        hid = 12 + i
        if hid < 16:
            p2.buttons[i] = ButtonCfg(label=f"BTN {hid + 1}", hid=hid)
        else:
            p2.buttons[i] = ButtonCfg(label="", hid=-1)
    return [p1, p2]


def render_icon_to_qimage(src_path: str, size: int = ICON_SIZE) -> QImage | None:
    path = Path(src_path)
    if not path.is_file():
        return None
    img = QImage(size, size, QImage.Format.Format_RGBA8888)
    img.fill(Qt.GlobalColor.transparent)
    painter = QPainter(img)
    painter.setRenderHint(QPainter.RenderHint.Antialiasing, True)
    painter.setRenderHint(QPainter.RenderHint.SmoothPixmapTransform, True)
    if path.suffix.lower() == ".svg":
        renderer = QSvgRenderer(str(path))
        if not renderer.isValid():
            painter.end()
            return None
        default_sz = renderer.defaultSize()
        if default_sz.isValid() and default_sz.width() > 0 and default_sz.height() > 0:
            scale = min(size / default_sz.width(), size / default_sz.height())
            dw = default_sz.width() * scale
            dh = default_sz.height() * scale
            target = QRectF((size - dw) * 0.5, (size - dh) * 0.5, dw, dh)
        else:
            target = QRectF(0, 0, size, size)
        renderer.render(painter, target)
    else:
        src = QImage(str(path))
        if src.isNull():
            painter.end()
            return None
        scaled = src.scaled(
            size,
            size,
            Qt.AspectRatioMode.KeepAspectRatio,
            Qt.TransformationMode.SmoothTransformation,
        )
        painter.drawImage((size - scaled.width()) // 2, (size - scaled.height()) // 2, scaled)
    painter.end()
    return img


def write_etdi_rgba(img: QImage, out_path: Path) -> None:
    rgba = img.convertToFormat(QImage.Format.Format_RGBA8888)
    w, h = rgba.width(), rgba.height()
    bpl = rgba.bytesPerLine()
    raw = bytes(rgba.constBits())
    out = bytearray(struct.pack("<4sHH", b"ETDI", w, h))
    row_bytes = w * 4
    for y in range(h):
        start = y * bpl
        out.extend(raw[start : start + row_bytes])
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(out)


def read_etdi_qimage(path: Path) -> QImage | None:
    if not path.is_file():
        return None
    data = path.read_bytes()
    if len(data) < 8 or data[:4] != b"ETDI":
        return None
    w, h = struct.unpack_from("<HH", data, 4)
    expected = 8 + w * h * 4
    if w == 0 or h == 0 or len(data) < expected:
        return None
    img = QImage(data[8:expected], w, h, w * 4, QImage.Format.Format_RGBA8888)
    return img.copy()


def export_icon_for_button(btn: ButtonCfg) -> str:
    if btn.icon_src and Path(btn.icon_src).is_file():
        img = render_icon_to_qimage(btn.icon_src, ICON_SIZE)
        if img is not None:
            stem = "".join(c if c.isalnum() or c in "-_" else "_" for c in Path(btn.icon_src).stem)
            digest = hashlib.sha1(str(Path(btn.icon_src).resolve()).encode()).hexdigest()[:6]
            filename = f"{stem}_{digest}.rgba"
            write_etdi_rgba(img, ICONS_OUT_DIR / filename)
            btn.icon_file = filename
            return filename
    return btn.icon_file


def save_config(pages: list[PageCfg]) -> Path:
    CONFIG_DIR.mkdir(parents=True, exist_ok=True)
    ICONS_OUT_DIR.mkdir(parents=True, exist_ok=True)
    lines = ["# EuroTruckDash button configuration (generated by companion/app.py)", ""]
    for page in pages:
        lines.append("[page]")
        lines.append(f"name={page.name}")
        for idx, btn in enumerate(page.buttons):
            icon_file = export_icon_for_button(btn)
            lines.append(f"btn.{idx}.label={btn.label}")
            lines.append(f"btn.{idx}.hid={btn.hid}")
            if icon_file:
                lines.append(f"btn.{idx}.icon={icon_file}")
            lines.append(f"btn.{idx}.color={btn.color.lstrip('#').upper()}")
            lines.append(f"btn.{idx}.tint={1 if btn.tint else 0}")
        lines.append("")
    conf_path = CONFIG_DIR / "buttons.conf"
    conf_path.write_text("\n".join(lines), encoding="utf-8")
    return conf_path


def load_config() -> list[PageCfg]:
    conf_path = CONFIG_DIR / "buttons.conf"
    if not conf_path.is_file():
        return default_pages()

    pages: list[PageCfg] = []
    cur: PageCfg | None = None
    for raw_line in conf_path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        if line == "[page]":
            if len(pages) >= MAX_PAGES:
                cur = None
                continue
            cur = PageCfg(name=f"PAGE {len(pages) + 1}")
            pages.append(cur)
            continue
        if cur is None or "=" not in line:
            continue
        key, val = line.split("=", 1)
        key, val = key.strip(), val.strip()
        if key == "name":
            cur.name = val
        elif key.startswith("btn."):
            parts = key.split(".")
            if len(parts) == 3:
                try:
                    idx = int(parts[1])
                except ValueError:
                    continue
                if 0 <= idx < GRID_BTN_COUNT:
                    field_name = parts[2]
                    btn = cur.buttons[idx]
                    if field_name == "label":
                        btn.label = val
                    elif field_name == "hid":
                        try:
                            btn.hid = int(val)
                        except ValueError:
                            btn.hid = -1
                    elif field_name == "icon":
                        btn.icon_file = val
                    elif field_name == "color":
                        btn.color = val.lstrip("#").upper() or "EBEBEB"
                    elif field_name == "tint":
                        btn.tint = (val != "0")
    return pages or default_pages()


def make_tinted_pixmap(img: QImage, tint_hex: str, tint_enabled: bool, size: int = 44) -> QPixmap:
    canvas = QImage(size, size, QImage.Format.Format_RGBA8888)
    canvas.fill(Qt.GlobalColor.transparent)
    scaled = img.scaled(
        size,
        size,
        Qt.AspectRatioMode.KeepAspectRatio,
        Qt.TransformationMode.SmoothTransformation,
    )
    p = QPainter(canvas)
    p.drawImage((size - scaled.width()) // 2, (size - scaled.height()) // 2, scaled)
    if tint_enabled:
        p.setCompositionMode(QPainter.CompositionMode.CompositionMode_SourceIn)
        p.fillRect(canvas.rect(), QColor(f"#{tint_hex.lstrip('#')}"))
    p.end()
    return QPixmap.fromImage(canvas)


class GridButtonWidget(QPushButton):
    def __init__(self, index: int, on_select):
        super().__init__()
        self.index = index
        self.setCheckable(True)
        self.setMinimumSize(130, 96)
        self.clicked.connect(lambda: on_select(self.index))

        lay = QVBoxLayout(self)
        lay.setContentsMargins(6, 6, 6, 6)
        lay.setSpacing(4)

        self.hid_lbl = QLabel("")
        self.hid_lbl.setAlignment(Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignTop)
        self.hid_lbl.setStyleSheet("color: #888888; font-size: 10px; background: transparent; border: none;")

        self.icon_lbl = QLabel("")
        self.icon_lbl.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.icon_lbl.setStyleSheet("background: transparent; border: none;")

        self.text_lbl = QLabel("")
        self.text_lbl.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.text_lbl.setStyleSheet("font-size: 13px; background: transparent; border: none;")

        lay.addWidget(self.hid_lbl)
        lay.addWidget(self.icon_lbl, 1)
        lay.addWidget(self.text_lbl)

    def update_from_cfg(self, cfg: ButtonCfg, selected: bool) -> None:
        self.setChecked(selected)
        self.hid_lbl.setText(f"B{cfg.hid + 1}" if cfg.hid >= 0 else "")
        self.text_lbl.setText(cfg.label)
        fg = "#0A0A0A" if selected else "#EBEBEB"
        sub = "#3A3A3A" if selected else "#888888"
        self.text_lbl.setStyleSheet(f"color: {fg}; font-size: 13px; background: transparent; border: none;")
        self.hid_lbl.setStyleSheet(f"color: {sub}; font-size: 10px; background: transparent; border: none;")

        img: QImage | None = None
        if cfg.icon_src and Path(cfg.icon_src).is_file():
            img = render_icon_to_qimage(cfg.icon_src, 44)
        elif cfg.icon_file:
            img = read_etdi_qimage(ICONS_OUT_DIR / cfg.icon_file)

        if img is not None:
            tint_hex = "0A0A0A" if (selected and cfg.tint) else cfg.color
            self.icon_lbl.setPixmap(make_tinted_pixmap(img, tint_hex, cfg.tint, 44))
            self.icon_lbl.show()
        else:
            self.icon_lbl.clear()
            self.icon_lbl.hide()


class CompanionWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle("EuroTruckDash Companion")
        self.resize(980, 560)

        self.pages: list[PageCfg] = load_config()
        self.cur_page_idx = 0
        self.cur_btn_idx = 0
        self._updating_ui = False

        root = QWidget()
        self.setCentralWidget(root)
        outer = QVBoxLayout(root)
        outer.setContentsMargins(12, 12, 12, 12)
        outer.setSpacing(10)

        # Top toolbar: page management + SSH host + Save / Push
        top = QHBoxLayout()
        top.setSpacing(8)

        self.page_combo = QComboBox()
        self.page_combo.currentIndexChanged.connect(self._on_page_changed)
        top.addWidget(QLabel("Page:"))
        top.addWidget(self.page_combo, 1)

        self.page_name_edit = QLineEdit()
        self.page_name_edit.setPlaceholderText("Page name")
        self.page_name_edit.setMaximumWidth(160)
        self.page_name_edit.textEdited.connect(self._on_page_name_edited)
        top.addWidget(self.page_name_edit)

        add_btn = QPushButton("+ Page")
        add_btn.clicked.connect(self._add_page)
        del_btn = QPushButton("- Page")
        del_btn.clicked.connect(self._delete_page)
        top.addWidget(add_btn)
        top.addWidget(del_btn)

        top.addSpacing(12)
        top.addWidget(QLabel("Host:"))
        self.host_edit = QLineEdit("wave2")
        self.host_edit.setMaximumWidth(120)
        top.addWidget(self.host_edit)

        map_btn = QPushButton("Map Export...")
        map_btn.clicked.connect(self._open_map_export)
        top.addWidget(map_btn)
        save_btn = QPushButton("Save")
        save_btn.clicked.connect(self._save)
        push_btn = QPushButton("Push to Phone")
        push_btn.setObjectName("primaryBtn")
        push_btn.clicked.connect(self._push_to_phone)
        top.addWidget(save_btn)
        top.addWidget(push_btn)
        outer.addLayout(top)

        # Main split: 3x4 grid + right inspector
        main = QHBoxLayout()
        main.setSpacing(12)

        grid_widget = QWidget()
        grid_lay = QGridLayout(grid_widget)
        grid_lay.setContentsMargins(0, 0, 0, 0)
        grid_lay.setSpacing(6)
        self.grid_widgets: list[GridButtonWidget] = []
        for i in range(GRID_BTN_COUNT):
            w = GridButtonWidget(i, self._select_button)
            self.grid_widgets.append(w)
            grid_lay.addWidget(w, i // GRID_COLS, i % GRID_COLS)
        main.addWidget(grid_widget, 3)

        # Inspector
        inspector = QWidget()
        inspector.setMinimumWidth(260)
        inspector.setStyleSheet("background-color: #141414; border: 1px solid #3A3A3A;")
        ins_outer = QVBoxLayout(inspector)
        ins_outer.setContentsMargins(12, 12, 12, 12)
        ins_outer.setSpacing(10)

        self.ins_title = QLabel("BUTTON 1")
        self.ins_title.setStyleSheet("font-size: 15px; font-weight: bold; border: none;")
        ins_outer.addWidget(self.ins_title)

        form = QFormLayout()
        form.setSpacing(8)

        self.label_edit = QLineEdit()
        self.label_edit.setMaxLength(23)
        self.label_edit.textEdited.connect(self._on_inspector_changed)
        form.addRow("Label:", self.label_edit)

        self.hid_combo = QComboBox()
        self.hid_combo.addItem("Unassigned", -1)
        for h in range(16):
            self.hid_combo.addItem(f"Button {h + 1}", h)
        self.hid_combo.currentIndexChanged.connect(self._on_inspector_changed)
        form.addRow("HID:", self.hid_combo)

        self.preset_combo = QComboBox()
        self.preset_combo.addItem("-- Preset SVG --", "")
        if PRESET_ICONS_DIR.is_dir():
            for svg in sorted(PRESET_ICONS_DIR.glob("*.svg")):
                self.preset_combo.addItem(svg.stem.capitalize(), str(svg))
        self.preset_combo.currentIndexChanged.connect(self._on_preset_selected)
        form.addRow("Preset:", self.preset_combo)

        icon_row = QHBoxLayout()
        browse_btn = QPushButton("Browse SVG/PNG")
        browse_btn.clicked.connect(self._browse_icon)
        clear_btn = QPushButton("Clear")
        clear_btn.clicked.connect(self._clear_icon)
        icon_row.addWidget(browse_btn, 1)
        icon_row.addWidget(clear_btn)
        form.addRow("Icon:", icon_row)

        self.tint_check = QCheckBox("Monochrome tint")
        self.tint_check.setStyleSheet("border: none;")
        self.tint_check.stateChanged.connect(self._on_inspector_changed)
        form.addRow("", self.tint_check)

        self.color_btn = QPushButton("#EBEBEB")
        self.color_btn.clicked.connect(self._pick_color)
        form.addRow("Color:", self.color_btn)

        ins_outer.addLayout(form)
        ins_outer.addStretch(1)
        main.addWidget(inspector, 1)
        outer.addLayout(main, 1)

        self.status = QStatusBar()
        self.setStatusBar(self.status)
        self.status.showMessage(f"Config: {CONFIG_DIR / 'buttons.conf'}")

        self._refresh_page_combo()
        self._refresh_grid()
        self._refresh_inspector()

    def _cur_page(self) -> PageCfg:
        return self.pages[self.cur_page_idx]

    def _cur_btn(self) -> ButtonCfg:
        return self._cur_page().buttons[self.cur_btn_idx]

    def _refresh_page_combo(self) -> None:
        self._updating_ui = True
        self.page_combo.clear()
        for i, pg in enumerate(self.pages):
            self.page_combo.addItem(f"{i + 1}: {pg.name}")
        self.page_combo.setCurrentIndex(self.cur_page_idx)
        self.page_name_edit.setText(self._cur_page().name)
        self._updating_ui = False

    def _refresh_grid(self) -> None:
        pg = self._cur_page()
        for i, w in enumerate(self.grid_widgets):
            w.update_from_cfg(pg.buttons[i], i == self.cur_btn_idx)

    def _refresh_inspector(self) -> None:
        self._updating_ui = True
        b = self._cur_btn()
        self.ins_title.setText(f"BUTTON {self.cur_btn_idx + 1}  (R{self.cur_btn_idx // GRID_COLS + 1}C{self.cur_btn_idx % GRID_COLS + 1})")
        self.label_edit.setText(b.label)
        hid_idx = 0 if b.hid < 0 else (b.hid + 1)
        self.hid_combo.setCurrentIndex(hid_idx)
        self.tint_check.setChecked(b.tint)
        self.color_btn.setText(f"#{b.color.lstrip('#').upper()}")
        self.preset_combo.setCurrentIndex(0)
        self._updating_ui = False

    def _on_page_changed(self, idx: int) -> None:
        if self._updating_ui or idx < 0 or idx >= len(self.pages):
            return
        self.cur_page_idx = idx
        self.page_name_edit.setText(self._cur_page().name)
        self._refresh_grid()
        self._refresh_inspector()

    def _on_page_name_edited(self, text: str) -> None:
        if self._updating_ui:
            return
        self._cur_page().name = text.strip() or f"PAGE {self.cur_page_idx + 1}"
        self.page_combo.setItemText(self.cur_page_idx, f"{self.cur_page_idx + 1}: {self._cur_page().name}")

    def _add_page(self) -> None:
        if len(self.pages) >= MAX_PAGES:
            QMessageBox.information(self, "Limit", f"Maximum of {MAX_PAGES} pages supported.")
            return
        name, ok = QInputDialog.getText(self, "New Page", "Page name:", text=f"PAGE {len(self.pages) + 1}")
        if not ok:
            return
        self.pages.append(PageCfg(name=name.strip() or f"PAGE {len(self.pages) + 1}"))
        self.cur_page_idx = len(self.pages) - 1
        self._refresh_page_combo()
        self._refresh_grid()
        self._refresh_inspector()

    def _delete_page(self) -> None:
        if len(self.pages) <= 1:
            return
        del self.pages[self.cur_page_idx]
        if self.cur_page_idx >= len(self.pages):
            self.cur_page_idx = len(self.pages) - 1
        self._refresh_page_combo()
        self._refresh_grid()
        self._refresh_inspector()

    def _select_button(self, idx: int) -> None:
        self.cur_btn_idx = idx
        self._refresh_grid()
        self._refresh_inspector()

    def _on_inspector_changed(self) -> None:
        if self._updating_ui:
            return
        b = self._cur_btn()
        b.label = self.label_edit.text()
        b.hid = int(self.hid_combo.currentData())
        b.tint = self.tint_check.isChecked()
        self._refresh_grid()

    def _on_preset_selected(self, idx: int) -> None:
        if self._updating_ui or idx <= 0:
            return
        src = str(self.preset_combo.currentData())
        if src:
            b = self._cur_btn()
            b.icon_src = src
            self._refresh_grid()
            self.status.showMessage(f"Assigned icon: {Path(src).name}")

    def _browse_icon(self) -> None:
        path, _ = QFileDialog.getOpenFileName(
            self,
            "Choose Button Icon",
            str(PRESET_ICONS_DIR if PRESET_ICONS_DIR.is_dir() else REPO_ROOT),
            "Icons (*.svg *.png *.jpg *.jpeg *.bmp);;All Files (*)",
        )
        if not path:
            return
        self._cur_btn().icon_src = path
        self._refresh_grid()
        self.status.showMessage(f"Assigned icon: {Path(path).name}")

    def _clear_icon(self) -> None:
        b = self._cur_btn()
        b.icon_src = ""
        b.icon_file = ""
        self._refresh_grid()

    def _pick_color(self) -> None:
        b = self._cur_btn()
        col = QColorDialog.getColor(QColor(f"#{b.color}"), self, "Icon Color")
        if col.isValid():
            b.color = col.name().lstrip("#").upper()
            self.color_btn.setText(f"#{b.color}")
            self._refresh_grid()

    def _open_map_export(self) -> None:
        try:
            import map_exporter
        except ImportError:
            from companion import map_exporter

        dlg = QDialog(self)
        dlg.setWindowTitle("Export ETS2 Map & Ferry Data")
        dlg.resize(560, 380)
        lay = QVBoxLayout(dlg)

        form = QFormLayout()
        game_edit = QLineEdit(str(map_exporter.DEFAULT_GAME_DIR))
        mod_edit = QLineEdit(str(map_exporter.DEFAULT_MOD_DIR))
        push_chk = QCheckBox("Push to phone & hot-reload after export")
        push_chk.setChecked(True)
        form.addRow("ETS2 Dir:", game_edit)
        form.addRow("Mod Dir:", mod_edit)
        form.addRow("", push_chk)
        lay.addLayout(form)

        log_box = QPlainTextEdit()
        log_box.setReadOnly(True)
        lay.addWidget(log_box, 1)

        btn_row = QHBoxLayout()
        run_btn = QPushButton("Export Now")
        run_btn.setObjectName("primaryBtn")
        close_btn = QPushButton("Close")
        btn_row.addStretch(1)
        btn_row.addWidget(run_btn)
        btn_row.addWidget(close_btn)
        lay.addLayout(btn_row)

        def _append(msg: str) -> None:
            log_box.appendPlainText(msg)
            QApplication.processEvents()

        def _run() -> None:
            run_btn.setEnabled(False)
            log_box.clear()
            try:
                gdir = Path(game_edit.text().strip())
                mdir = Path(mod_edit.text().strip())
                out_dir = CONFIG_DIR / "map"
                ports, conns = map_exporter.export_ferries(
                    gdir, mdir if mdir.is_dir() else None, out_dir, log=_append
                )
                segs = map_exporter.export_roads(
                    gdir, mdir if mdir.is_dir() else None, out_dir, log=_append
                )
                if push_chk.isChecked():
                    host = self.host_edit.text().strip() or "wave2"
                    map_exporter.push_map_to_device(out_dir, remote=host, log=_append)
                self.status.showMessage(
                    f"Exported {segs} roads & {conns} ferry routes across {ports} ports"
                )
            except Exception as exc:
                _append(f"ERROR: {exc}")
                QMessageBox.critical(dlg, "Export failed", str(exc))
            finally:
                run_btn.setEnabled(True)

        run_btn.clicked.connect(_run)
        close_btn.clicked.connect(dlg.close)
        dlg.exec()

    def _save(self) -> bool:
        try:
            path = save_config(self.pages)
            self.status.showMessage(f"Saved {path}")
            return True
        except Exception as exc:
            QMessageBox.critical(self, "Save failed", str(exc))
            return False

    def _push_to_phone(self) -> None:
        if not self._save():
            return
        host = self.host_edit.text().strip() or "wave2"
        self.status.showMessage(f"Pushing config to {host}...")
        QApplication.processEvents()
        try:
            subprocess.run(
                ["ssh", host, "mkdir -p ~/EuroTruckDash/config/icons"],
                check=True,
                timeout=15,
            )
            subprocess.run(
                ["scp", "-r", str(CONFIG_DIR / "buttons.conf"), str(CONFIG_DIR / "icons"), f"{host}:~/EuroTruckDash/config/"],
                check=True,
                timeout=30,
            )
            subprocess.run(
                ["ssh", host, "for p in $(pidof eurotruck-dash 2>/dev/null || true); do kill -USR1 $p; done"],
                check=True,
                timeout=10,
            )
            self.status.showMessage(f"Pushed & hot-reloaded on {host}!")
        except Exception as exc:
            QMessageBox.critical(self, "Push failed", f"Could not push to {host}:\n{exc}")
            self.status.showMessage(f"Push failed: {exc}")


def main() -> int:
    app = QApplication(sys.argv)
    app.setStyleSheet(DARK_STYLESHEET)
    win = CompanionWindow()
    win.show()
    return app.exec()


if __name__ == "__main__":
    raise SystemExit(main())
