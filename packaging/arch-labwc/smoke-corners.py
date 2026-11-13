#!/usr/bin/env python3
"""Optional isolated pixel smoke: built labwc, foot, grim, Python Pillow. No install."""
import os
from pathlib import Path
import queue
import subprocess
import threading
import time

from PIL import Image

HERE = Path(__file__).resolve().parent
OUT = HERE / 'build/pixel-smoke'
OUT.mkdir(parents=True, exist_ok=True)
runtime = OUT / 'runtime'
runtime.mkdir(mode=0o700, exist_ok=True)
config = OUT / 'config'
config.mkdir(exist_ok=True)
data = OUT / 'data'
theme = data / 'themes/corner-smoke/openbox-3'
theme.mkdir(parents=True, exist_ok=True)
(theme / 'themerc').write_text('''border.width: 1
window.titlebar.height: 30
window.titlebar.height.maximized: 23
window.button.width: 46
window.button.icon.size: 10
window.button.spacing: 0
window.titlebar.padding.width: 0
window.titlebar.padding.height: 0
window.active.border.color: #ffffff
window.inactive.border.color: #ffffff
window.active.title.bg.color: #ffffff
window.inactive.title.bg.color: #ffffff
window.active.label.text.color: #000000
window.inactive.label.text.color: #000000
''')
(config / 'rc.xml').write_text('''<?xml version="1.0"?>
<labwc_config>
<theme><name>corner-smoke</name><cornerRadius>12</cornerRadius>
<dropShadows>no</dropShadows><titlebar><layout></layout></titlebar></theme>
<placement><policy>center</policy></placement>
<windowRules><windowRule identifier="corner-tiled">
<action name="SnapToEdge" direction="right" /></windowRule></windowRules>
</labwc_config>
''')
for filename in ('autostart', 'shutdown', 'environment'):
    (config / filename).write_text('')
env = dict(os.environ)
for key in ('WAYLAND_DISPLAY', 'DISPLAY', 'DBUS_SESSION_BUS_ADDRESS'):
    env.pop(key, None)
env.update(XDG_RUNTIME_DIR=str(runtime), XDG_CONFIG_HOME=str(config),
           XDG_DATA_HOME=str(data), WLR_BACKENDS='headless',
           WLR_HEADLESS_OUTPUTS='1', WLR_RENDERER='pixman', LIBSEAT_BACKEND='noop')
ready = queue.Queue()


def drain_log(process):
    with (OUT / 'compositor.log').open('w') as log:
        for line in process.stdout:
            log.write(line)
            log.flush()
            if 'WAYLAND_DISPLAY=' in line:
                ready.put(line.strip().split('WAYLAND_DISPLAY=')[-1])


def stop(process):
    if process is None:
        return
    process.terminate()
    try:
        process.wait(timeout=3)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()


binary = HERE / 'pkg/labwc-wfde/usr/bin/labwc'
client = None
compositor = subprocess.Popen([str(binary), '-d', '-C', str(config)], env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
thread = threading.Thread(target=drain_log, args=(compositor,), daemon=True)
thread.start()
try:
    env['WAYLAND_DISPLAY'] = ready.get(timeout=5)
    for case, args in [('floating', []), ('maximized', ['-m']),
                       ('tiled', ['-a', 'corner-tiled']), ('fullscreen', ['-F'])]:
        with (OUT / f'{case}-foot.log').open('w') as clientlog:
            client = subprocess.Popen(['foot', '-c', '/dev/null', '-o',
                'csd.preferred=server', '-o', 'colors-dark.background=ffffff',
                '-w', '300x200', '-H', *args, '/usr/bin/true'], env=env,
                stdout=clientlog, stderr=clientlog)
            deadline = time.monotonic() + 12
            while time.monotonic() < deadline:
                imagepath = OUT / f'{case}.png'
                subprocess.run(['grim', str(imagepath)], env=env, check=True,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=3)
                image = Image.open(imagepath).convert('RGB')
                pixels = image.load()
                points = [(x, y) for y in range(image.height) for x in range(image.width)
                          if pixels[x, y] == (255, 255, 255)]
                if not points:
                    continue
                x0, y0 = min(x for x, y in points), min(y for x, y in points)
                x1, y1 = max(x for x, y in points), max(y for x, y in points)
                if case == 'floating':
                    size_ok = x1 - x0 == 301 and 200 <= y1 - y0 <= 250
                else:
                    size_ok = (x0, y0, x1, y1) == (
                        640 if case == 'tiled' else 0, 0, 1279, 719)
                if not size_ok:
                    continue
                checks = []
                for x, dx in ((x0, 1), (x1, -1)):
                    for y, dy in ((y0, 1), (y1, -1)):
                        white = (255, 255, 255)
                        if case == 'floating':
                            # The inset point is inside the client at the bottom,
                            # so this rejects decoration-only corner painting.
                            checks += [pixels[x, y] != white,
                                       pixels[x + dx, y + dy] != white,
                                       pixels[x + 12 * dx, y] == white,
                                       pixels[x, y + 12 * dy] == white]
                        else:
                            checks += [pixels[x, y] == white]
                if all(checks):
                    print(f'PASS: {case} all four corners', (x0, y0, x1, y1))
                    break
            else:
                raise AssertionError(f'{case}: inspect {imagepath} and logs')
        stop(client)
        client = None
finally:
    stop(client)
    stop(compositor)
    thread.join(timeout=3)
