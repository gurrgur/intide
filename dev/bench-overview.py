#!/usr/bin/env python3
"""Isolated hardware-GLES2 overview cadence/CPU benchmark (never GPU duration).

python3 dev/bench-overview.py --binary /tmp/labwc-overview-quality-baseline \
    --output /tmp/overview-baseline
python3 dev/bench-overview.py --self-test

Uses smoke-overview's private headless compositor and native clients. A static,
2880x1800 SHM wallpaper remains full resolution. A separate 1x1 overlay surface
requests wp_presentation feedback and damages only its pixel continuously. This
controlled extra work keeps output active, including idle; it is NOT a passive
probe. Headless presentation is synthetic output cadence, NOT physical scanout,
GPU execution time, or animation-only render time. No compositor hooks required.
Compare binaries with identical arguments on an otherwise idle GPU. Artifacts
retain raw feedback, event windows, config, renderer log, and per-window CPU.
"""
import argparse
import hashlib
import importlib.util
import json
import math
import os
from pathlib import Path
import shlex
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent
PROBE = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "layer.h"
#include "presentation.h"
static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct zwlr_layer_shell_v1 *shell;
static struct wp_presentation *presentation;
static struct wl_surface *probe;
static void commit_probe(void);
static void sync_output(void *d, struct wp_presentation_feedback *f, struct wl_output *o) {}
static void presented(void *d, struct wp_presentation_feedback *f, uint32_t hi,
 uint32_t lo, uint32_t ns, uint32_t refresh, uint32_t seqhi, uint32_t seqlo, uint32_t flags) {
 printf("present %llu %u %llu %u\n", (unsigned long long)((((uint64_t)hi << 32) | lo)*1000000000+ns),
  refresh, (unsigned long long)(((uint64_t)seqhi << 32) | seqlo), flags);
 wp_presentation_feedback_destroy(f);
 commit_probe();
}
static void discarded(void *d, struct wp_presentation_feedback *f) {
 puts("discard"); wp_presentation_feedback_destroy(f); commit_probe();
}
static const struct wp_presentation_feedback_listener feedback = {sync_output, presented, discarded};
static void commit_probe(void) {
 struct wp_presentation_feedback *f = wp_presentation_feedback(presentation, probe);
 wp_presentation_feedback_add_listener(f, &feedback, NULL);
 wl_surface_damage(probe, 0, 0, 1, 1);
 wl_surface_commit(probe);
}
static struct wl_buffer *buffer(int w, int h) {
 size_t size = (size_t)w*h*4;
 int fd = memfd_create("overview-bench", MFD_CLOEXEC); assert(fd >= 0);
 assert(ftruncate(fd, size) == 0);
 uint32_t *pixels = mmap(NULL, size, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0);
 assert(pixels != MAP_FAILED);
 for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x)
  pixels[y*w+x] = 0xff000000u | ((32+x*80/w)<<16) | ((40+y*100/h)<<8) | ((x/48+y/48)%2 ? 96 : 64);
 struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
 struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, w, h, w*4, WL_SHM_FORMAT_XRGB8888);
 wl_shm_pool_destroy(pool); close(fd); munmap(pixels, size); return b;
}
static void configured(void *data, struct zwlr_layer_surface_v1 *layer, uint32_t serial, uint32_t w, uint32_t h) {
 struct wl_surface *surface = data;
 zwlr_layer_surface_v1_ack_configure(layer, serial);
 if (wl_surface_get_user_data(surface)) return;
 wl_surface_set_user_data(surface, (void *)1);
 int width = surface == probe ? 1 : 2880, height = surface == probe ? 1 : 1800;
 assert(w == (uint32_t)width && h == (uint32_t)height);
 wl_surface_attach(surface, buffer(width, height), 0, 0);
 wl_surface_damage(surface, 0, 0, width, height);
 if (surface == probe) commit_probe(); else wl_surface_commit(surface);
}
static void closed(void *d, struct zwlr_layer_surface_v1 *l) { exit(2); }
static const struct zwlr_layer_surface_v1_listener layer_listener = {configured, closed};
static void clock_id(void *d, struct wp_presentation *p, uint32_t id) { printf("clock %u\n", id); }
static const struct wp_presentation_listener clock_listener = {clock_id};
static void global(void *d, struct wl_registry *r, uint32_t n, const char *i, uint32_t v) {
 if (!strcmp(i, "wl_compositor")) compositor = wl_registry_bind(r,n,&wl_compositor_interface,4);
 else if (!strcmp(i, "wl_shm")) shm = wl_registry_bind(r,n,&wl_shm_interface,1);
 else if (!strcmp(i, "zwlr_layer_shell_v1")) shell = wl_registry_bind(r,n,&zwlr_layer_shell_v1_interface,1);
 else if (!strcmp(i, "wp_presentation")) {
  presentation = wl_registry_bind(r,n,&wp_presentation_interface,1);
  wp_presentation_add_listener(presentation,&clock_listener,NULL);
 }
}
static void removed(void *d, struct wl_registry *r, uint32_t n) {}
static const struct wl_registry_listener registry_listener = {global, removed};
static void make_layer(struct wl_surface *s, uint32_t layer, int w, int h) {
 struct zwlr_layer_surface_v1 *l = zwlr_layer_shell_v1_get_layer_surface(shell,s,NULL,layer,"overview-bench");
 zwlr_layer_surface_v1_add_listener(l,&layer_listener,s);
 zwlr_layer_surface_v1_set_size(l,w,h);
 zwlr_layer_surface_v1_set_anchor(l,ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP|ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
 zwlr_layer_surface_v1_set_exclusive_zone(l,-1);
 struct wl_region *empty = wl_compositor_create_region(compositor);
 wl_surface_set_input_region(s,empty); wl_region_destroy(empty);
 wl_surface_commit(s);
}
int main(void) {
 setbuf(stdout,NULL);
 display = wl_display_connect(NULL); assert(display);
 struct wl_registry *r = wl_display_get_registry(display);
 wl_registry_add_listener(r,&registry_listener,NULL);
 assert(wl_display_roundtrip(display) >= 0 && compositor && shm && shell && presentation);
 struct wl_surface *wallpaper = wl_compositor_create_surface(compositor);
 probe = wl_compositor_create_surface(compositor);
 make_layer(wallpaper,ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,2880,1800);
 make_layer(probe,ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,1,1);
 while (wl_display_dispatch(display) >= 0) {}
 return 1;
}
'''


def summary(values):
    """Nearest-rank p95, median and maximum; no interpolation/tail trimming."""
    if not values:
        raise ValueError('no samples')
    values = sorted(values)
    return dict(count=len(values), median=statistics.median(values),
                p95=values[math.ceil(.95*len(values))-1], max=values[-1])


def parse_feedback(text):
    clocks, frames, discards = [], [], 0
    for line in text.splitlines():
        fields = line.split()
        if fields[:1] == ['clock']:
            clocks.append(int(fields[1]))
        elif fields[:1] == ['present']:
            if len(fields) != 5:
                raise ValueError('invalid presentation record: ' + line)
            frames.append(tuple(map(int, fields[1:])))
        elif fields == ['discard']:
            discards += 1
    if clocks != [time.CLOCK_MONOTONIC]:
        raise ValueError(f'presentation clock must be CLOCK_MONOTONIC, got {clocks}')
    if any(b[0] <= a[0] for a, b in zip(frames, frames[1:])):
        raise ValueError('non-increasing presentation timestamps')
    return frames, discards


def cpu_seconds(pid):
    # comm may contain spaces or ')'; fields after its final ')' start at field 3.
    fields = Path(f'/proc/{pid}/stat').read_text().rsplit(')', 1)[1].split()
    return (int(fields[11]) + int(fields[12])) / os.sysconf('SC_CLK_TCK')


def window_result(window, frames):
    start, end = window['start_ns'], window['end_ns']
    selected = [f for f in frames if start <= f[0] <= end]
    # Both endpoints must belong to this action window; never count inter-action gaps.
    intervals = [(b[0]-a[0])/1e6 for a, b in zip(selected, selected[1:])]
    if not intervals:
        raise ValueError('no output cadence samples in ' + window['scenario'])
    prefix_end = window.get('action_prefix_end_ns', end)
    prefix = [(b[0]-a[0])/1e6 for a, b in zip(selected, selected[1:]) if b[0] <= prefix_end]
    return dict(**window, cadence_ms=summary(intervals),
                action_prefix_cadence_ms=summary(prefix), action_prefix_intervals_ms=prefix,
                intervals_ms=intervals, presented=len(selected),
                refresh_ns=sorted(set(f[1] for f in selected)),
                presentation_flags=sorted(set(f[3] for f in selected)))


def self_test():
    assert summary([1, 2, 3, 4, 100]) == dict(count=5, median=3, p95=100, max=100)
    assert summary(list(range(1, 101)))['p95'] == 95
    text = f'clock {time.CLOCK_MONOTONIC}\npresent 100 8 1 0\npresent 200 8 2 0\ndiscard\n'
    frames, discarded = parse_feedback(text)
    assert discarded == 1 and len(frames) == 2
    w = dict(scenario='test', start_ns=100, end_ns=200)
    assert window_result(w, frames)['cadence_ms']['median'] == .0001
    for invalid in ['clock 999\n', text + 'present 199 8 3 0\n']:
        try:
            parse_feedback(invalid)
        except ValueError:
            pass
        else:
            raise AssertionError('accepted invalid feedback')
    try:
        window_result(dict(w, start_ns=150), frames)
    except ValueError:
        pass
    else:
        raise AssertionError('accepted missing feedback')
    assert cpu_seconds(os.getpid()) >= 0
    print('self-test: PASS')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--binary', type=Path)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--source', type=Path, default=ROOT / 'labwc')
    parser.add_argument('--render-node', type=Path, default=Path('/dev/dri/renderD128'))
    parser.add_argument('--repeats', type=int, default=10)
    parser.add_argument('--window', type=float, default=.65, help='seconds per action, including settle tail (>= .5)')
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return
    if not args.binary or not args.output or args.repeats < 1 or not math.isfinite(args.window) or args.window < .5:
        parser.error('--binary and --output required; --repeats >= 1; --window >= .5')
    args.binary = args.binary.resolve(strict=True)
    args.source = args.source.resolve(strict=True)
    args.render_node = args.render_node.resolve(strict=True)
    args.output = args.output.resolve()
    # Unique run path: never overwrite previous measurements.
    args.output.mkdir(parents=True, exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix='overview-', dir=args.output))
    build = out / 'build'; build.mkdir()
    spec = importlib.util.spec_from_file_location('smoke', ROOT / 'packaging/arch-labwc/smoke-overview.py')
    smoke = importlib.util.module_from_spec(spec); spec.loader.exec_module(smoke)
    smoke.build(build, args.source)
    protocols = Path(subprocess.check_output(['pkg-config', '--variable=pkgdatadir', 'wayland-protocols'], text=True).strip())
    for name, xml in [('layer', args.source / 'protocols/wlr-layer-shell-unstable-v1.xml'),
                      ('presentation', protocols / 'stable/presentation-time/presentation-time.xml')]:
        smoke.run(['wayland-scanner', 'client-header', xml, build / f'{name}.h'])
        smoke.run(['wayland-scanner', 'private-code', xml, build / f'{name}.c'])
    (build / 'probe.c').write_text(PROBE)
    flags = shlex.split(subprocess.check_output(['pkg-config', '--cflags', '--libs', 'wayland-client'], text=True))
    smoke.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-I', build,
               build / 'probe.c', build / 'layer.c', build / 'presentation.c', build / 'xdg-shell.c', '-o', build / 'probe', *flags])
    args.renderer = 'gles2'

    class Session(smoke.Session):
        def __init__(self):
            super().__init__(args, build, out / 'session', animations=True, radius=8)
            for key in ('LIBGL_ALWAYS_SOFTWARE', 'GALLIUM_DRIVER', 'WLR_RENDERER_ALLOW_SOFTWARE'):
                self.env.pop(key, None)
            # Six clients in ONE, empty TWO, deterministic positions.
            xml = self.xml
            for i in range(6):
                xml = xml.replace('</windowRules>', f'''<windowRule identifier="overview-bench{i}"><action name="MoveTo" x="{100+(i%3)*850}" y="{160+(i//3)*800}"/></windowRule></windowRules>''')
            (self.config / 'rc.xml').write_text(xml)

    windows = []
    with Session() as s:
        s.randr('--output', 'HEADLESS-1', '--custom-mode', '2880x1800@120')
        mode = s.randr()
        (out / 'output-mode.txt').write_text(mode)
        smoke.require('2880x1800' in mode and '120.000' in mode, 'requested output mode missing: ' + mode)
        probe = s.start([build / 'probe'], 'presentation')
        probe.wait(lambda line: line.startswith('present '))
        clients = [s.app(f'bench{i}') for i in range(6)]
        time.sleep(1)
        renderer_log = (s.out / 'compositor.log').read_text()
        smoke.require('GL renderer:' in renderer_log and not any(x in renderer_log.lower() for x in ('llvmpipe', 'softpipe', 'swrast')),
                      'hardware GLES2 renderer not confirmed; inspect compositor.log')
        def slide(right):
            # Click exposed neighbouring card, not arrow keys (those select clients).
            s.move(2860 if right else 20, 250, width=2880, height=1800)
            s.command('button 272 1'); s.command('button 272 0')

        # Validate actual workspace movement outside timing windows, then warm close.
        original_bounds = smoke.bounds(s.shot('warm-closed'), smoke.RED)
        s.key('F12'); time.sleep(args.window)
        opened = s.shot('warm-open')
        smoke.require(opened.size == (2880, 1800), 'output screenshot has wrong dimensions')
        crop = (400, 300, 2480, 1600)
        smoke.bounds(opened.crop(crop), smoke.RED)
        slide(True); time.sleep(args.window)
        smoke.require(smoke.bounds(s.shot('warm-right').crop(crop), smoke.RED, False) is None,
                      'right card click did not switch to empty workspace TWO')
        slide(False); time.sleep(args.window)
        smoke.bounds(s.shot('warm-left').crop(crop), smoke.RED)
        s.key('Escape'); time.sleep(args.window)

        def measure(scenario, action, repeat):
            cpu_start = cpu_seconds(s.compositor.process.pid)
            start = time.monotonic_ns()
            if action:
                action()
            # Fixed nominal 300ms animation prefix plus settle tail; no renderer hooks.
            prefix_end = start + 300_000_000 if action else start + round(args.window*1e9)
            time.sleep(max(0, (prefix_end-time.monotonic_ns())/1e9))
            prefix_cpu = cpu_seconds(s.compositor.process.pid)-cpu_start
            prefix_cpu_end = time.monotonic_ns()
            time.sleep(max(0, (start+round(args.window*1e9)-time.monotonic_ns())/1e9))
            end = time.monotonic_ns()
            cpu = cpu_seconds(s.compositor.process.pid)-cpu_start
            smoke.require(probe.process.poll() is None, 'presentation probe exited')
            windows.append(dict(scenario=scenario, repeat=repeat, start_ns=start, end_ns=end,
                                action_prefix_end_ns=prefix_end, action_prefix_cpu_seconds=prefix_cpu,
                                action_prefix_cpu_percent_one_core=100*prefix_cpu/((prefix_cpu_end-start)/1e9),
                                cpu_seconds=cpu, cpu_percent_one_core=100*cpu/((end-start)/1e9)))

        measure('idle', None, 0)
        for repeat in range(args.repeats):
            measure('open', lambda: s.key('F12'), repeat)
            measure('slide_right', lambda: slide(True), repeat)
            measure('slide_left', lambda: slide(False), repeat)
            measure('close', lambda: s.key('Escape'), repeat)
        for client in clients:
            smoke.require(s.stats(client)['closes'] == 0, 'benchmark client closed')
        smoke.require(smoke.bounds(s.shot('final-closed'), smoke.RED) == original_bounds,
                      'benchmark did not return clients to original desktop positions')
        # Wait for final feedback to be flushed before owned process cleanup.
        time.sleep(.1)
    frames, discarded = parse_feedback((out / 'session/presentation.log').read_text())
    measured = [window_result(w, frames) for w in windows]
    scenarios = {}
    for name in dict.fromkeys(w['scenario'] for w in measured):
        selected = [w for w in measured if w['scenario'] == name]
        scenarios[name] = dict(cadence_ms=summary([v for w in selected for v in w['intervals_ms']]),
                               action_prefix_cadence_ms=summary([v for w in selected for v in w['action_prefix_intervals_ms']]),
                               cpu_percent_one_core=summary([w['cpu_percent_one_core'] for w in selected]),
                               action_prefix_cpu_percent_one_core=summary([w['action_prefix_cpu_percent_one_core'] for w in selected]))
    result = dict(schema=1, binary=str(args.binary), binary_sha256=hashlib.sha256(args.binary.read_bytes()).hexdigest(),
                  command=sys.argv, backend='headless', renderer='gles2', render_node=str(args.render_node),
                  renderer_lines=[line for line in renderer_log.splitlines() if 'GL renderer:' in line or 'EGL driver name:' in line],
                  mode='2880x1800@120', radius=8, clients=6, wallpaper='2880x1800 procedural static SHM',
                  repeats=args.repeats, window_seconds=args.window, action_prefix_seconds=.3,
                  script_sha256=hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
                  kernel=os.uname().release, cpu_ticks_per_second=os.sysconf('SC_CLK_TCK'),
                  discarded_feedback=discarded,
                  scenarios=scenarios, windows=measured, gpu_duration_ms=None,
                  limitations=['Synthetic headless presentation cadence, not physical scanout or GPU duration.',
                               '1x1 overlay damage forces continuous output; controlled probe overhead included.',
                               'Whole action windows include settling tail; first 300ms separately reported as nominal animation prefix, not measured animation boundaries.',
                               'CPU from /proc compositor process only, tick-quantized; 100% = one core.',
                               'Shared GPU and host load affect results; no system configuration changed.'])
    target = out / 'results.json'
    target.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(scenarios, indent=2))
    print(target)


if __name__ == '__main__':
    main()
