"""Generate WFDE's taskbar marks from the user's Wayfire matte design.

Geometry/materials adapted from ~/Downloads/generate_wayfire.py.
Run from any directory; only the two checked-in taskbar SVGs are written.
"""
from pathlib import Path
from xml.etree import ElementTree as ET

DEST = Path(__file__).resolve().parents[1] / "data/icons/hicolor/scalable/actions"
L = "M7.35 25.2 H32.65 C35.91 25.2 37.78 28.72 36.02 31.57 L23.45 52.78 C21.58 56.08 17.30 56.11 15.43 52.79 L3.96 33.19 C2.10 29.82 3.95 25.2 7.35 25.2 Z"
R = "M31.34 25.2 H56.65 C60.02 25.2 61.96 29.71 60.04 33.12 L48.62 52.79 C46.73 56.12 42.44 56.08 40.57 52.77 L27.94 31.56 C26.21 28.70 28.09 25.2 31.34 25.2 Z"
C = "M28.18 8.58 C29.89 5.48 34.11 5.48 35.82 8.58 L48.76 31.92 C50.84 35.66 48.39 39.45 44.47 39.45 H19.52 C15.60 39.45 13.14 35.66 15.23 31.92 Z"
T = "translate(0 5) translate(32 25) scale(0.88) translate(-32 -25)"
# The marks span x 2.9-61.1, y 13.2-55.6 of the 64-unit drawing. Crop to a 60-unit
# square that the mark fills edge to edge, and set it like a letter: its centre
# sits 2.5 units (1px at 24px) above the middle instead of 2.4 units below it.
VIEWBOX = "2 6.9 60 60"

GLACIER = {
    "l": ["#A4F3FD", "#5CCAEF", "#328AF0"],
    "r": ["#C1E1FF", "#9C9FF1", "#745EE8"],
    "c": ["#CAF6FB", "#8ED7F6", "#ADB0ED"],
    "border": ["#6BCADB", "#8474D6", "#7AAED5"],
}
ELECTRIC = {
    "l": ["#36ADC6", "#1776A9", "#1F4779"],
    "r": ["#A572D9", "#734DB6", "#4B428E"],
    "c": ["#5FCFE0", "#5685DF", "#7B6BCD"],
    "border": ["#4ED9E2", "#A389DC", "#69B6DF"],
}


def mix_palette(base, other, amount):
    def mix(a, b):
        channels = [round(int(a[i:i + 2], 16) * (1 - amount) + int(b[i:i + 2], 16) * amount)
                    for i in (1, 3, 5)]
        return "#" + "".join(f"{channel:02X}" for channel in channels)
    return {key: [mix(a, b) for a, b in zip(colors, other[key])]
            for key, colors in base.items()}


# Keep the same cyan/violet identity; bring the two original brightnesses closer.
VARIANTS = {
    "dark": ("Glacier Shade", "grain", mix_palette(GLACIER, ELECTRIC, 0.25)),
    "light": ("Electric Mist", "smooth", mix_palette(ELECTRIC, GLACIER, 0.20)),
}


def make(mode):
    name, material, palette = VARIANTS[mode]
    defs = []
    shapes = []
    for index, (part, key, path) in enumerate((("left", "l", L), ("right", "r", R), ("center", "c", C))):
        stops = "".join(f'<stop offset="{offset}%" stop-color="{color}"/>'
                        for offset, color in zip((0, 52, 100), palette[key]))
        defs.append(f'<linearGradient id="{part}Fill" x1="8%" y1="6%" x2="89%" y2="97%">{stops}</linearGradient>')
        transform = f' transform="{T}"' if key == "c" else ""
        width = "0.6" if key == "c" else "0.5"
        shape = (f'<path d="{path}" fill="url(#{part}Fill)" fill-opacity="1" opacity="1" '
                 f'stroke="{palette["border"][index]}" stroke-width="{width}" stroke-linejoin="round"/>')
        if material == "grain":
            defs.append(f'<clipPath id="clip-{part}"><path d="{path}"/></clipPath>')
            shape += f'<path d="{path}" fill="url(#micrograin)" clip-path="url(#clip-{part})"/>'
        shapes.append(f'<g id="{part}-triangle"{transform}>{shape}</g>')
    if material == "grain":
        defs.append('<pattern id="micrograin" width="2.5" height="2.8" patternUnits="userSpaceOnUse">'
                    '<circle cx=".48" cy=".7" r=".15" fill="#fff" opacity=".13"/>'
                    '<circle cx="1.9" cy="2" r=".13" fill="#142D40" opacity=".095"/></pattern>')
    svg = (f'<svg xmlns="http://www.w3.org/2000/svg" width="256" height="256" viewBox="{VIEWBOX}" '
           f'role="img" aria-label="WFDE {name} matte mark for {mode} taskbars">\n'
           f'  <title>WFDE — {name}</title>\n'
           '  <desc>Opaque tucked Wayfire triangles with a transparent outer background.</desc>\n'
           f'  <defs>{"".join(defs)}</defs>\n  ' + "\n  ".join(shapes) + '\n</svg>\n')
    ET.fromstring(svg)
    return svg


if __name__ == "__main__":
    DEST.mkdir(parents=True, exist_ok=True)
    for mode in VARIANTS:
        path = DEST / f"wfde-logo-{mode}.svg"
        path.write_text(make(mode), encoding="utf-8")
        print(path)
