#!/usr/bin/env python3
"""Install the drawings under names without -symbolic, for Qt and KDE apps, and
links to the colored folders of Papirus.

    install_plain.py ICONS_DIR      (run by Meson; honors DESTDIR)

Writes ICONS_DIR/{Intide,Intide-Dark}/plain/SIZE. KDE apps recolor these icons,
others show them in the color written here, that of Papirus. Sizes above 16px get
a margin, as in Breeze, so that the lines stay 1px thin.

ICONS_DIR/{Intide,Intide-Dark}/folders/SIZE links to Papirus, see folders.py. Papirus
need not be installed at build time, but without it apps show broken folder icons.
"""
import os
from pathlib import Path
import re
import sys

sys.dont_write_bytecode = True
import folders  # noqa: E402
import glyphs  # noqa: E402

SOURCE = Path(__file__).resolve().parents[2] / "data/icon-themes/Intide/symbolic"
COLORS = {"Intide": "#444444", "Intide-Dark": "#dfdfdf"}
SIZES = (16, 22, 24)
SCALES = (2, 3)


def plain(svg, size, color):
    x, y, width, height = map(float, re.search(r'viewBox="([^"]+)"', svg)[1].split())
    margin = (size - 16) / 2 * width / 16
    box = " ".join(f"{v:g}" for v in (x - margin, y - margin, width + 2 * margin, height + 2 * margin))
    head = f'width="{size}" height="{size}" viewBox="{box}"'
    return re.sub(r'width="16" height="16" viewBox="[^"]+"', head, svg, count=1).replace("#808080", color)


def install(icons):
    for theme, color in COLORS.items():
        for size in SIZES:
            directory = icons / theme / "plain" / str(size)
            directory.mkdir(parents=True, exist_ok=True)
            for name in glyphs.PLAIN + (glyphs.PLAIN_16 if size == 16 else []):
                svg = (SOURCE / f"{name}-symbolic.svg").read_text()
                (directory / f"{name}.svg").write_text(plain(svg, size, color))
            for scale in SCALES:
                link = directory.with_name(f"{size}@{scale}x")
                link.unlink(missing_ok=True)
                link.symlink_to(str(size))
        drawings = {str(size): size for size in folders.SIZES}
        drawings.update({f"{size}@{scale}x": drawing for (size, scale), drawing in folders.SCALED.items()})
        for path, size in drawings.items():
            directory = icons / theme / "folders" / path
            directory.mkdir(parents=True, exist_ok=True)
            for name, target in folders.links():
                link = directory / f"{name}.svg"
                link.unlink(missing_ok=True)
                link.symlink_to(f"../../papirus/{size}x{size}/places/{target}.svg")


if __name__ == "__main__":
    target = Path(sys.argv[1])
    destdir = os.environ.get("DESTDIR")
    install(Path(destdir) / target.relative_to("/") if destdir else target)
