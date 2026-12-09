#!/usr/bin/env python3
"""Renders the app icon: ui/resources/icons/scrcpy_pro_<N>.png and app/scrcpy_pro.ico.

Run by hand after changing one of the two SVGs in ui/resources/icons/; the outputs are committed
and the build never runs this. Needs PySide6 (with QtSvg) and Pillow:
    python tools/make_icon.py
16 and 24 px come from scrcpy_pro_small.svg (no cast arcs), the other sizes from scrcpy_pro.svg.
"""
import os
import sys
from pathlib import Path

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")

from PIL import Image
from PySide6.QtCore import QRectF, Qt
from PySide6.QtGui import QGuiApplication, QImage, QPainter
from PySide6.QtSvg import QSvgRenderer

SIZES = (16, 24, 32, 48, 64, 128, 256)
SMALL_SIZES = (16, 24)

ROOT = Path(__file__).resolve().parent.parent
ICONS = ROOT / "ui" / "resources" / "icons"
ICO = ROOT / "app" / "scrcpy_pro.ico"


def render(svg: Path, size: int, out: Path) -> None:
    renderer = QSvgRenderer(str(svg))
    if not renderer.isValid():
        sys.exit(f"cannot read {svg}")
    image = QImage(size, size, QImage.Format.Format_ARGB32)
    image.fill(Qt.GlobalColor.transparent)
    painter = QPainter(image)
    painter.setRenderHint(QPainter.RenderHint.Antialiasing)
    renderer.render(painter, QRectF(0, 0, size, size))
    painter.end()
    if not image.save(str(out), "PNG"):
        sys.exit(f"cannot write {out}")


def main() -> None:
    app = QGuiApplication(sys.argv[:1])  # noqa: F841  (QSvgRenderer needs a Qt application)
    pngs = {}
    for size in SIZES:
        svg = ICONS / ("scrcpy_pro_small.svg" if size in SMALL_SIZES else "scrcpy_pro.svg")
        pngs[size] = ICONS / f"scrcpy_pro_{size}.png"
        render(svg, size, pngs[size])

    # Pillow would scale the largest image down for the other sizes; append_images makes it take
    # the frames rendered above instead, so the ICO keeps the simplified 16 and 24 px drawings.
    frames = {size: Image.open(path).convert("RGBA") for size, path in pngs.items()}
    frames[256].save(ICO, format="ICO", sizes=[(s, s) for s in SIZES],
                     append_images=[frames[s] for s in SIZES if s != 256])

    with Image.open(ICO) as ico:
        found = sorted(ico.info["sizes"])
        if found != [(s, s) for s in SIZES]:
            sys.exit(f"{ICO} holds {found}")
        small = ico.ico.getimage((16, 16)).convert("RGBA")
        if small.tobytes() != frames[16].tobytes():
            sys.exit(f"{ICO}: the 16 px frame is not scrcpy_pro_16.png")
    print(f"wrote {len(SIZES)} PNGs to {ICONS} and {ICO}")


if __name__ == "__main__":
    main()
