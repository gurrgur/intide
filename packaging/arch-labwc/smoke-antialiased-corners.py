#!/usr/bin/env python3
"""Isolated renderer pixels/reference/cost + before/after images. No install."""
import os
from pathlib import Path
import subprocess
import sys

from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
BUILD = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else HERE / 'src/build'
OUT = HERE / 'build/aa-smoke'
BINARY = BUILD / 'wfde-antialiased-corners'
env = dict(os.environ)
for key in ('DISPLAY', 'WAYLAND_DISPLAY', 'DBUS_SESSION_BUS_ADDRESS',
            'WFDE_TEST_RENDERER', 'WFDE_TEST_HARD_CLIP', 'WFDE_TEST_TRANSFORM'):
    env.pop(key, None)
cases = [
    ('before-pixman', {'WFDE_TEST_HARD_CLIP': '1'}),
    ('after-pixman', {}),
    ('after-gles2', {'WFDE_TEST_RENDERER': '1', 'WLR_RENDERER': 'gles2',
                      'LIBGL_ALWAYS_SOFTWARE': '1'}),
]
for transform in range(1, 8):
    cases.append((f'after-pixman-transform-{transform}', {'WFDE_TEST_TRANSFORM': str(transform)}))
    cases.append((f'after-gles2-transform-{transform}', {
        'WFDE_TEST_TRANSFORM': str(transform), 'WFDE_TEST_RENDERER': '1',
        'WLR_RENDERER': 'gles2', 'LIBGL_ALWAYS_SOFTWARE': '1'}))
for name, extra in cases:
    directory = OUT / name
    directory.mkdir(parents=True, exist_ok=True)
    with (directory / 'test.log').open('w') as log:
        subprocess.run([str(BINARY), str(directory)], env=env | extra,
                       stdout=log, stderr=subprocess.STDOUT, check=True, timeout=120)
    for source in directory.glob('*.ppm'):
        with Image.open(source) as image:
            image.save(source.with_suffix('.png'))
    print(f'PASS {name}: {directory}')

for scale in (1, 2, 1.25, 1.5):
    filename = f'corners-{scale:.2f}.png'
    panels = []
    for name in ('before-pixman', 'after-pixman'):
        with Image.open(OUT / name / filename) as image:
            box = tuple(round(value * scale) for value in (20, 20, 44, 44))
            panels.append(image.crop(box).resize((240, 240), Image.Resampling.NEAREST))
    comparison = Image.new('RGB', (480, 262), 'white')
    comparison.paste(panels[0], (0, 22))
    comparison.paste(panels[1], (240, 22))
    draw = ImageDraw.Draw(comparison)
    draw.text((5, 5), f'Hard clip {scale:g}x', fill='black')
    draw.text((245, 5), f'AA group {scale:g}x', fill='black')
    comparison.save(OUT / f'comparison-{scale:.2f}.png')
print('Vulkan AA disabled: compiled ADD support, direct-target control readback failed.')
