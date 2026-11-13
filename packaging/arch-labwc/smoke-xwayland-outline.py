#!/usr/bin/env python3
"""Real isolated Xwayland/Motif CSD regression; never connects to host displays."""
import argparse
import os
from pathlib import Path
import queue
import shutil
import signal
import subprocess
import threading
import time
from PIL import Image

HERE = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--binary', type=Path, default=HERE / 'pkg/labwc-wfde/usr/bin/labwc')
parser.add_argument('--output', type=Path, default=HERE / 'build/xwayland-smoke')
args = parser.parse_args()
OUT = args.output.resolve()
OUT.mkdir(parents=True, exist_ok=True)
RUNTIME = OUT / 'runtime'
RUNTIME.mkdir(mode=0o700, exist_ok=True)
CONFIG = OUT / 'config'
CONFIG.mkdir(exist_ok=True)
DATA = OUT / 'data'
shutil.copytree(HERE.parent.parent / 'data/labwc/themes/WFDE',
                DATA / 'themes/WFDE', dirs_exist_ok=True)
for name in ('autostart', 'shutdown', 'environment', 'xinitrc'):
    (CONFIG / name).write_text('')

def config(selected):
    (CONFIG / 'rc.xml').write_text(f'''<labwc_config>
<core><decoration>server</decoration><xwaylandPersistence>yes</xwaylandPersistence></core>
<theme><name>WFDE</name><cornerRadius>8</cornerRadius><dropShadows>no</dropShadows></theme>
<windowRules><windowRule identifier="OutlineXcb" outlineFrame="{'yes' if selected else 'no'}" /></windowRules>
</labwc_config>''')

flags = subprocess.check_output(['pkg-config', '--cflags', '--libs', 'xcb'], text=True).split()
subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', str(HERE / 'smoke-xwayland-client.c'),
                '-o', str(OUT / 'client'), *flags], check=True)
env = dict(os.environ)
for key in ('DISPLAY', 'WAYLAND_DISPLAY', 'DBUS_SESSION_BUS_ADDRESS', 'XAUTHORITY'):
    env.pop(key, None)
env.update(XDG_RUNTIME_DIR=str(RUNTIME), XDG_CONFIG_HOME=str(CONFIG),
           XDG_DATA_HOME=str(DATA), WLR_BACKENDS='headless', WLR_HEADLESS_OUTPUTS='1',
           WLR_RENDERER='pixman', LIBSEAT_BACKEND='noop')
# Force Xwayland's shm path too: this test needs no host GPU/DRM access.
wrapper = OUT / 'xwayland-shm'
wrapper.write_text('#!/bin/sh\nexec /usr/bin/Xwayland -shm "$@"\n')
wrapper.chmod(0o755)
env['WLR_XWAYLAND'] = str(wrapper)
ready = queue.Queue()
config(False)
compositor = subprocess.Popen([str(args.binary.resolve()), '-d', '-C', str(CONFIG)],
                              env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

def log_output():
    with (OUT / 'compositor.log').open('w') as log:
        for line in compositor.stdout:
            log.write(line)
            log.flush()
            if 'WAYLAND_DISPLAY=' in line:
                ready.put(('WAYLAND_DISPLAY', line.strip().split('WAYLAND_DISPLAY=')[-1]))
            if 'xwayland is running on display ' in line:
                ready.put(('DISPLAY', line.strip().split('xwayland is running on display ')[-1]))
            if 'run session script ' in line and str(CONFIG / 'xinitrc') in line:
                ready.put(('XWM_READY', 'yes'))

thread = threading.Thread(target=log_output, daemon=True)
thread.start()
client = None
window_id = None
BLUE, GREEN = (0,0,255), (0,255,0)

def stop(process):
    if process is not None:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()

def command(text):
    client.stdin.write(text + '\n')
    client.stdin.flush()
    assert client.stdout.readline().strip() == 'ok'

def snapshot(name, check):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        path = OUT / f'{name}.png'
        subprocess.run(['grim', str(path)], env=env, check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=3)
        image = Image.open(path).convert('RGB')
        try:
            check(image)
            return
        except AssertionError:
            pass
    if window_id is not None:
        with (OUT / f'{name}-x-state.log').open('w') as log:
            subprocess.run(['xprop', '-id', window_id, 'WM_STATE', '_NET_WM_STATE', '_NET_FRAME_EXTENTS'],
                           env=env, stdout=log, stderr=log, timeout=3)
    raise AssertionError(f'{name}: inspect {path} and compositor.log')

def bounds(image):
    pixels = image.load()
    points = [(x,y) for y in range(image.height) for x in range(image.width)
              if pixels[x,y] in (BLUE,GREEN)]
    assert points
    return (min(x for x,y in points), min(y for x,y in points),
            max(x for x,y in points), max(y for x,y in points))

def frame(image, rounded=False, ssd=False, fullscreen=False):
    x0,y0,x1,y1 = bounds(image)
    if fullscreen:
        assert (x0,y0,x1,y1) == (0,0,1279,719)
    else:
        assert x1-x0 == 599 and y1-y0 == 299
    for x in (x0,x1):
        for y,color in ((y0,BLUE),(y1,GREEN)):
            assert (image.getpixel((x,y)) != color) == (rounded or (ssd and y == y1))
    x = (x0+x1)//2
    assert image.getpixel((x,y0+23)) == BLUE
    assert image.getpixel((x,y0+24)) == GREEN
    if ssd:
        assert image.getpixel((x,y0-15)) == (255,255,255)
        assert image.getpixel((x,y0-30)) == (255,255,255)
    elif not fullscreen:
        # The client already draws a caption: no extra native caption above it.
        assert image.getpixel((x,y0-2)) == (0,0,0)
        assert (image.getpixel((x,y0-1)) != (0,0,0)) == rounded

try:
    for _ in range(3):
        key,value = ready.get(timeout=8)
        env[key] = value
    assert 'DISPLAY' in env and 'WAYLAND_DISPLAY' in env
    # A completed frame also lets XWM's queued initialization/flush finish.
    subprocess.run(['grim', str(OUT / 'ready.png')], env=env, check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=3)
    with (OUT / 'client.log').open('w') as log:
        client = subprocess.Popen([str(OUT / 'client')], env=env, stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=log, text=True)
        window_id = client.stdout.readline().strip().split()[1]
        snapshot('initial-csd', frame)
        config(True)
        compositor.send_signal(signal.SIGHUP)
        snapshot('outline-added', lambda image: frame(image, rounded=True))
        compositor.send_signal(signal.SIGHUP)
        snapshot('outline-reconfigured', lambda image: frame(image, rounded=True))
        print('PASS: same Xwayland Motif CSD gets only all-four rounded outline on add/repeated SIGHUP')
        command('fullscreen on')
        snapshot('fullscreen-selected', lambda image: frame(image, fullscreen=True))
        compositor.send_signal(signal.SIGHUP)
        snapshot('fullscreen-reconfigured', lambda image: frame(image, fullscreen=True))
        command('fullscreen off')
        snapshot('fullscreen-exit-selected', lambda image: frame(image, rounded=True))
        print('PASS: selected Xwayland CSD exits fullscreen without a native titlebar')
        config(False)
        compositor.send_signal(signal.SIGHUP)
        snapshot('outline-removed', frame)
        command('fullscreen on')
        snapshot('fullscreen-unselected', lambda image: frame(image, fullscreen=True))
        command('fullscreen off')
        snapshot('fullscreen-exit-unselected', frame)
        print('PASS: same Xwayland CSD loses outline on SIGHUP and stays CSD after fullscreen exit')
        config(True)
        compositor.send_signal(signal.SIGHUP)
        snapshot('outline-readded', lambda image: frame(image, rounded=True))
        command('decorations on')
        snapshot('motif-ssd', lambda image: frame(image, ssd=True))
        compositor.send_signal(signal.SIGHUP)
        snapshot('motif-ssd-reconfigured', lambda image: frame(image, ssd=True))
        command('decorations off')
        snapshot('motif-csd-restored', lambda image: frame(image, rounded=True))
        print('PASS: current Motif hint changes select genuine SSD versus CSD outline, including reload')
finally:
    stop(client)
    stop(compositor)
    thread.join(timeout=3)
