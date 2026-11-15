#!/usr/bin/env python3
"""Private real-SSD shadow proof: light client backdrop, steady/open/close corners."""
import argparse
import json
import math
import os
from pathlib import Path
import queue
import shutil
import subprocess
import threading
import time
from PIL import Image

HERE = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--binary', type=Path, required=True)
parser.add_argument('--output', type=Path, required=True)
parser.add_argument('--renderer', choices=['pixman', 'gles2'], default='pixman')
parser.add_argument('--theme', choices=['WFDE', 'WFDE-Dark'], default='WFDE')
parser.add_argument('--outline', action='store_true')
args = parser.parse_args()
OUT = args.output.resolve(); OUT.mkdir(parents=True, exist_ok=True)
runtime = OUT / 'runtime'; runtime.mkdir(mode=0o700, exist_ok=True)
config = OUT / 'config'; config.mkdir(exist_ok=True)
data = OUT / 'data'
shutil.copytree(HERE.parent.parent / 'data/labwc/themes' / args.theme,
                data / 'themes' / args.theme, dirs_exist_ok=True)
settings = dict(line.split(':', 1) for line in
                (data / 'themes' / args.theme / 'labwc/themerc').read_text().splitlines()
                if ':' in line and not line.lstrip().startswith('#'))
shadow_size = int(settings['window.active.shadow.size'])
shadow_color = settings['window.active.shadow.color'].strip().removeprefix('#')
assert shadow_color[:6] == '000000', 'reference uses the two pinned black-shadow themes'
inset = int(shadow_size * .3)
# Independent original 1x Gaussian at pixel-centre distance .5 from both edges.
coordinate = math.floor(inset - .5)
profile = math.exp(-((coordinate / (shadow_size + inset)) ** 2) / .09)
shadow_alpha = int(int(shadow_color[6:8], 16) * profile * profile) / 255
front_rule = 'serverDecoration="no" outlineFrame="yes"' if args.outline else 'serverDecoration="yes"'
(config / 'rc.xml').write_text(f'''<labwc_config>
<core><windowAnimations>yes</windowAnimations></core>
<theme><name>{args.theme}</name><cornerRadius>12</cornerRadius><dropShadows>yes</dropShadows></theme>
<placement><policy>center</policy></placement>
<windowRules><windowRule identifier="shadow-back" serverDecoration="yes" />
<windowRule identifier="shadow-front" {front_rule} /></windowRules>
</labwc_config>''')
for name in ('autostart', 'shutdown', 'environment'): (config / name).write_text('')
protocols = [('xdg-shell', Path('/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml')),
             ('foreign', next((HERE / 'src').glob('labwc-97*/subprojects/wlroots/protocol/wlr-foreign-toplevel-management-unstable-v1.xml')))]
for name, xml in protocols:
    subprocess.run(['wayland-scanner', 'client-header', str(xml), str(OUT / f'{name}-client-protocol.h')], check=True)
    subprocess.run(['wayland-scanner', 'private-code', str(xml), str(OUT / f'{name}-protocol.c')], check=True)
subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(OUT),
                str(HERE / 'smoke-animation-client.c'), *[str(OUT / f'{n}-protocol.c') for n, _ in protocols],
                '-lwayland-client', '-o', str(OUT / 'client')], check=True)
env = dict(os.environ)
for key in ('WAYLAND_DISPLAY', 'DISPLAY', 'DBUS_SESSION_BUS_ADDRESS'): env.pop(key, None)
env.update(XDG_RUNTIME_DIR=str(runtime), XDG_CONFIG_HOME=str(config), XDG_DATA_HOME=str(data),
           GSETTINGS_BACKEND='memory', WLR_BACKENDS='headless', WLR_HEADLESS_OUTPUTS='1',
           WLR_RENDERER=args.renderer, LIBGL_ALWAYS_SOFTWARE='1', LIBSEAT_BACKEND='noop')
processes = []; threads = []; samples = []


def start(command, name, extra=None, stdin=None):
    events = queue.Queue()
    process = subprocess.Popen(command, env=env | (extra or {}), stdin=stdin,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
    processes.append(process)
    def drain():
        with (OUT / f'{name}.log').open('w') as log:
            for line in process.stdout:
                log.write(line); log.flush(); events.put(line.strip())
    thread = threading.Thread(target=drain, daemon=True); thread.start(); threads.append(thread)
    return process, events


def wait(events, match):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        line = events.get(timeout=max(.01, deadline-time.monotonic()))
        if match(line): return line
    raise TimeoutError('private event')


def send(client, command): client.stdin.write(command); client.stdin.flush()


def shot(name):
    path = OUT / f'{name}.png'
    subprocess.run(['grim', str(path)], env=env, check=True, timeout=5,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return Image.open(path).convert('RGB')


def sample(name, image):
    # Background client's marker is at the screen top, outside this crop.
    points = [(x, y) for y in range(285, 550) for x in range(450, 850)
              if (lambda c: c[0] > c[1]+20 and c[0] > c[2]+20)(image.getpixel((x, y))) ]
    assert points, 'foreground marker/ghost missing'
    cx = min(x for x, _ in points)-20; cy = min(y for _, y in points)-20
    hole = image.getpixel((cx, cy+179))
    below = image.getpixel((cx, cy+183))
    top = image.getpixel((cx, cy if args.outline else cy-30))
    body = image.getpixel((cx+150, cy+90))
    # Recover actual whole-window snapshot opacity from the opaque client body,
    # not wall-clock timing; both cutouts have zero client/border coverage.
    opacity = (221 - body[0]) / (221 - 102)
    expected = round(221 * (1 - shadow_alpha * opacity))
    record = dict(case=name, client_origin=[cx, cy], bottom_cutout=hole,
                  adjacent_shadow=below, top_cutout=top, body=body,
                  opacity=opacity, gaussian_expected=expected,
                  gaussian_bottom_error=max(abs(c-expected) for c in hole),
                  gaussian_top_error=max(abs(c-expected) for c in top),
                  missing_bottom_shadow=min(hole) >= 220 and min(below) < 218)
    samples.append(record); print(json.dumps(record), flush=True)


try:
    compositor, ready = start([str(args.binary.resolve()), '-d', '-C', str(config)], 'compositor')
    env['WAYLAND_DISPLAY'] = wait(ready, lambda s: 'WAYLAND_DISPLAY=' in s).split('WAYLAND_DISPLAY=')[-1]
    back, back_events = start([str(OUT / 'client')], 'back',
                             {'WFDE_TEST_APP_ID': 'shadow-back', 'WFDE_TEST_COLOR': 'dddddd'}, subprocess.PIPE)
    wait(back_events, lambda s: s.startswith('paint ')); send(back, 'm')
    wait(back_events, lambda s: s.startswith('paint 1280 ')); time.sleep(.30)
    front, events = start([str(OUT / 'client')], 'front',
                         {'WFDE_TEST_APP_ID': 'shadow-front', 'WFDE_TEST_COLOR': '666666'}, subprocess.PIPE)
    wait(events, lambda s: s.startswith('paint ')); time.sleep(.03)
    sample('open-mid', shot('open-mid'))
    time.sleep(.30); sample('steady', shot('steady'))
    send(front, 'q'); assert front.wait(timeout=5) == 0
    sample('close-mid', shot('close-mid'))
    time.sleep(.16); shot('close-end')
    (OUT / 'samples.json').write_text(json.dumps(samples, indent=2) + '\n')
    assert all(s['gaussian_bottom_error'] <= 2 and s['gaussian_top_error'] <= 2 for s in samples), 'real SSD cutouts disagree with independent Gaussian and coherent snapshot opacity (see samples.json)'
    assert not any(s['missing_bottom_shadow'] for s in samples), 'real SSD square shadow hole exposed by rounded bottom (see samples.json)'
    print(f'PASS {args.renderer} {args.theme} outline={args.outline}: independent real SSD Gaussian/top identity in steady/open/close')
finally:
    for process in reversed(processes):
        if process.poll() is None:
            process.terminate()
            try: process.wait(timeout=3)
            except subprocess.TimeoutExpired: process.kill(); process.wait(timeout=3)
    for thread in threads: thread.join(timeout=3)
    assert all(p.poll() is not None for p in processes)
