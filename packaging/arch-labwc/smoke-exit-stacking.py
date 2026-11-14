#!/usr/bin/env python3
"""Owned private compositor: overlapping-window exit tails, layer/workspace boundaries."""
import argparse
import os
from pathlib import Path
import queue
import shutil
import subprocess
import threading
import time
from PIL import Image, ImageChops

HERE = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--binary', type=Path, required=True)
parser.add_argument('--output', type=Path, required=True)
parser.add_argument('--renderer', choices=['pixman', 'gles2'], default='pixman')
args = parser.parse_args()
OUT = args.output.resolve(); OUT.mkdir(parents=True, exist_ok=True)
runtime = OUT / 'runtime'; runtime.mkdir(mode=0o700, exist_ok=True)
config = OUT / 'config'; config.mkdir(exist_ok=True)
data = OUT / 'data'
shutil.copytree(HERE.parent.parent / 'data/labwc/themes/WFDE', data / 'themes/WFDE', dirs_exist_ok=True)
(config / 'rc.xml').write_text('''<labwc_config>
<core><windowAnimations>yes</windowAnimations></core>
<theme><name>WFDE</name><cornerRadius>12</cornerRadius><dropShadows>yes</dropShadows></theme>
<placement><policy>center</policy></placement>
<desktops><popupTime>0</popupTime><names><name>one</name><name>two</name></names></desktops>
<windowRules>
<windowRule identifier="exit-*" serverDecoration="yes" />
<windowRule identifier="exit-above"><action name="ToggleAlwaysOnTop" /></windowRule>
<windowRule identifier="exit-other"><action name="SendToDesktop" to="2" follow="no" /></windowRule>
</windowRules></labwc_config>''')
for name in ('autostart', 'shutdown', 'environment'):
    (config / name).write_text('')
protocols = [('xdg-shell', Path('/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml')),
             ('foreign', next((HERE / 'src').glob('labwc-97*/subprojects/wlroots/protocol/wlr-foreign-toplevel-management-unstable-v1.xml')))]
for name, xml in protocols:
    subprocess.run(['wayland-scanner', 'client-header', str(xml), str(OUT / f'{name}-client-protocol.h')], check=True)
    subprocess.run(['wayland-scanner', 'private-code', str(xml), str(OUT / f'{name}-protocol.c')], check=True)
subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(OUT),
                str(HERE / 'smoke-animation-client.c'), *[str(OUT / f'{n}-protocol.c') for n, _ in protocols],
                '-lwayland-client', '-o', str(OUT / 'client')], check=True)
env = dict(os.environ)
for key in ('WAYLAND_DISPLAY', 'DISPLAY', 'DBUS_SESSION_BUS_ADDRESS'):
    env.pop(key, None)
env.update(XDG_RUNTIME_DIR=str(runtime), XDG_CONFIG_HOME=str(config), XDG_DATA_HOME=str(data),
           GSETTINGS_BACKEND='memory', WLR_BACKENDS='headless', WLR_HEADLESS_OUTPUTS='1',
           WLR_RENDERER=args.renderer, LIBGL_ALWAYS_SOFTWARE='1', LIBSEAT_BACKEND='noop')
processes = []; threads = []; failures = []


def start(command, label, extra=None, stdin=None):
    events = queue.Queue()
    process = subprocess.Popen(command, env=env | (extra or {}), stdin=stdin,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
    processes.append(process)
    def drain():
        with (OUT / f'{label}.log').open('w') as log:
            for line in process.stdout:
                log.write(line); log.flush(); events.put(line.strip())
    thread = threading.Thread(target=drain, daemon=True); thread.start(); threads.append(thread)
    return process, events


def wait(events, match):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        line = events.get(timeout=max(.01, deadline-time.monotonic()))
        if match(line): return line
    raise TimeoutError('private client/compositor event')


def send(client, command):
    client.stdin.write(command); client.stdin.flush()


def client(name, color):
    process, events = start([str(OUT / 'client')], name,
                           {'WFDE_TEST_APP_ID': name, 'WFDE_TEST_COLOR': color}, subprocess.PIPE)
    wait(events, lambda s: s.startswith('paint ')); return process, events


def shot(name):
    path = OUT / f'{name}.png'
    subprocess.run(['grim', str(path)], env=env, check=True, timeout=5,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return Image.open(path).convert('RGB')


def check(name, condition, detail):
    print(('PASS' if condition else 'FAIL'), name, detail, flush=True)
    if not condition: failures.append((name, detail))


try:
    compositor, ready = start([str(args.binary.resolve()), '-d', '-C', str(config)], 'compositor')
    env['WAYLAND_DISPLAY'] = wait(ready, lambda s: 'WAYLAND_DISPLAY=' in s).split('WAYLAND_DISPLAY=')[-1]
    empty = shot('empty')
    behind, behind_events = client('exit-behind', '0000ff')
    other, other_events = client('exit-other', '00ff00')
    time.sleep(.30)
    front, events = client('exit-front', 'ff0000'); time.sleep(.30)
    check('front initially red', shot('front').getpixel((640, 360)) == (255, 0, 0), 'two ordinary overlapping windows')
    send(front, 'n'); wait(events, lambda s: s.startswith('state minimized=1'))
    pixel = shot('minimize-mid').getpixel((640, 360))
    check('minimize tail survives focus/raise', pixel[0] > 10, pixel)
    time.sleep(.16)
    check('minimize tail ends', shot('minimize-end').getpixel((640, 360)) == (0, 0, 255), 'behind window blue')
    send(front, 'r'); wait(events, lambda s: s.startswith('state minimized=0 activated=1')); time.sleep(.30)
    send(front, 'q'); assert front.wait(timeout=5) == 0
    pixel = shot('close-mid').getpixel((640, 360))
    check('close tail survives focus/raise', pixel[0] > 10, pixel)
    time.sleep(.16)
    check('close tail ends', shot('close-end').getpixel((640, 360)) == (0, 0, 255), 'behind window blue')
    front, events = client('exit-front-2', 'ff0000'); time.sleep(.30)
    above, above_events = client('exit-above', '00ff00'); time.sleep(.30)
    send(front, 'n'); wait(events, lambda s: s.startswith('state minimized=1'))
    check('normal tail stays below above-layer', shot('above-boundary').getpixel((640, 360)) == (0, 255, 0), 'always-on-top window remains green')
    send(front, 'q'); assert front.wait(timeout=5) == 0
    send(above, 'q'); assert above.wait(timeout=5) == 0; time.sleep(.16)
    front, events = client('exit-front-3', 'ff0000'); time.sleep(.30)
    send(front, 'n'); wait(events, lambda s: s.startswith('state minimized=1'))
    send(other, 'r'); time.sleep(.02)
    check('old-workspace tail hidden', shot('workspace-boundary').getpixel((640, 360)) == (0, 255, 0), 'workspace2 green without workspace1 red ghost')
    send(other, 'q'); assert other.wait(timeout=5) == 0; time.sleep(.16)
    send(behind, 'r'); time.sleep(.05)
    send(front, 'q'); assert front.wait(timeout=5) == 0
    front, events = client('exit-front-rapid', 'ff0000')
    above, above_events = client('exit-above', '00ff00'); time.sleep(.30)
    send(above, 'q'); send(front, 'q')
    assert above.wait(timeout=5) == 0 and front.wait(timeout=5) == 0
    time.sleep(.18)
    check('rapid multiwindow cleanup', shot('rapid-end').getpixel((640, 360)) == (0, 0, 255), 'all exit tails expired')
    send(behind, 'q'); assert behind.wait(timeout=5) == 0; time.sleep(.18)
    check('no stale ghosts', ImageChops.difference(empty, shot('final')).getbbox() is None, 'empty workspace restored')
    assert compositor.poll() is None
    assert not failures, failures
    print(f'PASS {args.renderer}: exit stacking, focus raise, close/min, above-layer/workspace boundaries, rapid closes/cleanup')
finally:
    for process in reversed(processes):
        if process.poll() is None:
            process.terminate()
            try: process.wait(timeout=3)
            except subprocess.TimeoutExpired: process.kill(); process.wait(timeout=3)
    for thread in threads: thread.join(timeout=3)
    assert all(p.poll() is not None for p in processes)
