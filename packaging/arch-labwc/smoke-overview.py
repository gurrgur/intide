#!/usr/bin/env python3
"""Isolated native-protocol overview integration tests; never use a host display.

Example:
  python3 packaging/arch-labwc/smoke-overview.py --binary build-labwc-fork/labwc \
      --output dev/share/overview-validation

Every case owns a fresh headless compositor, HOME, XDG dirs and Wayland socket.
Only an allowlisted environment is passed to subprocesses. No install, debug IPC,
process-name killing, host input or host display connection. Real xdg-shell
clients report configured geometry and received keyboard/pointer/touch events.
Virtual pointer injects only motion/buttons/axis; gestures/touch need the separate
fake-wlroots-event tests, explicitly reported below, never claimed as end-to-end.
Artifacts include compositor/client logs, screenshots and results.json. Missing
external tools return 77 (SKIP); assertion/protocol/build failures return 1.
"""
import argparse
import json
import os
from pathlib import Path
import queue
import shlex
import shutil
import signal
import subprocess
import tempfile
import threading
import time

try:
    from PIL import Image, ImageChops
except ModuleNotFoundError as error:
    if error.name != 'PIL':
        raise
    print('SKIP: Python Pillow is required (python-pillow)')
    raise SystemExit(77)

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
RED, GREEN, BLUE = (224, 32, 32), (32, 208, 32), (32, 64, 224)
COLORS = {'red': RED, 'green': GREEN, 'blue': BLUE}
KEY = {'F12': 88, 'F10': 68, 'Escape': 1, 'Return': 28, 'a': 30,
       'Left': 105, 'Right': 106, 'Tab': 15}
FIELDS = ('width', 'height', 'active', 'minimized', 'sizes', 'keys', 'buttons',
          'motions', 'axes', 'touches', 'closes', 'keyboard_focus', 'enters')
INPUT = ('keys', 'buttons', 'motions', 'axes', 'touches')


class Failure(AssertionError):
    pass


def require(condition, message):
    if not condition:
        raise Failure(message)


def run(command, **kwargs):
    return subprocess.run(list(map(str, command)), check=True, timeout=15, **kwargs)


def build(out, source):
    proto = Path(subprocess.check_output(['pkg-config', '--variable=pkgdatadir', 'wayland-protocols'], text=True).strip())
    xml = {
        'xdg-shell': proto / 'stable/xdg-shell/xdg-shell.xml',
        'session-lock': proto / 'staging/ext-session-lock/ext-session-lock-v1.xml',
        'foreign': source / 'subprojects/wlroots/protocol/wlr-foreign-toplevel-management-unstable-v1.xml',
        'virtual-pointer': source / 'subprojects/wlroots/protocol/wlr-virtual-pointer-unstable-v1.xml',
        'virtual-keyboard': source / 'subprojects/wlroots/protocol/virtual-keyboard-unstable-v1.xml',
        'overview-control': source / 'protocols/intide-overview-v1.xml',
    }
    for name, path in xml.items():
        require(path.is_file(), f'required protocol XML missing: {path}')
        run(['wayland-scanner', 'client-header', path, out / f'{name}.h'])
        run(['wayland-scanner', 'private-code', path, out / f'{name}.c'])
    for name, protocols in [('client', ['xdg-shell', 'foreign']),
                            ('input', ['virtual-pointer', 'virtual-keyboard', 'session-lock', 'overview-control'])]:
        flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', '--libs', 'wayland-client', 'xkbcommon'], text=True))
        run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
             '-Wno-missing-field-initializers', '-I', out, HERE / f'smoke-overview-{name}.c',
             *[out / f'{p}.c' for p in protocols], '-o', out / name, *flags])
    run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', source / 'include',
         HERE / 'test-overview-layout.c', source / 'src/overview-layout.c', '-lm', '-o', out / 'layout-test'])


class Process:
    def __init__(self, command, env, path):
        self.events = queue.Queue()
        self.path = path
        self.process = subprocess.Popen(list(map(str, command)), env=env, stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                        text=True, bufsize=1)
        def drain():
            with path.open('w') as log:
                for line in self.process.stdout:
                    log.write(line); log.flush(); self.events.put(line.strip())
            self.events.put(None)
        self.thread = threading.Thread(target=drain, daemon=True)
        self.thread.start()

    def wait(self, predicate, timeout=8):
        deadline = time.monotonic() + timeout
        while True:
            try:
                line = self.events.get(timeout=max(.001, deadline - time.monotonic()))
            except queue.Empty as error:
                raise Failure(f'timed out waiting for event; inspect {self.path}') from error
            if line is None:
                raise Failure(f'process exited ({self.process.poll()}); inspect {self.path}')
            if predicate(line):
                return line
            if time.monotonic() >= deadline:
                raise Failure(f'event timeout; inspect {self.path}')

    def send(self, command):
        require(self.process.poll() is None, f'process died: {self.path}')
        self.process.stdin.write(command + '\n'); self.process.stdin.flush()

    def stop(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.process.kill(); self.process.wait(timeout=3)
        self.thread.join(timeout=3)


def bounds(image, color, required=True, tolerance=0):
    # Exact body colour is intentionally distinct from all theme/accent colours.
    channels = [ImageChops.difference(c, Image.new('L', image.size, v))
                for c, v in zip(image.split(), color)]
    mask = ImageChops.lighter(ImageChops.lighter(channels[0], channels[1]), channels[2])
    box = mask.point(lambda x: 255 if x <= tolerance else 0).getbbox()
    require(box is not None or not required, f'real client colour {color} absent')
    return box


def center(box):
    return ((box[0] + box[2]) / 2, (box[1] + box[3]) / 2)


def pattern(image, color, opacity=1, background=(0, 0, 0)):
    def composed(rgb):
        return tuple(int(a*opacity + b*(1-opacity)) for a, b in zip(rgb, background))
    # GLES and Pixman differ by a rounding unit for premultiplied alpha.
    # Opaque colours remain exact; blended content permits two 8-bit units.
    box = bounds(image, composed(color), tolerance=2 if opacity != 1 else 0)
    x, y, right, bottom = box
    w, h = right - x, bottom - y
    require(w > 12 and h > 12, f'thumbnail too small: {box}')
    require(abs(w / h - 380 / 240) < .04, f'content aspect changed: {box}')
    for fx, fy, rgb in [(.17, .17, (0, 255, 255)), (.82, .17, (255, 0, 255)),
                        (.17, .82, (255, 255, 0)), (.82, .82, (255, 255, 255))]:
        value = image.getpixel((round(x + fx*w), round(y + fy*h)))
        expected = composed(rgb)
        require(all(abs(a-b) <= 2 for a, b in zip(value, expected)),
                f'content orientation/texture marker missing at {fx},{fy}: {value} != {expected}; {box}')
    return box


class Session:
    def __init__(self, args, build_dir, out, animations=False, dark=False, scale=1, transform='normal', radius=0,
                 backdrop=None, shadows=False):
        self.args, self.build_dir, self.out = args, build_dir, out
        self.processes = []; self.counter = 0; self.animations = animations; self.dark = dark
        self.scale, self.transform = scale, transform
        self.radius, self.backdrop, self.shadows = radius, backdrop, shadows
        out.mkdir()
        # AF_UNIX socket paths are limited to 108 bytes, independent of the
        # chosen artifact directory depth. Keep the owned runtime path short.
        self.runtime = Path(tempfile.mkdtemp(prefix='intide-overview-', dir='/tmp'))
        for name in ('home', 'config', 'data', 'cache', 'empty-config', 'empty-data'):
            (out / name).mkdir(mode=0o700)
        theme = 'Intide-Dark' if dark else 'Intide'
        shutil.copytree(ROOT / 'data/labwc/themes' / theme, out / 'data/themes' / theme)
        self.config = out / 'config'
        self.write_config()
        if backdrop is not None:
            (self.config / 'themerc-override').write_text(f'overview.bg.color: #{backdrop}\n')
        for name in ('autostart', 'shutdown', 'environment', 'xinitrc', 'menu.xml'):
            (self.config / name).write_text('')
        self.env = dict(PATH='/usr/bin:/bin', LANG='C.UTF-8', HOME=str(out / 'home'),
                        XDG_RUNTIME_DIR=str(self.runtime), XDG_CONFIG_HOME=str(self.config),
                        XDG_CONFIG_DIRS=str(out / 'empty-config'), XDG_DATA_HOME=str(out / 'data'),
                        XDG_DATA_DIRS=str(out / 'empty-data'), XDG_CACHE_HOME=str(out / 'cache'),
                        WLR_BACKENDS='headless', WLR_HEADLESS_OUTPUTS='1', WLR_RENDERER=args.renderer,
                        WLR_LIBINPUT_NO_DEVICES='1', LIBSEAT_BACKEND='noop',
                        WLR_RENDER_DRM_DEVICE=str(args.render_node or '/dev/null'),
                        WLR_RENDERER_ALLOW_SOFTWARE='1', LIBGL_ALWAYS_SOFTWARE='1',
                        GALLIUM_DRIVER='llvmpipe', GSETTINGS_BACKEND='memory')

    def write_config(self, enabled=True, include_minimized=True, middle_close=True):
        self.xml = f'''<labwc_config>
<core><decoration>client</decoration><windowAnimations>{'yes' if self.animations else 'no'}</windowAnimations>
<overview><enabled>{'yes' if enabled else 'no'}</enabled><includeMinimized>{'yes' if include_minimized else 'no'}</includeMinimized>
<middleClickClose>{'yes' if middle_close else 'no'}</middleClickClose><fingers>3</fingers><invert>no</invert><workspaceSwipe>yes</workspaceSwipe></overview></core>
<theme><name>{'Intide-Dark' if self.dark else 'Intide'}</name><dropShadows>{'yes' if self.shadows else 'no'}</dropShadows><cornerRadius>{self.radius}</cornerRadius></theme>
<desktops><popupTime>0</popupTime><names><name>ONE</name><name>TWO</name></names></desktops>
<keyboard><keybind key="F12"><action name="ToggleOverview"/></keybind>
<keybind key="F10"><action name="VirtualOutputAdd" output_name="OVERVIEW-SPARE"/></keybind></keyboard>
<windowRules>
<windowRule identifier="overview-*" serverDecoration="no"><action name="MoveTo" x="80" y="180"/></windowRule>
<windowRule identifier="overview-green"><action name="MoveTo" x="700" y="370"/></windowRule>
<windowRule identifier="overview-blue"><action name="SendToDesktop" to="2" follow="no"/></windowRule>
<windowRule identifier="overview-remove"><action name="VirtualOutputRemove" output_name="HEADLESS-1"/></windowRule>
<windowRule identifier="overview-neighbour"><action name="MoveToOutput" output="OVERVIEW-SPARE"/></windowRule>
<windowRule identifier="overview-stage"><action name="MoveToOutput" output="HEADLESS-1"/></windowRule>
</windowRules></labwc_config>'''
        (self.config / 'rc.xml').write_text(self.xml)

    def start(self, command, name):
        process = Process(command, self.env, self.out / f'{name}.log')
        self.processes.append(process)
        return process

    def __enter__(self):
        try:
            self.compositor = self.start([self.args.binary, '-d', '-C', self.config], 'compositor')
            socket = self.compositor.wait(lambda s: 'WAYLAND_DISPLAY=' in s).split('WAYLAND_DISPLAY=')[-1].strip()
            require('/' not in socket and socket.startswith('wayland-'), f'unsafe private socket name: {socket!r}')
            require((self.runtime / socket).is_socket(), 'private socket was not created')
            self.env['WAYLAND_DISPLAY'] = socket
            pw, ph = round(1280*self.scale), round(720*self.scale)
            if self.transform in ('90', '270', 'flipped-90', 'flipped-270'):
                pw, ph = ph, pw
            self.randr('--output', 'HEADLESS-1', '--custom-mode', f'{pw}x{ph}',
                       '--scale', str(self.scale), '--transform', self.transform)
            self.control = self.start([self.build_dir / 'input'], 'input')
            initial = []
            def ready(line):
                initial.append(line)
                return line == 'ready'
            self.control.wait(ready)
            require('capabilities 3' in initial, f'initial runtime capabilities missing/incorrect: {initial}')
            self.move(5, 5)
            return self
        except (AssertionError, subprocess.SubprocessError, OSError):
            self.close()
            raise

    def __exit__(self, *exc):
        self.close()

    def close(self):
        for process in reversed(self.processes):
            process.stop()
        require(all(p.process.poll() is not None for p in self.processes), 'owned process cleanup failed')
        shutil.rmtree(self.runtime)

    def randr(self, *args):
        return run(['wlr-randr', *args], env=self.env, capture_output=True, text=True).stdout

    def command(self, command):
        self.control.send(command)
        lines = []
        def received(line):
            lines.append(line)
            return line.startswith('ok ')
        self.control.wait(received)
        return lines

    def key(self, name):
        self.command(f'key {KEY[name]} 1'); self.command(f'key {KEY[name]} 0')

    def reload(self, **policy):
        self.write_config(**policy)
        self.compositor.process.send_signal(signal.SIGHUP)
        wanted = 3 if policy.get('enabled', True) else 1
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            if f'capabilities {wanted}' in self.command('sync'):
                return
            time.sleep(.04)
        raise Failure(f'config reload did not advertise capability {wanted}')

    def move(self, x, y, width=1280, height=720):
        self.command(f'move {round(x)} {round(y)} {width} {height}')

    def click(self, x, y, button=272):
        self.move(x, y); self.command(f'button {button} 1'); self.command(f'button {button} 0')

    def app(self, name):
        color = COLORS.get(name, RED)
        client = self.start([self.build_dir / 'client', 'overview-' + name, '%02x%02x%02x' % color], name)
        client.wait(lambda s: s.startswith('paint '))
        self.stats(client)
        return client

    def stats(self, client):
        self.counter += 1; tag = str(self.counter)
        client.send('sync ' + tag)
        line = client.wait(lambda s: s.startswith('stats ' + tag + ' '))
        require(len(line.split()[2:]) == len(FIELDS), f'invalid native client stats: {line}')
        return dict(zip(FIELDS, map(int, line.split()[2:])))

    def shot(self, name, output='HEADLESS-1'):
        path = self.out / f'{name}.png'
        run(['grim', '-o', output, path], env=self.env, capture_output=True)
        with Image.open(path) as image:
            return image.convert('RGB')

    def stable(self, name):
        previous = None
        for _ in range(40):
            image = self.shot(name)
            if previous is not None and image.tobytes() == previous.tobytes():
                return image
            previous = image; time.sleep(.04)
        raise Failure(f'{name}: frame never settled')

    def expect(self, name, predicate):
        deadline = time.monotonic() + 4
        while True:
            image = self.shot(name)
            try:
                predicate(image)
                return image
            except AssertionError:
                if time.monotonic() >= deadline:
                    raise
                time.sleep(.04)

    def open(self, color=RED):
        before = self.stable('before-open')
        old = pattern(before, color)
        self.key('F12')
        def opened(image):
            box = pattern(image, color)
            require(box != old, f'ToggleOverview did not relocate real content: {box}')
            require(ImageChops.difference(before, image).getbbox(), 'opening made no rendered change')
        self.expect('open', opened)
        return self.stable('overview')

    def invariant(self, clients, before):
        for client, saved in zip(clients, before):
            current = self.stats(client)
            require(all(current[k] == saved[k] for k in ('width', 'height', 'sizes')),
                    f'overview changed real client geometry: {saved} -> {current}')


def modal(s):
    red, green = s.app('red'), s.app('green')
    normal = s.stable('normal')
    originals = [pattern(normal, c) for c in (RED, GREEN)]
    before = [s.stats(c) for c in (red, green)]
    image = s.open()
    for c in (RED, GREEN): pattern(image, c)
    # Rendering background alone must never satisfy the opening assertion.
    during = [s.stats(c) for c in (red, green)]
    for saved, current in zip(before, during):
        require(current['keys'] == saved['keys'], 'opening shortcut leaked key press/release')
    s.move(200, 240); s.move(240, 260)
    s.key('a'); s.key('Tab')
    s.command('button 273 1'); s.command('button 273 0')
    s.command('axis 1'); s.command('axis -1')
    for client, saved in zip((red, green), during):
        current = s.stats(client)
        require(all(current[k] == saved[k] for k in INPUT), f'modal input leaked: {saved} -> {current}')
    s.key('Escape')
    restored = s.stable('escape-restored')
    require([pattern(restored, c) for c in (RED, GREEN)] == originals, 'Escape changed real position/size')
    for client, saved in zip((red, green), before):
        current = s.stats(client)
        require(current['active'] == saved['active'], 'Escape failed to restore prior keyboard focus')
        require(current['keys'] == saved['keys'], 'Escape release leaked after modal close')
    s.invariant([red, green], before)
    s.key('a')
    require(s.stats(green)['keys'] == before[1]['keys'] + 2, 'keyboard did not resume on previous focus')
    s.click(*[v/s.scale for v in center(originals[1])])
    require(s.stats(green)['buttons'] >= before[1]['buttons'] + 2, 'pointer did not resume after close')


def activation(s):
    red, green = s.app('red'), s.app('green')
    baseline = s.stable('normal'); original = pattern(baseline, RED)
    red.send('minimize'); red.wait(lambda l: l == 'state 1')
    s.expect('minimized', lambda im: require(bounds(im, RED, False) is None, 'minimized view still visible'))
    before = [s.stats(c) for c in (red, green)]
    image = s.open(GREEN)
    # Minimized proxies intentionally use alpha .5. Check all original
    # texture markers composited over the actual empty card, not a placeholder.
    background = image.getpixel((round(640*s.scale), round(100*s.scale)))
    box = pattern(image, RED, opacity=.5, background=background)
    s.click(*[v/s.scale for v in center(box)])
    # Activation is committed at close start, not after the exit animation.
    current = s.stats(red)
    require(current['active'] and not current['minimized'],
            f'minimized activation waited for the overview exit: {current}')
    s.expect('activated', lambda im: require(pattern(im, RED) == original, 'activation did not restore original geometry'))
    current = s.stats(red)
    require(current['active'] and not current['minimized'], f'click did not restore/focus minimized view: {current}')
    require(current['buttons'] == before[0]['buttons'], 'activating click release leaked to restored client')
    s.invariant([red, green], before)
    # Keyboard activation follows hover selection and must not leak Return up.
    image = s.open()
    s.move(*[v/s.scale for v in center(pattern(image, GREEN))]); s.key('Return')
    s.stable('keyboard-activated')
    require(s.stats(green)['active'] == 1, 'Return did not activate selected view')
    require(s.stats(green)['keys'] == before[1]['keys'], 'activation Return leaked to client')


def updates(s):
    red = s.app('red'); initial = s.stats(red); s.open()
    # Remove native content with no replacement view: stale snapshot must vanish.
    red.send('unmap')
    s.expect('unmapped', lambda im: require(bounds(im, RED, False) is None, 'unmapped proxy remained visible'))
    red.send('map'); red.wait(lambda l: l.startswith('paint '))
    image = s.expect('remapped', lambda im: pattern(im, RED))
    s.move(*[v/s.scale for v in center(pattern(image, RED))])
    before = s.stable('title-before')
    red.send('title UPDATED TITLE WWWWWW 12345')
    def title_changed(image):
        box = pattern(image, RED)
        changed = ImageChops.difference(before, image).getbbox()
        require(changed is not None, 'overview title did not redraw')
        # The title sits below the app icon, whose lower half (24px) hangs
        # under the window, plus a 4px gap. Allow for snapshot edge rounding.
        require(changed[1] >= box[3] + 26*s.scale and changed[3] <= box[3] + 56*s.scale,
                f'title update changed content outside native label band: {changed}')
    s.expect('title-after', title_changed)
    # Source buffer damage must refresh thumbnail content, not only title labels.
    red.send('color 20d020')
    s.expect('live-damage', lambda im: (pattern(im, GREEN), require(bounds(im, RED, False) is None, 'old live texture persisted')))
    green = s.app('green')
    # Give the newly mapped window a distinct colour; both must be visible.
    green.send('color 2040e0')
    s.expect('mapped-during-overview', lambda im: (pattern(im, GREEN), pattern(im, BLUE)))
    green.send('quit'); require(green.process.wait(timeout=5) == 0, 'client exit failed')
    s.expect('destroyed', lambda im: require(bounds(im, BLUE, False) is None, 'destroyed view left stale proxy'))
    image = s.stable('middle-before')
    s.click(*[v/s.scale for v in center(pattern(image, GREEN))], button=274)
    red.wait(lambda l: l.startswith('close '))
    require(s.stats(red)['closes'] == 1, 'middle click must send exactly one close request')
    s.key('Escape'); s.invariant([red], [initial])


def desktops(s):
    red, blue = s.app('red'), s.app('blue')
    baseline = s.stable('desktop-one'); original = pattern(baseline, RED)
    before = s.stats(red)
    image = s.open()
    # Cards are 85% of usable output; exposed neighbour sliver is at right edge.
    s.click(1260, 100)
    s.expect('desktop-two-overview', lambda im: pattern(im, BLUE))
    s.key('Escape')
    second = s.stable('desktop-two')
    pattern(second, BLUE); require(bounds(second, RED, False) is None, 'card click failed global desktop switch')
    s.open(BLUE); s.click(20, 100)
    s.expect('desktop-one-overview', lambda im: pattern(im, RED))
    s.key('Escape'); s.stable('desktop-one-again')
    image = s.open(); x, y = center(pattern(image, RED)); x /= s.scale; y /= s.scale
    s.move(x, y); s.command('button 272 1'); s.move(x+40, y+30)
    s.move(1260, 100); s.command('button 272 0')
    s.stable('drop-to-two'); s.key('Escape')
    after = s.stable('after-drop-desktop-one')
    require(bounds(after, RED, False) is None, 'DND did not remove view from source desktop')
    s.key('F12'); s.click(1260, 100); s.key('Escape')
    destination = s.expect('after-drop-desktop-two', lambda im: pattern(im, RED))
    require(pattern(destination, RED) == original, 'DND changed real window geometry')
    s.invariant([red], [before])
    # A canceled drag must not move desktops or leave a ghost.
    image = s.open(); x, y = center(pattern(image, RED))
    s.move(x/s.scale, y/s.scale); s.command('button 272 1'); s.move(600, 20)
    s.key('Escape'); s.command('button 272 0')
    require(pattern(s.stable('cancel-drag'), RED) == original, 'canceled drag changed view geometry/workspace')


def lock(s):
    red = s.app('red'); baseline = s.stable('normal'); original = pattern(baseline, RED)
    s.open(); before = s.stats(red)
    s.command('lock')
    s.expect('locked', lambda im: require(bounds(im, RED, False) is None, 'overview content exposed after lock'))
    require('result 41 2' in s.command('toggle 41 null'), 'locked runtime request was not inhibited')
    s.key('F12'); s.key('a'); s.click(250, 250)
    s.command('unlock')
    restored = s.expect('unlocked', lambda im: require(pattern(im, RED) == original, 'unlock left overview snapshot active'))
    current = s.stats(red)
    require(current['keys'] == before['keys'] and current['buttons'] == before['buttons'], 'input leaked through lock/overview transition')
    require(current['active'], 'focus not restored after unlock')
    s.open(); s.key('Escape'); s.invariant([red], [before])


def output_destroy(s):
    red = s.app('red'); s.key('F10')
    state = json.loads(s.randr('--json'))
    require(any(o['name'] == 'OVERVIEW-SPARE' for o in state), 'real spare output not added')
    s.randr('--output', 'OVERVIEW-SPARE', '--pos', '1280,0')
    s.move(300, 300, width=3200, height=1080)
    s.key('F12'); s.expect('overview-before-destroy', lambda im: pattern(im, RED))
    # Mapping a normal client invokes an existing rule action while modal keys
    # are consumed. This destroys wlr_output, unlike wlr-randr --off.
    trigger = s.app('remove')
    state = json.loads(s.randr('--json'))
    require(not any(o['name'] == 'HEADLESS-1' for o in state), 'output was not really destroyed')
    require(s.compositor.process.poll() is None, 'compositor crashed on active output destruction')
    require('result 51 3' in s.command('toggle 51 HEADLESS-1'), 'removed explicit output not rejected')
    trigger.send('quit'); require(trigger.process.wait(timeout=5) == 0, 'trigger cleanup failed')
    red.send('activate'); s.stats(red)
    before = s.stats(red); s.key('a')
    require(s.stats(red)['keys'] == before['keys'] + 2, 'output destruction left modal input grab')


def protocol(s):
    red = s.app('red'); s.stable('normal')
    require('result 1 0' in s.command('toggle 1 null'), 'runtime toggle rejected enabled overview')
    s.expect('protocol-open', lambda im: pattern(im, RED))
    require('result 2 0' in s.command('toggle 2 HEADLESS-1'), 'explicit-output toggle failed')
    s.stable('protocol-closed')
    s.write_config(enabled=False); s.compositor.process.send_signal(signal.SIGHUP)
    def disabled():
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            lines = s.command('sync')
            if 'capabilities 1' in lines: return
            time.sleep(.04)
        raise Failure('enabled→disabled reload did not advertise capability 1')
    disabled()
    require('result 3 1' in s.command('toggle 3 null'), 'disabled request not rejected as unavailable')
    before = s.stable('disabled-before'); s.key('F12')
    require(ImageChops.difference(before, s.stable('disabled-after')).getbbox() is None, 'disabled keybind opened overview')
    s.write_config(); s.compositor.process.send_signal(signal.SIGHUP)
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        if 'capabilities 3' in s.command('sync'): break
        time.sleep(.04)
    else: raise Failure('disabled→enabled reload did not advertise capability 3')
    require('result 4 0' in s.command('toggle 4 null'), 're-enabled request failed')
    s.key('Escape')


def policies(s):
    red, green = s.app('red'), s.app('green')
    normal = s.stable('normal'); original = pattern(normal, GREEN)
    red.send('minimize'); red.wait(lambda l: l == 'state 1')
    s.reload(include_minimized=False, middle_close=False)
    image = s.open(GREEN)
    background = image.getpixel((640, 100))
    blended = tuple(int((a+b)/2) for a, b in zip(RED, background))
    require(bounds(image, RED, False) is None and bounds(image, blended, False, tolerance=2) is None,
            'includeMinimized=no still includes minimized proxy')
    s.click(*center(pattern(image, GREEN)), button=274)
    require(s.stats(green)['closes'] == 0, 'middleClickClose=no still closes window')
    # Reconfiguration while open must tear down the modal scene and focus grab.
    before = s.stats(green)
    s.reload(enabled=False)
    require(pattern(s.stable('reload-canceled'), GREEN) == original,
            'disable/reload left modal geometry visible')
    s.key('a')
    require(s.stats(green)['keys'] == before['keys'] + 2, 'reload retained modal input grab')
    s.reload()
    green.send('activate'); s.stats(green)
    image = s.open(GREEN)
    pattern(image, RED, opacity=.5, background=image.getpixel((640, 100)))
    s.click(*center(pattern(image, GREEN)), button=274)
    green.wait(lambda l: l.startswith('close '))
    require(s.stats(green)['closes'] == 1, 're-enabled middleClickClose did not send one close')
    s.key('Escape')


def rendering(s):
    red, green = s.app('red'), s.app('green')
    baseline = s.stable('normal'); before = [s.stats(c) for c in (red, green)]
    original = [pattern(baseline, c) for c in (RED, GREEN)]
    s.key('F12')
    first = s.shot('open-first-frame')
    image = s.stable('overview')
    if not s.dark and s.backdrop is None and s.scale == 1:
        require(image.getpixel((40, 20)) == (243, 243, 243) and
                image.getpixel((640, 80)) in ((219, 219, 219), (220, 220, 220)),
                'overview lost the default OSD backdrop and contrasting card fill')
    if s.backdrop is not None:
        expected = tuple(bytes.fromhex(s.backdrop))
        require(image.getpixel((40, 20)) == expected, 'overview did not use the backdrop override')
        require(image.getpixel((640, 80)) == expected, 'uncovered desktop card did not use the backdrop override')
    rounded = (s.args.renderer == 'gles2' and
               'Rounded shapes unavailable' not in s.compositor.path.read_text())
    if s.shadows or s.backdrop is not None:
        # Sample across the top edge of the centered card, away from windows.
        outer, far, near = (image.getpixel((round(640*s.scale), round(y*s.scale)))
                            for y in (30, 45, 52))
        if s.shadows and rounded:
            require(near[0] < far[0] < outer[0], 'desktop card shadow is missing or has no falloff')
        elif s.backdrop is not None:
            require(near[0] > far[0] and far == outer, 'shadowless card edge is missing')
        else:
            require(near == far == outer, 'unsupported renderer drew a desktop card shadow')
    require(pattern(image, RED) != original[0], 'overview did not relocate rendered content')
    require(image.size == (round(1280*s.scale), round(720*s.scale)), 'capture unexpectedly rescaled')
    for color in (RED, GREEN):
        box = pattern(image, color)
        require(box[2]-box[0] <= 380*s.scale + 2, 'overview upscaled source content')
    if not s.animations:
        # With animations disabled, the first complete captured frame is final.
        require(ImageChops.difference(first, image).getbbox() is None, 'disabled overview still animates')
    else:
        require(ImageChops.difference(first, image).getbbox() is not None, 'enabled opening animation absent')
        pattern(first, RED)
    if s.radius:
        # The card is 85% of the usable output, with twice the theme's
        # corner radius. A rectangular card, or one rounded only as much as
        # windows are, would paint this corner.
        x, y = round(96*s.scale), round(54*s.scale)
        outside = image.getpixel((x-2, y-2))
        corner = image.getpixel((x+5, y+5))
        inside = image.getpixel((x+round(32*s.scale), y+round(32*s.scale)))
        require(inside != outside, 'desktop card is missing')
        if rounded and not s.shadows:
            require(corner == outside, 'desktop card corner is not rounded enough')
        elif not rounded:
            require(corner == inside, 'desktop card did not fall back to square corners')
    s.move(*[v/s.scale for v in center(pattern(image, RED))])
    selected = s.stable('overview-selected')
    if s.radius and rounded and not s.shadows:
        # Read the native thumbnail accent from the copied fixture. Derive
        # its outer extent from straight stripes, so snapshot padding cannot hide
        # a square frame behind a rounded client or desktop card.
        theme = 'Intide-Dark' if s.dark else 'Intide'
        themerc = s.out / 'data/themes' / theme / 'labwc/themerc'
        accent_values = [line.split(':', 1)[1].strip() for line in themerc.read_text().splitlines()
                         if line.split(':', 1)[0].strip() ==
                         'osd.window-switcher.style-thumbnail.item.active.border.color']
        require(len(accent_values) == 1, 'fixture must define one native thumbnail accent')
        value = accent_values[0]
        require(len(value) == 7 and value.startswith('#') and
                all(c in '0123456789abcdefABCDEF' for c in value[1:]),
                f'fixture thumbnail accent is not an opaque RGB colour: {value}')
        accent = tuple(bytes.fromhex(value[1:]))
        left, top, right, bottom = bounds(selected, accent)
        cx, cy = (left + right) // 2, (top + bottom) // 2
        require(selected.getpixel((cx, top + 1)) == accent and
                selected.getpixel((left + 1, cy)) == accent,
                'rounded hover highlight lost its top/side accent stripes')
        background = image.getpixel((left - 8, top - 8))
        for point in ((left + 1, top + 1), (right - 2, top + 1),
                      (left + 1, bottom - 2), (right - 2, bottom - 2)):
            require(image.getpixel(point) == background and
                    selected.getpixel(point) == background,
                    f'hover accent frame has a square outer corner at {point}')
    s.key('Escape')
    final = s.stable('restored')
    require([pattern(final, c) for c in (RED, GREEN)] == original, 'scale/transform exit changed native geometry')
    s.invariant([red, green], before)
    if s.backdrop is not None:
        # Wait for the reload via a capability change before toggling again.
        s.reload(enabled=False)
        (s.config / 'themerc-override').write_text('overview.bg.color: #ececec\n')
        s.reload()
        s.key('F12')
        updated = s.stable('light-taskbar')
        require(updated.getpixel((40, 20)) == updated.getpixel((640, 80)) == (236, 236, 236),
                'overview backdrop or uncovered desktop card did not pick up the changed color')
        s.key('Escape')
    if s.shadows and s.backdrop is None:
        # Slide to the empty workspace, then reopen for a clean render at the same position.
        s.open()
        s.click(1270, 360)
        s.expect('shadow-sliding', lambda im: require(
            bounds(im, RED, False) is None, 'workspace slide did not finish'))
        slid = s.stable('shadow-after-slide')
        s.key('Escape')
        s.stable('closed-after-slide')
        s.key('F12')
        reopened = s.stable('shadow-after-reopen')
        strip = (0, 0, image.width, round(110*s.scale))
        require(ImageChops.difference(slid.crop(strip), reopened.crop(strip)).getbbox() is None,
                'workspace slide left shadow trails')
        s.key('Escape')


def focus_changes(s):
    red, green = s.app('red'), s.app('green')
    red.send('activate'); s.stats(red); s.open()
    opened = s.stats(red)
    red.send('minimize'); red.wait(lambda line: line == 'state 1')
    s.key('Escape'); s.stable('minimized-focus-restored')
    current = s.stats(red)
    require(not current['keyboard_focus'] and current['enters'] == opened['enters'],
            'Escape entered the previously focused but now minimized client')
    before_red, before_green = current, s.stats(green)
    s.key('a')
    require(s.stats(green)['keys'] == before_green['keys'] + 2 and
            s.stats(red)['keys'] == before_red['keys'], 'focus did not fall back to visible client')
    red.send('activate'); s.stats(red); s.stable('restored-before-drag')
    image = s.open(); opened = s.stats(red)
    x, y = center(pattern(image, RED))
    s.move(x, y); s.command('button 272 1'); s.move(x+40, y+30)
    s.move(1260, 100); s.command('button 272 0'); s.key('Escape')
    s.stable('moved-focus-restored'); current = s.stats(red)
    require(not current['keyboard_focus'] and current['enters'] == opened['enters'],
            'Escape entered previously focused client now on another desktop')
    before_green = s.stats(green); s.key('a')
    require(s.stats(green)['keys'] == before_green['keys'] + 2, 'DND focus fallback is not current-desktop client')

    # A fresh focused A on this desktop is actually destroyed after its
    # middle-click close request; the recorder deliberately needs explicit quit.
    doomed = s.app('stage')
    require(s.stats(doomed)['keyboard_focus'], 'destroyed-focus setup did not focus A')
    image = s.open(); before_green = s.stats(green)
    s.click(*center(pattern(image, RED)), button=274)
    doomed.wait(lambda line: line == 'close 1')
    doomed.send('quit')
    require(doomed.process.wait(timeout=5) == 0, 'focused client did not exit cleanly')
    s.expect('focused-client-destroyed', lambda im: require(
        bounds(im, RED, False) is None, 'destroyed focused client left a proxy'))
    require(not s.stats(green)['keyboard_focus'], 'client focus escaped overview before Escape')
    s.key('Escape'); s.stable('destroyed-focus-restored')
    current = s.stats(green)
    require(current['keyboard_focus'] and current['enters'] == before_green['enters'] + 1,
            'Escape failed to restore keyboard focus to B after focused A was destroyed')
    s.key('a')
    require(s.stats(green)['keys'] == current['keys'] + 2,
            'B did not receive keyboard input after destroyed-focus fallback')


def multi_output(s):
    s.key('F10')
    # Nonzero negative origin exercises layout-to-output translations. Keep
    # the neighbouring output adjacent to the stage's exposed right-hand card.
    s.randr('--output', 'HEADLESS-1', '--pos', '-1280,-120',
            '--output', 'OVERVIEW-SPARE', '--custom-mode', '1280x720', '--pos', '0,-120')
    s.move(200, 200, width=2560, height=720)
    red = s.app('stage')
    neighbour = s.app('neighbour'); neighbour.send('color 2040e0')
    # MoveToOutput's normal placement rules must have placed real content on
    # the adjacent output before any clipping assertions are evaluated.
    deadline = time.monotonic() + 4
    while True:
        other = s.shot('neighbour-before', 'OVERVIEW-SPARE')
        if bounds(other, BLUE, False): break
        require(time.monotonic() < deadline, 'neighbour client not on spare output')
        time.sleep(.04)
    pattern(other, BLUE)
    red.send('activate'); s.stats(red)
    s.move(200, 200, width=2560, height=720)
    original = pattern(s.stable('origin-before'), RED)
    before = [s.stats(c) for c in (red, neighbour)]
    s.key('F12'); image = s.stable('origin-overview')
    require(pattern(image, RED) != original, 'negative-origin overview did not open')
    require(bounds(image, BLUE, False) is None, 'other output view included on overview stage')
    after = s.shot('neighbour-during', 'OVERVIEW-SPARE')
    require(ImageChops.difference(other, after).getbbox() is None,
            'overview/card peeking spilled pixels onto adjacent output')
    s.key('Escape')
    require(pattern(s.stable('origin-restored'), RED) == original, 'negative-origin exit changed geometry')
    s.invariant([red, neighbour], before)


CASES = {'modal': modal, 'activation': activation, 'updates': updates,
         'desktops': desktops, 'lock': lock, 'output-destroy': output_destroy,
         'protocol': protocol, 'policies': policies, 'rendering': rendering,
         'focus-changes': focus_changes, 'multi-output': multi_output}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--source', type=Path, default=ROOT / 'labwc')
    parser.add_argument('--renderer', choices=['pixman', 'gles2'], default='pixman')
    parser.add_argument('--render-node', type=Path)
    parser.add_argument('--cases', default=','.join(CASES))
    parser.add_argument('--skip-layout', action='store_true', help='run integration cases without the separate pure layout test')
    args = parser.parse_args()
    cases = args.cases.split(',')
    if any(c not in CASES for c in cases): parser.error(f'cases must be from {list(CASES)}')
    missing = [t for t in ('cc', 'pkg-config', 'wayland-scanner', 'grim', 'wlr-randr') if not shutil.which(t)]
    if missing:
        print('SKIP: missing tools: ' + ', '.join(missing)); return 77
    if not args.binary.is_file():
        print(f'SKIP: compositor binary unavailable: {args.binary}'); return 77
    args.binary = args.binary.resolve(); args.source = args.source.resolve()
    if args.renderer == 'gles2':
        args.render_node = args.render_node or next(iter(sorted(Path('/dev/dri').glob('renderD*'))), None)
        if args.render_node is None or not args.render_node.is_char_device():
            print('SKIP: GLES2 needs a DRM render node; none available (use --render-node)'); return 77
    args.output.mkdir(parents=True, exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix='overview-', dir=args.output.resolve()))
    print(f'Artifacts: {out}', flush=True)
    results = []
    try:
        build(out, args.source)
        if not args.skip_layout:
            completed = subprocess.run([str(out / 'layout-test')], text=True, capture_output=True, timeout=15)
            (out / 'layout.log').write_text(completed.stdout + completed.stderr)
            results.append(dict(case='pure-layout', status='PASS' if completed.returncode == 0 else 'FAIL'))
            print(results[-1]['status'], 'pure-layout', flush=True)
        for name in cases:
            variants = [('light', {})]
            if name == 'rendering':
                variants += [('dark', dict(dark=True)), ('animated', dict(animations=True)),
                             ('fractional', dict(scale=1.25)), ('rotate-90', dict(scale=1.25, transform='90')),
                             ('flip-180', dict(scale=1.5, transform='flipped-180')),
                             ('rounded', dict(radius=12)), ('dark-taskbar', dict(backdrop='1c1c1c', shadows=True)),
                             ('dark-taskbar-no-shadows', dict(backdrop='1c1c1c')),
                             ('card-shadow', dict(shadows=True, radius=12, scale=1.25, animations=True))]
            for variant, options in variants:
                label = f'{name}-{variant}'
                try:
                    with Session(args, out, out / label, **options) as session:
                        CASES[name](session)
                        require(session.compositor.process.poll() is None, 'compositor exited unexpectedly')
                    results.append(dict(case=label, status='PASS'))
                    print('PASS', label, flush=True)
                except (AssertionError, subprocess.SubprocessError, OSError) as error:
                    # Failures are retained and cause nonzero exit; nothing is
                    # silently ignored and no unsupported feature becomes PASS.
                    results.append(dict(case=label, status='FAIL', error=f'{type(error).__name__}: {error}'))
                    print('FAIL', label, error, flush=True)
        results.append(dict(case='native-touch-gesture-injection', status='SKIP',
                            reason='Wayland virtual-pointer cannot inject touch/swipe. Run test-overview-gesture.c and fake-event routing tests; native client records touch if present.'))
    finally:
        (out / 'results.json').write_text(json.dumps(dict(binary=str(args.binary), renderer=args.renderer,
                                                        results=results), indent=2) + '\n')
    failed = sum(r['status'] == 'FAIL' for r in results)
    print(f'{sum(r["status"] == "PASS" for r in results)} PASS, {failed} FAIL; results: {out / "results.json"}')
    print('SKIP native touch/gesture injection: no standard virtual-touch/swipe protocol; see separate fake-event tests.')
    return int(bool(failed))


if __name__ == '__main__':
    raise SystemExit(main())
