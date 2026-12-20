#!/usr/bin/env python3
"""Real-protocol, private headless labwc fractional pixel regression.

Requires existing cc, pkg-config, wayland-scanner, wayland development protocols,
wlr-randr, grim and Pillow. No install, host display, input injection or IPC.
Example: python smoke-fractional-scale.py --binary /path/labwc --output /tmp/scale
Use --scales 1.99609375 for an exact wl_fixed output scale just below 2.
Client buffer expectations use the advertised 1/120 protocol scale, not output scale.
GLES2 opts into a DRM render node (auto-detected or explicit --render-node).
Results, source buffer metadata, screenshots and logs remain in a unique run dir.
"""
import argparse
from fractions import Fraction
import json
import math
import os
from pathlib import Path
import queue
import shlex
import shutil
import subprocess
import tempfile
import threading
import time

from PIL import Image, ImageChops

HERE = Path(__file__).resolve().parent
PROTOCOLS = {
    'xdg-shell': 'stable/xdg-shell/xdg-shell.xml',
    'fractional-scale-v1': 'staging/fractional-scale/fractional-scale-v1.xml',
    'viewporter': 'stable/viewporter/viewporter.xml',
    'xdg-decoration': 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml',
}
GREEN = (0, 255, 0)
# Independent x/y parity plus all four quarter-scale phases.
POSITIONS = [(100, 80), (101, 80), (100, 81), (101, 81), (102, 82), (103, 83)]
SIZES = [(160, 100), (161, 101)]
MODES = ['native', 'margin', 'subsurface', 'ssd', 'outline']


def inspect(image, source, mode, scale):
    """Check native extent AND alternating pixels: nearest filtering cannot cheat."""
    r, g, b = image.split()
    equal = ImageChops.lighter(ImageChops.difference(r, g), ImageChops.difference(g, b))
    mask = ImageChops.multiply(equal.point(lambda v: 255 if v == 0 else 0),
                               r.point(lambda v: 255 if 8 <= v <= 248 else 0))
    box = mask.getbbox()
    assert box, 'checkerboard absent'
    x0, y0, x1, y1 = box
    errors = []
    expected = source['source'][2:]
    actual = [x1 - x0, y1 - y0]
    if actual != expected:
        errors.append(f'extent {actual} != native source {expected}')
    px = image.load()
    # Stay clear of CSD edges, rounded clipping and decoration antialiasing.
    grey = repeated = samples = 0
    for y in range(y0 + 8, y1 - 8):
        for x in range(x0 + 8, x1 - 8):
            value = px[x, y]
            samples += 1
            if value not in ((16, 16, 16), (240, 240, 240)):
                grey += 1
            else:
                repeated += int(value == px[x + 1, y]) + int(value == px[x, y + 1])
    if not samples:
        errors.append('no interior samples')
    if grey:
        errors.append(f'{grey}/{samples} resampled interior pixels')
    if repeated:
        errors.append(f'{repeated} repeated horizontal/vertical checker neighbours')
    widths = {}
    if mode in ('ssd', 'outline'):
        cx, cy = (x0 + x1) // 2, (y0 + y1) // 2
        # SSD's top border sits above its caption; sample caption centre upwards.
        starts = {'left': (x0 - 1, cy, -1, 0), 'right': (x1, cy, 1, 0),
                  'bottom': (cx, y1, 0, 1), 'top': (cx, y0 - 1, 0, -1)}
        if mode == 'ssd':
            x, y, _, _ = starts['top']
            while y >= 0 and px[x, y] == (255, 0, 0):
                y -= 1
            starts['top'] = (x, y, 0, -1)
        for side, (x, y, dx, dy) in starts.items():
            count = 0
            while 0 <= x < image.width and 0 <= y < image.height and px[x, y] == GREEN:
                count += 1
                x += dx; y += dy
            widths[side] = count
        wanted = math.floor(scale + 1e-8)
        if any(w != wanted for w in widths.values()):
            errors.append(f'border {widths} != uniform {wanted} physical px')
    if mode == 'subsurface':
        cx, cy = (x0 + x1) // 2, (y0 + y1) // 2
        neighbours = [px[x0 - 1, cy], px[x1, cy], px[cx, y0 - 1], px[cx, y1]]
        # The parent uses integer buffer scale 2: resampling its client-owned
        # green ring at fractional output scales is valid. Reject gaps, not AA.
        if any(r != 0 or g == 0 or b != 0 for r, g, b in neighbours):
            errors.append(f'subsurface/frame gap or non-green ring: {neighbours}')
    return dict(bounds=list(box), native_extent=expected, observed_extent=actual,
                interior_samples=samples, grey_pixels=grey, repeated_neighbours=repeated,
                border_widths=widths, errors=errors)


def self_check():
    image = Image.new('RGB', (60, 60))
    for y in range(10, 50):
        for x in range(10, 50):
            v = 240 if (x + y) % 2 else 16
            image.putpixel((x, y), (v, v, v))
    source = {'source': [0, 0, 40, 40]}
    assert not inspect(image, source, 'native', 1)['errors']
    blurred = image.copy()
    blurred.putpixel((25, 25), (128, 128, 128))
    assert inspect(blurred, source, 'native', 1)['grey_pixels'] == 1
    # Nearest resampling may keep pure colours, but cannot preserve extent/parity.
    nearest = Image.new('RGB', image.size)
    nearest.paste(image.crop((10, 10, 50, 50)).resize((39, 40), Image.Resampling.NEAREST), (10, 10))
    result = inspect(nearest, source, 'native', 1)
    assert result['repeated_neighbours'] and result['errors']
    for scale, width in ((1.5, 1), (2, 2)):
        framed = image.copy()
        for y in range(10 - width, 50 + width):
            for x in range(10 - width, 50 + width):
                if x < 10 or x >= 50 or y < 10 or y >= 50:
                    framed.putpixel((x, y), GREEN)
        assert not inspect(framed, source, 'outline', scale)['errors']
        assert inspect(framed, source, 'outline', 2 if scale == 1.5 else 1.5)['errors']
    parent = image.copy()
    for x, y in ((9, 30), (50, 30), (30, 9), (30, 50)):
        parent.putpixel((x, y), (0, 139, 0))
    assert not inspect(parent, source, 'subsurface', 1.5)['errors']
    parent.putpixel((9, 30), (0, 0, 0))
    assert inspect(parent, source, 'subsurface', 1.5)['errors']


def stop(process):
    if process is not None and process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def start(command, env, log_path, stdin=None):
    sink = queue.Queue()
    process = subprocess.Popen(command, env=env, stdin=stdin, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, bufsize=1)
    def drain():
        with log_path.open('w') as log:
            for line in process.stdout:
                log.write(line); log.flush(); sink.put(line.strip())
        sink.put(None)
    thread = threading.Thread(target=drain, daemon=True)
    thread.start()
    return process, sink, thread


def wait(sink, predicate, timeout=8):
    deadline = time.monotonic() + timeout
    while True:
        line = sink.get(timeout=max(.01, deadline - time.monotonic()))
        if line is None:
            raise RuntimeError('process exited before expected protocol event; inspect log')
        if predicate(line):
            return line
        if time.monotonic() >= deadline:
            raise TimeoutError('protocol event timeout')


def build_client(out):
    datadir = Path(subprocess.check_output(
        ['pkg-config', '--variable=pkgdatadir', 'wayland-protocols'], text=True).strip())
    sources = [HERE / 'smoke-fractional-client.c']
    for name, relative in PROTOCOLS.items():
        xml = datadir / relative
        for kind, suffix in [('client-header', '.h'), ('private-code', '.c')]:
            subprocess.run(['wayland-scanner', kind, str(xml), str(out / (name + suffix))], check=True)
        sources.append(out / (name + '.c'))
    flags = shlex.split(subprocess.check_output(
        ['pkg-config', '--cflags', '--libs', 'wayland-client'], text=True))
    client = out / 'client'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                    '-Wno-missing-field-initializers', '-I', str(out), *map(str, sources),
                    '-o', str(client), *flags, '-lm'], check=True)
    return client


def run_scale(binary, client_binary, run, scale, renderer, modes, render_node):
    out = run / f'scale-{scale:.8g}'
    out.mkdir()
    for name in ('runtime', 'home', 'config', 'data', 'cache', 'empty-config', 'empty-data'):
        (out / name).mkdir(mode=0o700)
    config = out / 'config'
    theme = out / 'data/themes/Fractional/labwc'
    shutil.copytree(HERE.parent.parent / 'data/labwc/themes/Intide/labwc', theme)
    # Opaque diagnostic colours keep client, border and caption unambiguous.
    (theme / 'themerc').write_text('''border.width: 1
padding.height: 0
window.active.border.color: #00ff00
window.inactive.border.color: #00ff00
window.active.title.bg.color: #ff0000
window.inactive.title.bg.color: #ff0000
window.active.label.text.color: #ff0000
window.inactive.label.text.color: #ff0000
''')
    rules = []
    cases = []
    for mode in modes:
        for x, y in POSITIONS:
            for w, h in SIZES:
                name = f'{mode}-{x}-{y}-{w}-{h}'
                cases.append((name, mode, x, y, w, h))
                rules.append(f'<windowRule identifier="{name}" outlineFrame="{"yes" if mode == "outline" else "no"}">'
                             f'<action name="MoveTo" x="{x}" y="{y}" /></windowRule>')
    (config / 'rc.xml').write_text('''<labwc_config>
<core><decoration>client</decoration><windowAnimations>no</windowAnimations></core>
<theme><name>Fractional</name><cornerRadius>8</cornerRadius><dropShadows>no</dropShadows>
<titlebar><layout>:</layout></titlebar></theme>
<windowRules>''' + ''.join(rules) + '</windowRules></labwc_config>')
    for name in ('autostart', 'shutdown', 'environment', 'xinitrc', 'menu.xml'):
        (config / name).write_text('')
    # Allowlist, not a copy of os.environ: no inherited session/socket/config hooks.
    env = dict(PATH='/usr/bin:/bin', LANG='C.UTF-8', HOME=str(out / 'home'),
               XDG_RUNTIME_DIR=str(out / 'runtime'), XDG_CONFIG_HOME=str(config),
               XDG_CONFIG_DIRS=str(out / 'empty-config'), XDG_DATA_HOME=str(out / 'data'),
               XDG_DATA_DIRS=str(out / 'empty-data'), XDG_CACHE_HOME=str(out / 'cache'),
               WLR_BACKENDS='headless', WLR_HEADLESS_OUTPUTS='1', WLR_RENDERER=renderer,
               WLR_LIBINPUT_NO_DEVICES='1', LIBSEAT_BACKEND='noop',
               WLR_RENDER_DRM_DEVICE=str(render_node), WLR_RENDERER_ALLOW_SOFTWARE='1',
               LIBGL_ALWAYS_SOFTWARE='1', GALLIUM_DRIVER='llvmpipe', GSETTINGS_BACKEND='memory')
    compositor = client = None
    threads = []
    results = []
    try:
        compositor, events, thread = start([str(binary), '-d', '-C', str(config)], env, out / 'compositor.log')
        threads.append(thread)
        env['WAYLAND_DISPLAY'] = wait(events, lambda s: 'WAYLAND_DISPLAY=' in s).split('WAYLAND_DISPLAY=')[-1]
        # Integral logical output dimensions prevent grim from rescaling the capture.
        numerator = Fraction(scale).limit_denominator(256).numerator
        width = numerator * math.ceil(1280 / numerator)
        height = numerator * math.ceil(720 / numerator)
        subprocess.run(['wlr-randr', '--output', 'HEADLESS-1', '--custom-mode',
                        f'{width}x{height}', '--scale', str(scale)],
                       env=env, check=True, timeout=8, capture_output=True)
        state = subprocess.check_output(['wlr-randr', '--json'], env=env, text=True, timeout=8)
        (out / 'output-state.json').write_text(state)
        output = next(o for o in json.loads(state) if o['name'] == 'HEADLESS-1')
        assert abs(output['scale'] - scale) < 1e-6, output
        assert any(m['current'] and m['width'] == width and m['height'] == height
                   for m in output['modes']), output
        def shot(path):
            subprocess.run(['grim', str(path)], env=env, check=True,
                           timeout=8, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
            with Image.open(path) as image:
                assert image.size == (width, height), 'capture is not physical output resolution'
                return image.convert('RGB')
        for name, mode, x, y, w, h in cases:
            try:
                client, events, thread = start([str(client_binary), name, str(w), str(h), mode],
                                               env, out / f'{name}.log')
                threads.append(thread)
                preferred = json.loads(wait(events, lambda s: s.startswith('{') and
                                            'preferred_scale120' in json.loads(s)))['preferred_scale120']
                line = wait(events, lambda s: s.startswith('{') and json.loads(s).get('scale120') == preferred)
                source = json.loads(line)
                # Two equal captures after protocol commit exclude map/damage races.
                path = out / f'{name}.png'
                previous = None
                deadline = time.monotonic() + 5
                while True:
                    image = shot(path)
                    if previous is not None and image.tobytes() == previous.tobytes():
                        break
                    if time.monotonic() > deadline:
                        raise TimeoutError('frame never stabilized')
                    previous = image
                    time.sleep(.04)
                result = inspect(image, source, mode, scale)
                result.update(case=name, mode=mode, scale=scale, requested=[x, y, w, h], source=source)
                if mode == 'native':
                    origin = [math.floor(x * scale + .5), math.floor(y * scale + .5)]
                    if result['bounds'][:2] != origin:
                        result['errors'].append(f'placement {result["bounds"][:2]} != {origin}')
                if source['logical'] != [w, h]:
                    result['errors'].append(f'unexpected configured size {source["logical"]}')
                results.append(result)
                if result['errors']:
                    print(f'FAIL {scale:g} {name}: ' + '; '.join(result['errors']), flush=True)
            except Exception as error:
                results.append(dict(case=name, mode=mode, scale=scale, errors=[f'{type(error).__name__}: {error}']))
                print(f'ERROR {scale:g} {name}: {error}', flush=True)
            finally:
                stop(client)
                client = None
        return results
    finally:
        stop(client)
        stop(compositor)
        for thread in threads:
            thread.join(timeout=2)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--renderer', choices=['pixman', 'gles2'], default='pixman')
    parser.add_argument('--render-node', type=Path, help='GLES2 DRM render node; defaults to first /dev/dri/renderD*')
    parser.add_argument('--scales', default='1,1.25,1.5,1.75,2,2.25')
    parser.add_argument('--modes', default=','.join(MODES))
    args = parser.parse_args()
    scales = [float(s) for s in args.scales.split(',')]
    if any(not math.isfinite(s) or not 1 <= s <= 2.25 or abs(s * 256 - round(s * 256)) > 1e-7 for s in scales):
        parser.error('output scales must be exact wl_fixed 1/256 quanta in [1,2.25]; near 1.99 use 1.99609375')
    render_node = Path('/dev/null')
    if args.renderer == 'gles2':
        render_node = args.render_node or next(iter(sorted(Path('/dev/dri').glob('renderD*'))), None)
        if render_node is None or not render_node.is_char_device() or not render_node.name.startswith('renderD'):
            parser.error('GLES2 requires an available DRM render node (--render-node /dev/dri/renderD128)')
        render_node = render_node.resolve()
    modes = args.modes.split(',')
    if not modes or any(mode not in MODES for mode in modes):
        parser.error(f'modes must be from {MODES}')
    binary = args.binary.resolve(strict=True)
    self_check()
    args.output.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix='fractional-', dir=args.output.resolve()))
    print(f'Artifacts: {run}', flush=True)
    results = []
    try:
        client = build_client(run)
        for scale in scales:
            try:
                results.extend(run_scale(binary, client, run, scale, args.renderer, modes, render_node))
            except Exception as error:
                results.append(dict(scale=scale, errors=[f'{type(error).__name__}: {error}']))
                print(f'ERROR scale {scale:g}: {error}', flush=True)
    finally:
        (run / 'results.json').write_text(json.dumps(dict(binary=str(binary), renderer=args.renderer,
                                                        render_node=str(render_node), results=results), indent=2) + '\n')
    failures = sum(bool(r['errors']) for r in results)
    print(f'{len(results) - failures}/{len(results)} PASS; {failures} FAIL; {run / "results.json"}')
    return bool(failures)


if __name__ == '__main__':
    raise SystemExit(main())
