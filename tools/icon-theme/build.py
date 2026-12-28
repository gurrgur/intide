#!/usr/bin/env python3
"""Write data/icon-themes from glyphs.py and phosphor/.

Needs Inkscape and rsvg-convert. The result is checked in, so that building
Intide needs neither. Every icon is one or two filled paths: GTK fills any plain
path of a symbolic icon, so strokes have to become outlines.
"""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True
import folders  # noqa: E402
import glyphs  # noqa: E402
import install_plain  # noqa: E402

HERE = Path(__file__).resolve().parent
OUT = HERE.parents[1] / "data/icon-themes"
SHELL = HERE.parents[1] / "data/icons/hicolor/scalable/actions"  # for use with any icon theme
SVG = "http://www.w3.org/2000/svg"
DIM = "0.35"
GAP = 1  # px between a shape and the one that lies on it

HEAD = ('<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" viewBox="{box}">\n'
        '  <style id="current-color-scheme" type="text/css">.ColorScheme-Text {{ color: #808080; }}</style>\n')
PATH = '  <path class="ColorScheme-Text" fill="currentColor"{extra} d="{d}"/>\n'
# Papirus comes first: Adwaita leads to AdwaitaLegacy, whose old PNG icons Qt and GTK 3
# apps would get for every name without -symbolic. Papirus's own icons need the variant
# for the mode. Both themes install the same drawings, as inheriting Intide from
# Intide-Dark would lead to the light Papirus first.
THEMES = {
    "Intide": "Papirus,Adwaita,hicolor",
    "Intide-Dark": "Papirus-Dark,Papirus,Adwaita,hicolor",
}
# GTK looks for every name of an icon in one theme before it tries the next, and GLib
# adds NAME-symbolic to the names of app, file and folder icons. So the color icons
# must be in this theme, or its symbolic ones would replace them. The installed
# "papirus" is a link to the first parent (see meson.build).
COLOR = [(size, f"papirus/{size}x{size}/{context}") for size in (16, 22, 24, 32, 48, 64)
         for context in ("actions", "apps", "categories", "devices", "emblems", "mimetypes", "places", "status")]
INDEX = """[Icon Theme]
Name={name}
Comment=Thin symbolic icons for the Intide desktop
Inherits={parents}
Example=folder
FollowsColorScheme=true
Directories={directories}
ScaledDirectories={scaled}

[symbolic]
Size=16
MinSize=8
MaxSize=512
Type=Scalable
"""


def index(name, parents):
    own = [(size, f"plain/{size}") for size in install_plain.SIZES]
    own += [(size, f"folders/{size}") for size in (16, *folders.SIZES)]
    scaled = [(size, scale, f"plain/{size}@{scale}x") for size in install_plain.SIZES for scale in install_plain.SCALES]
    scaled += [(size, scale, f"folders/{size}@{scale}x") for size, scale in folders.SCALED]
    # The first directory of the right size wins, so the own drawings and folders come first.
    directories = ",".join(["symbolic", *(path for _, path in own + COLOR)])
    return (INDEX.format(name=name, parents=parents, directories=directories, scaled=",".join(p for _, _, p in scaled))
            + "".join(f"\n[{path}]\nSize={size}\nType=Fixed\n" for size, path in own + COLOR)
            + "".join(f"\n[{path}]\nSize={size}\nScale={scale}\nType=Fixed\n" for size, scale, path in scaled))


def icon(paths, box="0 0 16 16"):
    return HEAD.format(box=box) + "".join(
        PATH.format(d=d, extra=f' opacity="{opacity}"' if opacity else "") for d, opacity in paths) + "</svg>\n"


def mirror(svg):
    x, _, width, _ = map(int, re.search(r'viewBox="([^"]+)"', svg)[1].split())
    return svg.replace("<path ", f'<path transform="matrix(-1 0 0 1 {2 * x + width} 0)" ')


def tidy(d):
    d = re.sub(r"-?\d*\.?\d+(?:e-?\d+)?", lambda m: glyphs.n(float(m[0])), d)
    return re.sub(r"\s+", " ", d.replace(",", " ")).strip()


def outline(name, g, tmp):
    """Turn strokes into outlines and cut the gaps, with Inkscape."""
    body, actions = [], []

    def add(kind, strokes, fills, grow=0.0):
        """Queue shapes and merge them into one path with the id `kind`."""
        ids = []
        for d in strokes:
            ids.append(f"{kind}{len(ids)}")
            body.append(f'<path id="{ids[-1]}" d="{d}" fill="none" stroke="#000" stroke-width="{1 + 2 * grow}"'
                        ' stroke-linecap="round" stroke-linejoin="round"/>')
        if ids:
            actions.append(f"select-clear;select-by-id:{','.join(ids)};object-stroke-to-path")
        for d in fills:
            ids.append(f"{kind}{len(ids)}")
            body.append(f'<path id="{ids[-1]}" d="{d}" fill="#000"/>')
            if grow:
                ids.append(f"{kind}{len(ids)}")
                body.append(f'<path id="{ids[-1]}" d="{d}" fill="none" stroke="#000" stroke-width="{2 * grow}"'
                            ' stroke-linejoin="round"/>')
                actions.append(f"select-clear;select-by-id:{ids[-1]};object-stroke-to-path")
        if ids:
            actions.append(f"select-clear;select-by-id:{','.join(ids)};path-union")
            actions.append(f"object-set-attribute:id,{kind}")
        return bool(ids)

    layers = [k for k, s, f in (("main", g.stroke, g.fill), ("dim", g.dim, ())) if add(k, s, f)]
    for layer in layers if g.over or g.over_fill else ():
        add(f"cut{layer}", g.over, g.over_fill, GAP)
        actions.append(f"select-clear;select-by-id:{layer},cut{layer};path-difference;object-set-attribute:id,{layer}")
    if add("over", g.over, g.over_fill):
        layers.append("over")
    src, dst = tmp / f"{name}.svg", tmp / f"{name}.out.svg"
    src.write_text(f'<svg xmlns="{SVG}" width="16" height="16" viewBox="0 0 16 16">{"".join(body)}</svg>')
    actions.append(f"export-filename:{dst};export-plain-svg;export-do")
    run = subprocess.run(["inkscape", str(src), "--actions=" + ";".join(actions)], capture_output=True, text=True,
                         env={**os.environ, "INKSCAPE_PROFILE_DIR": str(tmp / "profile"), "SELF_CALL": "1"})
    found = {p.get("id"): p.get("d") for p in ET.parse(dst).iter(f"{{{SVG}}}path")} if dst.exists() else {}
    if set(found) != set(layers):
        raise SystemExit(f"{name}: expected {layers}, got {list(found)}\n{run.stderr}")
    return icon([(tidy(found[k]), DIM if k == "dim" else None) for k in layers])


def sharpness(svg):
    """How much of the icon falls on whole pixels at 16px."""
    from PIL import Image
    import io
    png = subprocess.run(["rsvg-convert", "-w16", "-h16"], input=svg.encode(), capture_output=True, check=True).stdout
    alpha = list(Image.open(io.BytesIO(png)).convert("RGBA").getchannel("A").tobytes())
    return sum(a * a for a in alpha) / (255 * sum(alpha))


def phosphor(name):
    """Phosphor draws around whole pixels, which blurs straight lines at 16px.
    Move the icon by half a pixel where that makes it clearly sharper."""
    d = re.search(r' d="([^"]+)"', (HERE / f"phosphor/{name}.svg").read_text())[1]
    choices = [icon([(d, None)], f"{x} {y} 256 256") for x in (0, -8, 8) for y in (0, -8, 8)]
    best = max(choices, key=sharpness)
    return best if sharpness(best) > sharpness(choices[0]) + 0.05 else choices[0]


def main():
    with tempfile.TemporaryDirectory(prefix="intide-icons-") as tmp, ThreadPoolExecutor(min(8, os.cpu_count())) as pool:
        tmp = Path(tmp)
        core = dict(zip(glyphs.CORE, pool.map(lambda kv: outline(*kv, tmp), glyphs.CORE.items())))
        names = sorted({*glyphs.PHOSPHOR.values(), *glyphs.QT_PHOSPHOR.values()})
        adapted = dict(zip(names, pool.map(phosphor, names)))
    icons = {**core, **{k: core[v] for k, v in glyphs.SHARED.items()},
             **{k: adapted[v] for k, v in {**glyphs.PHOSPHOR, **glyphs.QT_PHOSPHOR}.items()}}
    icons.update({k: icons[v] for k, v in glyphs.QT_SHARED.items()})
    shutil.rmtree(OUT, ignore_errors=True)
    for name, parents in THEMES.items():
        (OUT / name).mkdir(parents=True)
        (OUT / name / "index.theme").write_text(index(name, parents))
    shutil.copy(HERE / "phosphor/LICENSE", OUT / "Intide/LICENSE.phosphor")
    symbolic = OUT / "Intide/symbolic"
    symbolic.mkdir()
    for name, svg in icons.items():
        (symbolic / f"{name}-symbolic.svg").write_text(svg)
    for name, other in glyphs.RTL.items():
        (symbolic / f"{name}-symbolic-rtl.svg").write_text(icons[other])
    for name in glyphs.MIRRORED:
        (symbolic / f"{name}-symbolic-rtl.svg").write_text(mirror(icons[name]))
    for name in ("start", "taskview"):
        shutil.copy(symbolic / f"intide-{name}-symbolic.svg", SHELL)
    print(f"{len(icons)} icons: {len(core)} own drawings, {len(adapted)} from Phosphor")


if __name__ == "__main__":
    main()
