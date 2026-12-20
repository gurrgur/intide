#!/usr/bin/env python3
"""Isolated Pixman pixel/input smoke with real Intide assets; no install/live socket."""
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
OUT = HERE / 'build/native-smoke'
OUT.mkdir(parents=True, exist_ok=True)
RUNTIME = OUT / 'runtime'
RUNTIME.mkdir(mode=0o700, exist_ok=True)
CONFIG = OUT / 'config'
CONFIG.mkdir(exist_ok=True)
DATA = OUT / 'data'
for name in ('Intide', 'Intide-Dark'):
    shutil.copytree(HERE.parent.parent / 'data/labwc/themes' / name,
                    DATA / 'themes' / name, dirs_exist_ok=True)
for name in ('autostart', 'shutdown', 'environment'):
    (CONFIG / name).write_text('')

def config(theme='Intide', outline=False):
    (CONFIG / 'rc.xml').write_text(f'''<labwc_config>
<theme><name>{theme}</name><cornerRadius>8</cornerRadius><dropShadows>no</dropShadows>
<titlebar><layout>:iconify,max,close</layout></titlebar></theme>
<placement><policy>center</policy></placement>
<windowRules><windowRule identifier="corner-outline" outlineFrame="{'yes' if outline else 'no'}" />
<windowRule identifier="corner-focus"><action name="MoveTo" x="0" y="0" /></windowRule></windowRules>
</labwc_config>''')

xml = next((HERE / 'src').glob('labwc-*/subprojects/wlroots/protocol/wlr-virtual-pointer-unstable-v1.xml'))
for mode, filename in [('client-header', 'virtual-pointer-client.h'),
                       ('private-code', 'virtual-pointer-protocol.c')]:
    subprocess.run(['wayland-scanner', mode, str(xml), str(OUT / filename)], check=True)
flags = subprocess.check_output(['pkg-config', '--cflags', '--libs', 'wayland-client'], text=True).split()
subprocess.run(['cc', '-Wall', '-Wextra', '-Wno-unused-parameter', '-I', str(OUT),
                str(HERE / 'smoke-pointer.c'), str(OUT / 'virtual-pointer-protocol.c'),
                '-o', str(OUT / 'pointer'), *flags], check=True)
env = dict(os.environ)
for key in ('DISPLAY', 'WAYLAND_DISPLAY', 'DBUS_SESSION_BUS_ADDRESS'):
    env.pop(key, None)
env.update(XDG_RUNTIME_DIR=str(RUNTIME), XDG_CONFIG_HOME=str(CONFIG),
           XDG_DATA_HOME=str(DATA), WLR_BACKENDS='headless', WLR_HEADLESS_OUTPUTS='1',
           WLR_RENDERER='pixman', LIBSEAT_BACKEND='noop')
ready = queue.Queue()
config()
compositor = subprocess.Popen([str(HERE / 'pkg/labwc-intide/usr/bin/labwc'), '-d', '-C', str(CONFIG)],
                              env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)

def log_output():
    with (OUT / 'compositor.log').open('w') as log:
        for line in compositor.stdout:
            log.write(line)
            log.flush()
            if 'WAYLAND_DISPLAY=' in line:
                ready.put(line.strip().split('WAYLAND_DISPLAY=')[-1])

thread = threading.Thread(target=log_output, daemon=True)
thread.start()
client = pointer = focus_client = None
GREEN = (0, 255, 0)

def stop(process):
    if process is not None:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()

def command(text):
    pointer.stdin.write(text + '\n')
    pointer.stdin.flush()
    assert pointer.stdout.readline().strip() == 'ok'

def start_client(name='corner-native', mode=None):
    args = ['foot', '-c', '/dev/null', '-a', name, '-o',
            'csd.preferred=none' if name == 'corner-outline' else 'csd.preferred=server',
            '-o', 'colors-dark.background=00ff00', '-o', 'colors-dark.cursor=00ff00 00ff00',
            '-w', '600x300', '-H']
    if mode:
        args.append(mode)
    log = (OUT / f'{name}.log').open('a')
    return subprocess.Popen([*args, '/usr/bin/sh', '-c', "printf '\\033[?25l'; exec cat"],
                            env=env, stdout=log, stderr=log)

def snapshot(name, predicate):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        path = OUT / f'{name}.png'
        subprocess.run(['grim', str(path)], env=env, check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=3)
        image = Image.open(path).convert('RGB')
        try:
            predicate(image)
            return image
        except AssertionError:
            pass
    raise AssertionError(f'{name}: pixel assertion failed; inspect {path}')

def bounds(image, color=GREEN):
    points = [(x, y) for y in range(image.height) for x in range(image.width)
              if image.getpixel((x, y)) == color]
    assert points
    return (min(x for x,y in points), min(y for x,y in points),
            max(x for x,y in points), max(y for x,y in points))

def caption(image, maximized=False, dark=False):
    x0,y0,x1,y1 = bounds(image)
    if maximized:
        assert (x0,y0,x1,y1) == (0,23,1279,719)
    else:
        assert x1-x0 == 599 and 250 <= y1-y0 <= 310
        # Thirty caption rows, then a separate 1px top border.
        x = (x0+x1)//2
        color = (32,32,32) if dark else (255,255,255)
        assert image.getpixel((x,y0-30)) == color
        assert image.getpixel((x,y0-31)) != color
        assert image.getpixel((x,y0-32)) == (0,0,0)
    return x0,y0,x1,y1

def outline(image, rounded):
    x0,y0,x1,y1 = bounds(image)
    assert x1-x0 == 599 and 250 <= y1-y0 <= 310
    for x in (x0,x1):
        for y in (y0,y1):
            assert (image.getpixel((x,y)) != GREEN) == rounded
    x = (x0+x1)//2
    # No native titlebar: only a one-pixel outline above the client.
    assert (image.getpixel((x,y0-1)) != (0,0,0)) == rounded
    assert image.getpixel((x,y0-2)) == (0,0,0)

try:
    env['WAYLAND_DISPLAY'] = ready.get(timeout=5)
    pointer = subprocess.Popen([str(OUT / 'pointer')], env=env, stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE, text=True)
    command('move 0 0')
    client = start_client()
    image = snapshot('normal', caption)
    x0,y0,x1,y1 = bounds(image)
    command(f'move {x1-20} {y0-15}')
    def hover(image):
        red = bounds(image, (196,43,28))
        assert red[2]-red[0]+1 == 46 and red[3]-red[1]+1 == 30
        points = [(x,y) for y in range(y0-30,y0) for x in range(x1-45,x1+1)
                  if image.getpixel((x,y))[1] > 150 and image.getpixel((x,y))[2] > 150]
        assert points
        assert max(x for x,y in points)-min(x for x,y in points)+1 == 10
        assert max(y for x,y in points)-min(y for x,y in points)+1 == 10
    snapshot('close-hover', hover)
    command('down')
    def pressed(image):
        pixel = image.getpixel((x1-40,y0-15))
        assert all(abs(a-b) <= 2 for a,b in zip(pixel, (202,64,50)))
    snapshot('close-pressed', pressed)
    # Release outside Close so this input smoke does not close its test client.
    command('move 0 0')
    command('up')
    print('PASS: normal 30px caption, 46x30 close target, 10px vector glyph, red hover/pressed')
    focus_client = start_client('corner-focus')
    def inactive(image, color=(243,243,243)):
        assert image.getpixel((x1-150,y0-15)) == color
    snapshot('inactive', inactive)
    stop(focus_client)
    focus_client = None
    print('PASS: real Intide inactive caption color')
    stop(client)
    client = start_client(mode='-m')
    image = snapshot('maximized', lambda image: caption(image, maximized=True))
    command('move 1259 10')
    def maximized_hover(image):
        assert bounds(image, (196,43,28)) == (1234,0,1279,22)
    snapshot('maximized-hover', maximized_hover)
    command('move 0 0')
    print('PASS: maximized 23px caption, 46x23 close target')
    stop(client)
    client = start_client('corner-outline')
    snapshot('csd-unselected', lambda image: outline(image, False))
    config(outline=True)
    compositor.send_signal(signal.SIGHUP)
    snapshot('csd-outline', lambda image: outline(image, True))
    config(outline=False)
    compositor.send_signal(signal.SIGHUP)
    snapshot('csd-outline-removed', lambda image: outline(image, False))
    print('PASS: CSD all-four clipping/outline, no native titlebar; reconfigure adds/removes without restart')
    stop(client)
    config(theme='Intide-Dark')
    compositor.send_signal(signal.SIGHUP)
    client = start_client()
    image = snapshot('dark-normal', lambda image: caption(image, dark=True))
    x0,y0,x1,y1 = bounds(image)
    focus_client = start_client('corner-focus')
    snapshot('dark-inactive', lambda image: inactive(image, (43,43,43)))
    print('PASS: real Intide-Dark active/inactive caption colors and 30px metric')
finally:
    stop(focus_client)
    stop(client)
    stop(pointer)
    stop(compositor)
    thread.join(timeout=3)
