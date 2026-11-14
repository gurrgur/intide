#!/usr/bin/env python3
"""Private headless protocol/visual lifecycle smoke; never connects to host display."""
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
OUT = args.output.resolve()
OUT.mkdir(parents=True, exist_ok=True)
runtime = OUT / 'runtime'; runtime.mkdir(mode=0o700, exist_ok=True)
config = OUT / 'config'; config.mkdir(exist_ok=True)
data = OUT / 'data'
shutil.copytree(HERE.parent.parent / 'data/labwc/themes/WFDE', data / 'themes/WFDE', dirs_exist_ok=True)
(config / 'rc.xml').write_text('''<labwc_config>
<core><windowAnimations>yes</windowAnimations></core>
<theme><name>WFDE</name><cornerRadius>12</cornerRadius><dropShadows>yes</dropShadows></theme>
<placement><policy>center</policy></placement>
<windowRules><windowRule identifier="motion-smoke" serverDecoration="yes" /></windowRules>
</labwc_config>''')
for name in ('autostart', 'shutdown', 'environment'):
    (config / name).write_text('')
protocols = [('xdg-shell', Path('/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml')),
             ('foreign', next((HERE / 'src').glob('labwc-97*/subprojects/wlroots/protocol/wlr-foreign-toplevel-management-unstable-v1.xml')))]
for name, source in protocols:
    subprocess.run(['wayland-scanner', 'client-header', str(source), str(OUT / f'{name}-client-protocol.h')], check=True)
    subprocess.run(['wayland-scanner', 'private-code', str(source), str(OUT / f'{name}-protocol.c')], check=True)
subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(OUT),
                str(HERE / 'smoke-animation-client.c'), *[str(OUT / f'{n}-protocol.c') for n, _ in protocols],
                '-lwayland-client', '-o', str(OUT / 'client')], check=True)
env = dict(os.environ)
for key in ('WAYLAND_DISPLAY', 'DISPLAY', 'DBUS_SESSION_BUS_ADDRESS'):
    env.pop(key, None)
env.update(XDG_RUNTIME_DIR=str(runtime), XDG_CONFIG_HOME=str(config), XDG_DATA_HOME=str(data),
           GSETTINGS_BACKEND='memory', WLR_BACKENDS='headless', WLR_HEADLESS_OUTPUTS='1',
           WLR_RENDERER=args.renderer, LIBGL_ALWAYS_SOFTWARE='1', LIBSEAT_BACKEND='noop')
ready = queue.Queue()
processes = []
threads = []


def drain(process, path, sink):
    with path.open('w') as log:
        for line in process.stdout:
            log.write(line); log.flush(); sink.put(line.strip())


def start(command, path, sink, stdin=None):
    process = subprocess.Popen(command, env=env, stdin=stdin, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, bufsize=1)
    processes.append(process)
    thread = threading.Thread(target=drain, args=(process, path, sink), daemon=True)
    thread.start(); threads.append(thread)
    return process


def wait(sink, predicate, timeout=5):
    deadline = time.monotonic() + timeout
    while True:
        line = sink.get(timeout=max(.01, deadline-time.monotonic()))
        if predicate(line):
            return line
        if time.monotonic() >= deadline:
            raise TimeoutError('client/compositor event')


def shot(name):
    path = OUT / f'{name}.png'
    subprocess.run(['grim', str(path)], env=env, check=True, timeout=5,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return Image.open(path).convert('RGB')


def send(client, command):
    client.stdin.write(command); client.stdin.flush()


def stable_rect(image, rgb):
    points = [(x, y) for y in range(image.height) for x in range(image.width)
              if image.getpixel((x, y)) == rgb]
    assert points, rgb
    return (min(x for x, _ in points), min(y for _, y in points),
            max(x for x, _ in points), max(y for _, y in points))


def moving_marker_top(image, final_rect):
    x0, y0, x1, _ = final_rect
    x = (x0 + x1) // 2  # avoid the native multicolour app icon beside the marker
    rows = [y for y in range(max(0, y0-40), min(image.height, y0+80))
            if image.getpixel((x, y))[0] > min(image.getpixel((x, y))[1:]) + 10]
    assert rows, 'incoming marker absent'
    return min(rows)


try:
    compositor = start([str(args.binary.resolve()), '-d', '-C', str(config)], OUT / 'compositor.log', ready)
    env['WAYLAND_DISPLAY'] = wait(ready, lambda s: 'WAYLAND_DISPLAY=' in s).split('WAYLAND_DISPLAY=')[-1]
    empty = shot('empty')
    events = queue.Queue()
    client = start([str(OUT / 'client')], OUT / 'client.log', events, subprocess.PIPE)
    wait(events, lambda s: s.startswith('paint '))
    time.sleep(.02)
    send(client, 'k')  # same-size client-buffer damage during the opening effect
    wait(events, lambda s: s.startswith('paint ') and ' 2 activated=' in s)
    mid_open = shot('open-mid')
    time.sleep(.30)
    normal = shot('open-end')
    red = stable_rect(normal, (255, 0, 0))
    assert red[2]-red[0]+1 == 40 and red[3]-red[1]+1 == 40, red
    assert ImageChops.difference(mid_open, normal).getbbox(), 'open effect absent'
    body = mid_open.getpixel((red[0]+100, red[1]+80))
    assert body[2] > body[1] + 20, ('live content did not refresh', body)
    # Old fully-decorated geometry is retained while client delays new commit.
    send(client, 'dvm')  # delay and accept a constrained size, not requested 1280
    wait(events, lambda s: s.startswith('configure 1263 '))
    old = shot('maximize-old-before-commit')
    # At old marker position, old snapshot must remain visible, not be stretched
    # to final maximized geometry or removed immediately by configure.
    sample = old.getpixel((red[0]+20, red[1]+15))
    assert sample[0] > sample[1] + 20, sample
    time.sleep(.21)  # exceed the entire OLD fade duration before committing NEW
    held = shot('maximize-old-220ms-before-commit')
    assert held.getpixel((red[0]+20, red[1]+15)) == (255, 0, 0), 'OLD faded before NEW commit'
    send(client, 'c')
    wait(events, lambda s: s.startswith('paint 1263 '))
    time.sleep(.03)  # sample after the deliberately slower opening fade has begun
    crossfade = shot('maximize-new-mid')
    assert crossfade.getpixel((red[0]+20, red[1]+15))[0] > 20, 'OLD missing at handoff'
    assert crossfade.getpixel((100, 100))[1] > 10, 'accepted constrained NEW did not open'
    overlap = crossfade.getpixel((700, 380))
    assert abs(overlap[1] + overlap[2] - 204) <= 3, ('desktop leaked through opaque pair', overlap)
    assert overlap[1] > 0 and overlap[2] > 0, ('both geometries must contribute', overlap)
    time.sleep(.04)
    late_pair = shot('maximize-pair-late').getpixel((700, 380))
    assert abs(late_pair[1] + late_pair[2] - 204) <= 3, ('late pair desktop dip', late_pair)
    time.sleep(.20)
    maximized = shot('maximize-end')
    max_red = stable_rect(maximized, (255, 0, 0))
    assert max_red[2]-max_red[0]+1 == max_red[3]-max_red[1]+1 == 40
    assert moving_marker_top(crossfade, max_red) > max_red[1], 'maximize must enter from below'
    send(client, 'du')
    wait(events, lambda s: s.startswith('configure 300 '))
    shot('unmaximize-old-before-commit')
    time.sleep(.21)
    held = shot('unmaximize-old-220ms-before-commit')
    assert held.getpixel((100, 100))[1] > 150, 'OLD unmaximize faded before NEW commit'
    send(client, 'c'); wait(events, lambda s: s.startswith('paint 300 '))
    time.sleep(.03)
    unmaximize_mid = shot('unmaximize-new-mid')
    assert moving_marker_top(unmaximize_mid, red) < red[1], 'unmaximize must enter from above'
    overlap = unmaximize_mid.getpixel((700, 380))
    assert abs(overlap[1] + overlap[2] - 204) <= 3, ('unmaximize desktop dip', overlap)
    assert overlap[1] > 0 and overlap[2] > 0, ('unmaximize needs both geometries', overlap)
    time.sleep(.04)
    late_pair = shot('unmaximize-pair-late').getpixel((700, 380))
    assert abs(late_pair[1] + late_pair[2] - 204) <= 3, ('late unmaximize desktop dip', late_pair)
    time.sleep(.20)
    restored = shot('unmaximize-end')
    assert stable_rect(restored, (255, 0, 0)) == red
    send(client, 'n')
    wait(events, lambda s: s.startswith('state minimized=1'))
    minimize_mid = shot('minimize-mid')
    time.sleep(.15)
    minimized = shot('minimize-end')
    assert ImageChops.difference(empty, minimized).getbbox() is None
    assert ImageChops.difference(minimize_mid, minimized).getbbox(), 'minimize tail absent'
    send(client, 'r')
    wait(events, lambda s: s.startswith('state minimized=0 activated=1'))
    time.sleep(.03)
    restore_mid = shot('restore-mid')
    assert moving_marker_top(restore_mid, red) > red[1], 'minimize restore must enter from below'
    time.sleep(.30); shot('restore-end')
    # Rapid protocol reversal + delayed configure, then destroy mid-effect.
    send(client, 'dmuc')
    time.sleep(.04)
    send(client, 'b'); time.sleep(.03); shot('unmap-mid')
    send(client, 'o'); wait(events, lambda s: s.startswith('paint '))
    time.sleep(.04); send(client, 'q'); assert client.wait(timeout=5) == 0
    shot('destroy-mid'); time.sleep(.35)
    final = shot('destroy-end')
    assert ImageChops.difference(empty, final).getbbox() is None, 'stale ghost'
    assert compositor.poll() is None
    log = (OUT / 'compositor.log').read_text()
    assert 'labwc-repaint' not in log, 'scheduler default 0 changed'
    print(f'PASS {args.renderer}: map/minimize/restore/max/unmax/async/reversal/unmap/remap/destroy; no scaling/stale ghosts; scheduler 0')
finally:
    for process in reversed(processes):
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                process.kill(); process.wait(timeout=3)
    for thread in threads:
        thread.join(timeout=3)
    assert all(process.poll() is not None for process in processes)
