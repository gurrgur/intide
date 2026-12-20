#!/usr/bin/env python3
"""Private transformed motion: raw partial capture versus damage-only full repaint.

Persistent copy_with_damage manager captures the first frame following input.
An always-mapped transparent overlay then damages the whole output WITHOUT
changing any pixels, window state or geometry. Raw SHM captures avoid grim/image
resampling. Blue background and rounded SSD/outline exercise corner blending.
"""
import argparse
from fractions import Fraction
import importlib.util
import hashlib
import json
import math
from pathlib import Path
import queue
import shlex
import shutil
import subprocess
import sys
import tempfile
import time

from PIL import Image, ImageChops

HERE = Path(__file__).resolve().parent
sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location('fractional', HERE / 'smoke-fractional-scale.py')
base = importlib.util.module_from_spec(spec)
spec.loader.exec_module(base)


def build_probe(out):
    xmls = {
        'layer-shell': next((HERE / 'src').glob('wlroots-*/protocol/wlr-layer-shell-unstable-v1.xml')),
        'screencopy': next((HERE / 'src').glob('wlroots-*/protocol/wlr-screencopy-unstable-v1.xml')),
        'virtual-keyboard': next((HERE / 'src').glob('wlroots-*/protocol/virtual-keyboard-unstable-v1.xml')),
    }
    for name, xml in xmls.items():
        for kind, suffix in [('client-header', '.h'), ('private-code', '.c')]:
            subprocess.run(['wayland-scanner', kind, str(xml), str(out / (name + suffix))], check=True)
    flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', '--libs',
                                                'wayland-client', 'xkbcommon'], text=True))
    executable = out / 'motion-probe'
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                    '-Wno-missing-field-initializers', '-I', str(out),
                    str(HERE / 'smoke-fractional-motion-client.c'),
                    *[str(out / (n + '.c')) for n in [*xmls, 'xdg-shell', 'viewporter']],
                    '-o', str(executable), *flags], check=True)
    return executable


def bounds(image):
    r, g, b = image.split()
    equal = ImageChops.lighter(ImageChops.difference(r, g), ImageChops.difference(g, b))
    return ImageChops.multiply(equal.point(lambda v: 255 if v == 0 else 0),
                              r.point(lambda v: 255 if 8 <= v <= 248 else 0)).getbbox()


def compare(partial, full):
    diff = ImageChops.difference(partial, full)
    r, g, b = diff.split()
    histogram = ImageChops.lighter(ImageChops.lighter(r, g), b).histogram()
    count = sum(histogram[1:])
    return diff, count, diff.getbbox()


def self_check():
    a = Image.new('RGB', (8, 8), 'blue')
    assert compare(a, a)[1:] == (0, None)
    b = a.copy(); b.putpixel((2, 3), (0, 250, 0))
    assert compare(a, b)[1:] == (1, (2, 3, 3, 4))


def run(args, out, client_binary, probe_binary, mode):
    directory = out / mode; directory.mkdir()
    for name in ('runtime', 'home', 'config', 'data', 'cache', 'empty-config', 'empty-data'):
        (directory / name).mkdir(mode=0o700)
    config = directory / 'config'
    theme = directory / 'data/themes/Fractional/labwc'
    shutil.copytree(HERE.parent.parent / 'data/labwc/themes/Intide/labwc', theme)
    (theme / 'themerc').write_text('''border.width: 1
padding.height: 0
window.active.border.color: #00ff00
window.inactive.border.color: #00ff00
window.active.title.bg.color: #ff0000
window.inactive.title.bg.color: #ff0000
window.active.label.text.color: #ff0000
window.inactive.label.text.color: #ff0000
''')
    (config / 'rc.xml').write_text(f'''<labwc_config>
<core><decoration>client</decoration><windowAnimations>no</windowAnimations></core>
<theme><name>Fractional</name><cornerRadius>8</cornerRadius><dropShadows>no</dropShadows>
<titlebar><layout>:</layout></titlebar></theme>
<keyboard><keybind key="F6"><action name="MoveRelative" x="0" y="1" /></keybind>
<keybind key="F7"><action name="MoveRelative" x="0" y="-1" /></keybind></keyboard>
<windowRules><windowRule identifier="motion-checker" outlineFrame="{'yes' if mode == 'outline' else 'no'}">
<action name="MoveTo" x="100" y="80" /></windowRule></windowRules>
</labwc_config>''')
    for name in ('autostart', 'shutdown', 'environment', 'xinitrc', 'menu.xml'):
        (config / name).write_text('')
    env = dict(PATH='/usr/bin:/bin', LANG='C.UTF-8', HOME=str(directory / 'home'),
               XDG_RUNTIME_DIR=str(directory / 'runtime'), XDG_CONFIG_HOME=str(config),
               XDG_CONFIG_DIRS=str(directory / 'empty-config'), XDG_DATA_HOME=str(directory / 'data'),
               XDG_DATA_DIRS=str(directory / 'empty-data'), XDG_CACHE_HOME=str(directory / 'cache'),
               WLR_BACKENDS='headless', WLR_HEADLESS_OUTPUTS='1', WLR_RENDERER=args.renderer,
               WLR_LIBINPUT_NO_DEVICES='1', LIBSEAT_BACKEND='noop',
               WLR_RENDER_DRM_DEVICE=str(args.render_node), WLR_RENDERER_ALLOW_SOFTWARE='1',
               GSETTINGS_BACKEND='memory')
    processes = []; threads = []; results = []
    def start(command, name, stdin=None, process_env=None):
        p, q, t = base.start(command, process_env or env, directory / (name + '.log'), stdin)
        processes.append(p); threads.append(t)
        return p, q
    def send(process, command):
        process.stdin.write(command + '\n'); process.stdin.flush()
    try:
        compositor, events = start([str(args.binary), '-d', '-C', str(config)], 'compositor')
        env['WAYLAND_DISPLAY'] = base.wait(events, lambda s: 'WAYLAND_DISPLAY=' in s).split('WAYLAND_DISPLAY=')[-1]
        numerator = Fraction(args.scale).limit_denominator(256).numerator
        width = numerator * math.ceil(1280 / numerator)
        height = numerator * math.ceil(720 / numerator)
        subprocess.run(['wlr-randr', '--output', 'HEADLESS-1', '--custom-mode', f'{width}x{height}',
                        '--scale', str(args.scale), '--transform', args.transform], env=env, check=True,
                       capture_output=True, timeout=8)
        state = json.loads(subprocess.check_output(['wlr-randr', '--json'], env=env, text=True, timeout=8))
        (directory / 'output-state.json').write_text(json.dumps(state, indent=2))
        output = next(o for o in state if o['name'] == 'HEADLESS-1')
        assert abs(output['scale'] - args.scale) < 1e-6 and output['transform'] == args.transform, output
        assert any(m['current'] and (m['width'], m['height']) == (width, height)
                   for m in output['modes']), output
        probe, captures = start([str(probe_binary)], 'probe', subprocess.PIPE)
        base.wait(captures, lambda s: s == 'initialized')
        client, paints = start([str(client_binary), 'motion-checker', '161', '101', mode], 'checker',
                               subprocess.PIPE, {**env, 'CHECKER_COMMANDS': '1'})
        preferred = json.loads(base.wait(paints, lambda s: s.startswith('{') and 'preferred_scale120' in s))['preferred_scale120']
        source = json.loads(base.wait(paints, lambda s: s.startswith('{') and json.loads(s).get('scale120') == preferred))
        (directory / 'source.json').write_text(json.dumps(source, indent=2))
        def capture(name, trigger, target=None):
            path = directory / (name + '.ppm')
            send(probe, f'arm {path}')
            base.wait(captures, lambda s: s == 'armed')
            send(target or probe, trigger)
            damage = []
            while True:
                line = captures.get(timeout=8)
                if line is None:
                    raise RuntimeError('probe exited')
                if line.startswith('damage '):
                    damage.append(list(map(int, line.split()[1:])))
                if line.startswith('ready '):
                    break
            with Image.open(path) as raw:
                assert raw.size == (width, height), 'capture not native output dimensions (raw orientation)'
                image = raw.convert('RGB')
            return image, dict(file=str(path), damage=damage, ready=line, raw_size=list(image.size))
        # Reset the persistent manager's initially full damage before testing input.
        previous, warm = capture('warmup', 'full')
        assert previous.getpixel((0, 0)) == (0, 0, 255), 'raw capture background is not blue'
        batch_start = bounds(previous)
        batch_moves = 0
        time.sleep(.05)
        for step in range(args.steps):
            # Alternate one-pixel Y motion and a SHM checker inversion, each captured
            # separately. Several partial frames drain full-repaint buffer-age history.
            moving = args.actions == 'motion' or step % 2 == 1
            direction = 1 if (step // (8 if args.actions == 'motion' else 16)) % 2 == 0 else -1
            action = f'key {64 if direction > 0 else 65}' if moving else 'redraw'
            batch_moves += int(moving)
            if (step + 1) % args.capture_interval and step != args.steps - 1:
                # Frame callbacks pace real output frames without synchronous GPU readback.
                if moving:
                    send(probe, f'key-frame {64 if direction > 0 else 65}')
                    tick = base.wait(captures, lambda s: s.startswith('tick '))
                else:
                    send(client, action)
                    tick = base.wait(paints, lambda s: s.startswith('{') and 'frame_generation' in s)
                results.append(dict(mode=mode, step=step, action='move' if moving else 'redraw',
                                    direction=direction if moving else 0, errors=[], captured=False,
                                    compared=False, frame_callback=tick))
                continue
            partial, partial_meta = capture(f'{step:03}-partial', action, None if moving else client)
            pbox, previous_box = bounds(partial), bounds(previous)
            errors = []
            if not pbox or (moving and args.scale >= 1 and pbox == previous_box):
                errors.append('fixture: configured MoveRelative did not move checker')
            if args.capture_interval == 1 and not moving and pbox != previous_box:
                errors.append('fixture: SHM redraw changed checker bounds')
            if args.capture_interval == 1 and not moving and not ImageChops.difference(partial, previous).getbbox():
                errors.append('fixture: SHM redraw did not change pixels')
            full_area = partial.width * partial.height
            partial_area = sum(w * h for _, _, w, h in partial_meta['damage'])
            if not 0 < partial_area < full_area:
                errors.append('fixture: partial capture has empty or full-output damage')
            result = dict(mode=mode, step=step, action='move' if moving else 'redraw',
                          direction=direction if moving else 0, errors=errors, partial_bounds=pbox,
                          previous_bounds=previous_box, partial=partial_meta, compared=False, captured=True)
            previous = partial
            if (step + 1) % args.reference_interval == 0 or step == args.steps - 1:
                full, full_meta = capture(f'{step:03}-full', 'full')
                full2, full2_meta = capture(f'{step:03}-full-confirm', 'full')
                diff, count, diffbox = compare(partial, full)
                _, unstable, _ = compare(full, full2)
                diff.save(directory / f'{step:03}-diff.png')
                fbox = bounds(full)
                if batch_moves and fbox == batch_start:
                    errors.append('fixture: complete motion batch did not move checker')
                batch_start = fbox
                batch_moves = 0
                if pbox != fbox:
                    errors.append('partial/full checker bounds differ (stale render or geometry mismatch)')
                reference_area = sum(w * h for _, _, w, h in full_meta['damage'])
                if reference_area < full_area:
                    errors.append('fixture: reference did not damage full output')
                if unstable:
                    errors.append(f'fixture: repeated same-scene full repaint differs at {unstable} pixels')
                if count:
                    errors.append(f'partial/full mismatch: {count} pixels, bbox={diffbox}')
                result.update(compared=True, changed_pixels=count, diff_bounds=diffbox,
                              full_bounds=fbox, full=full_meta, full_confirm=full2_meta,
                              full_confirm_changed_pixels=unstable)
                previous = full
            results.append(result)
            status = 'FAIL' if errors else 'PASS' if result['compared'] else 'CAPTURE'
            print(f'{status} {mode} step={step} {result["action"]}: '
                  f'partial damage area={partial_area}/{full_area}; ' + '; '.join(errors), flush=True)
        return results
    finally:
        for process in reversed(processes): base.stop(process)
        for thread in threads: thread.join(timeout=2)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--renderer', choices=['pixman', 'gles2'], default='gles2')
    parser.add_argument('--render-node', type=Path, default=Path('/dev/dri/renderD128'))
    parser.add_argument('--scale', type=float, default=1.75)
    parser.add_argument('--transform', choices=['normal', '90', '180', '270', 'flipped', 'flipped-90', 'flipped-180', 'flipped-270'], default='270')
    parser.add_argument('--actions', choices=['motion', 'mixed'], default='mixed')
    parser.add_argument('--steps', type=int, default=48)
    parser.add_argument('--capture-interval', type=int, default=8,
                        help='capture every N actions; default avoids readback synchronization between partial frames')
    parser.add_argument('--reference-interval', type=int, default=8,
                        help='partial frames between full references; >=4 drains buffer-age history')
    parser.add_argument('--modes', default='outline,ssd')
    args = parser.parse_args()
    if not math.isfinite(args.scale) or not .5 <= args.scale <= 2.25 or args.scale * 256 != round(args.scale * 256):
        parser.error('scale must be an exact wl_fixed quantum in [.5,2.25]')
    if not 1 <= args.steps <= 256: parser.error('steps must be in [1,256]')
    if not 4 <= args.reference_interval <= 64: parser.error('reference interval must be in [4,64]')
    if not 1 <= args.capture_interval <= args.reference_interval or args.reference_interval % args.capture_interval:
        parser.error('capture interval must divide reference interval')
    if any(m not in ('outline', 'ssd') for m in args.modes.split(',')): parser.error('modes: outline,ssd')
    args.binary = args.binary.resolve(strict=True)
    if args.renderer == 'pixman': args.render_node = Path('/dev/null')
    elif not args.render_node.is_char_device() or not args.render_node.name.startswith('renderD'):
        parser.error('GLES2 needs a DRM render node')
    self_check()
    args.output.mkdir(parents=True, exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix='fractional-motion-', dir=args.output.resolve()))
    print(f'Artifacts: {out}', flush=True)
    results = []
    binary_hash = hashlib.sha256(args.binary.read_bytes()).hexdigest()
    try:
        client = base.build_client(out)
        probe = build_probe(out)
        for mode in args.modes.split(','):
            try: results.extend(run(args, out, client, probe, mode))
            except Exception as error:
                results.append(dict(mode=mode, errors=[f'fixture: {type(error).__name__}: {error}']))
                print(f'ERROR {mode}: {error}', flush=True)
    finally:
        after_hash = hashlib.sha256(args.binary.read_bytes()).hexdigest()
        if after_hash != binary_hash:
            results.append(dict(errors=['fixture: binary changed during run']))
        (out / 'results.json').write_text(json.dumps(dict(binary=str(args.binary), renderer=args.renderer,
            render_node=str(args.render_node), scale=args.scale, transform=args.transform,
            reference_interval=args.reference_interval, capture_interval=args.capture_interval,
            actions=args.actions, binary_sha256=binary_hash, binary_sha256_after=after_hash, results=results), indent=2) + '\n')
    failures = sum(bool(r['errors']) for r in results)
    compared = sum(r.get('compared', False) for r in results)
    print(f'{len(results)} actions; {compared} partial/full comparisons; {failures} FAIL; {out / "results.json"}')
    return bool(failures)


if __name__ == '__main__':
    raise SystemExit(main())
