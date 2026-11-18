"""Disposable headless Wayfire test: windows stay sharp at fractional scales.

Run after `meson compile -C build`: python tests/fractional_scale.py [build-dir]
Requires wayfire (with stipc), grim, Pillow, a C compiler, wayland-scanner and
wayland-client/wayland-protocols development files.

The test client draws a 1-pixel black/white checkerboard at its exact buffer
resolution (fractional-scale-v1 + viewporter). Drawn 1:1 on the pixel grid it
stays pure black and white; any resampling (blur) produces greys.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
from view_picker import IPC, ROOT, until  # noqa: E402

BUILD = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "build"
SCALE = 1.25
CLIENT = r"""
#define _GNU_SOURCE
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell.h"
#include "fractional-scale-v1.h"
#include "viewporter.h"

static struct wl_compositor *compositor;
static struct wl_subcompositor *subcomp;
static struct wl_surface *content;
static struct wl_subsurface *sub;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wp_viewporter *viewporter;
static struct wp_fractional_scale_manager_v1 *fsm;
static struct wl_surface *surface;
static struct wp_viewport *viewport;
static struct xdg_surface *xsurface;
static int width = 400, height = 300, pending_w, pending_h;
static double scale = 1.0;
static int configured;

/* Subscribe only when a test needs wl_keyboard focus events in its trace. */
static void keymap(void *d, struct wl_keyboard *k, uint32_t format, int fd, uint32_t size) { close(fd); }
static void enter(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s, struct wl_array *keys) {}
static void leave(void *d, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s) {}
static void key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t code, uint32_t state) {}
static void modifiers(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t depressed,
                      uint32_t latched, uint32_t locked, uint32_t group) {}
static const struct wl_keyboard_listener keyboard_listener = {keymap, enter, leave, key, modifiers};
static void capabilities(void *d, struct wl_seat *seat, uint32_t caps) {
    static struct wl_keyboard *keyboard;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard) {
        keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(keyboard, &keyboard_listener, NULL);
    }
}
static const struct wl_seat_listener seat_listener = {.capabilities = capabilities};

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v) {
    if (!strcmp(iface, "wl_compositor")) compositor = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, "wl_subcompositor")) subcomp = wl_registry_bind(r, name, &wl_subcompositor_interface, 1);
    else if (!strcmp(iface, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "xdg_wm_base")) wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
    else if (!strcmp(iface, "wp_viewporter")) viewporter = wl_registry_bind(r, name, &wp_viewporter_interface, 1);
    else if (!strcmp(iface, "wl_seat") && getenv("CHECKER_KEYBOARD")) {
        struct wl_seat *seat = wl_registry_bind(r, name, &wl_seat_interface, 1);
        wl_seat_add_listener(seat, &seat_listener, NULL);
    }
    else if (!strcmp(iface, "wp_fractional_scale_manager_v1"))
        fsm = wl_registry_bind(r, name, &wp_fractional_scale_manager_v1_interface, 1);
}
static void global_remove(void *d, struct wl_registry *r, uint32_t name) {}
static const struct wl_registry_listener registry_listener = {global, global_remove};

/* CHECKER_MARGIN: a transparent client-side shadow margin (logical px) around the
 * content, like Chrome's, with the window geometry set to the content. One value
 * for all sides, or "left,top,right,bottom". */
static int margin, ml, mt, mr, mb, exact, firefox;
/* CHECKER_LATE_MARGIN: like Firefox, no margin while maximized, and the margin only one frame
 * after being restored. CHECKER_MAXIMIZED: ask to be maximized at start. */
static int late_margin, maximized, full_ml, full_mt, full_mr, full_mb, maximize_after_map;
static struct xdg_toplevel *the_toplevel;
static void draw(void);

/* CHECKER_FIREFOX: like Firefox with GTK3 decorations. The main surface uses buffer scale 2
 * and draws an opaque green one-logical-pixel ring around the content; the content is a
 * checkerboard in a subsurface at (margin, margin) with fractional-scale buffers. */
static struct wl_buffer *shm_buffer(int bw, int bh, uint32_t **out) {
    int stride = bw * 4, fd = memfd_create("b", 0);
    ftruncate(fd, stride * bh);
    *out = mmap(NULL, stride * bh, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, stride * bh);
    struct wl_buffer *b = wl_shm_pool_create_buffer(pool, 0, bw, bh, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return b;
}

static void draw_firefox(void) {
    int m = ml, sw = width + 2 * m, sh = height + 2 * m, bw = sw * 2, bh = sh * 2;
    uint32_t *px;
    struct wl_buffer *mainbuf = shm_buffer(bw, bh, &px);
    for (int y = 0; y < bh; y++)
        for (int x = 0; x < bw; x++) {
            int lx = x / 2, ly = y / 2;
            int outer = lx >= m - 1 && ly >= m - 1 && lx < m + width + 1 && ly < m + height + 1;
            int inner = lx >= m && ly >= m && lx < m + width && ly < m + height;
            px[y * bw + x] = (outer && !inner) ? 0xff00ff00 : 0;
        }
    munmap(px, bw * bh * 4);
    int cbw = (int)lround(width * scale), cbh = (int)lround(height * scale);
    struct wl_buffer *cbuf = shm_buffer(cbw, cbh, &px);
    for (int y = 0; y < cbh; y++)
        for (int x = 0; x < cbw; x++)
            px[y * cbw + x] = ((x + y) & 1) ? 0xffffffff : 0xff000000;
    munmap(px, cbw * cbh * 4);
    wp_viewport_set_destination(viewport, width, height);
    wl_surface_attach(content, cbuf, 0, 0);
    wl_surface_damage_buffer(content, 0, 0, cbw, cbh);
    wl_surface_commit(content);
    wl_subsurface_set_position(sub, m, m);
    xdg_surface_set_window_geometry(xsurface, m, m, width, height);
    wl_surface_set_buffer_scale(surface, 2);
    wl_surface_attach(surface, mainbuf, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, bw, bh);
    wl_surface_commit(surface);
}

static void draw(void) {
    if (firefox) {
        draw_firefox();
        return;
    }
    int sw = width + ml + mr, sh = height + mt + mb;
    int bw = (int)lround(sw * scale), bh = (int)lround(sh * scale), stride = bw * 4;
    int m = (int)lround(ml * scale), mtop = (int)lround(mt * scale);
    int cw = (int)lround(width * scale), ch = (int)lround(height * scale);
    int fd = memfd_create("checker", 0);
    ftruncate(fd, stride * bh);
    uint32_t *px = mmap(NULL, stride * bh, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    /* CHECKER_EXACT: like Chrome, put the content edges at their exact fractional
     * positions and anti-alias them (edge pixels get partial coverage). */
    double ex0 = ml * scale, ey0 = mt * scale;
    double ex1 = ex0 + width * scale, ey1 = ey0 + height * scale;
    for (int y = 0; y < bh; y++)
        for (int x = 0; x < bw; x++) {
            if (exact) {
                double cx = fmax(0, fmin(x + 1, ex1) - fmax(x, ex0));
                double cy = fmax(0, fmin(y + 1, ey1) - fmax(y, ey0));
                double a = cx * cy;
                if (a >= 1) px[y * bw + x] = ((x + y) & 1) ? 0xffffffff : 0xff000000;
                else { uint32_t v = (uint32_t)lround(a * 255); px[y * bw + x] = v << 24 | v << 16 | v << 8 | v; }
            } else {
                px[y * bw + x] = (x < m || y < mtop || x >= m + cw || y >= mtop + ch) ? 0 :
                    ((x + y) & 1) ? 0xffffffff : 0xff000000;
            }
        }
    munmap(px, stride * bh);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, stride * bh);
    struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, bw, bh, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    if (margin || late_margin) {
        xdg_surface_set_window_geometry(xsurface, ml, mt, width, height);
        /* The transparent shadow is not client input. */
        struct wl_region *input = wl_compositor_create_region(compositor);
        wl_region_add(input, ml, mt, width, height);
        wl_surface_set_input_region(surface, input);
        wl_region_destroy(input);
    }
    wp_viewport_set_destination(viewport, sw, sh);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, bw, bh);
    wl_surface_commit(surface);
}

static void preferred_scale(void *d, struct wp_fractional_scale_v1 *f, uint32_t s) {
    scale = s / 120.0;
    if (configured) draw();
}
static const struct wp_fractional_scale_v1_listener scale_listener = {preferred_scale};

static void ping(void *d, struct xdg_wm_base *b, uint32_t serial) { xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener wm_listener = {ping};

static void toplevel_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *states) {
    pending_w = w; pending_h = h;
    maximized = 0;
    uint32_t *state;
    wl_array_for_each(state, states)
        if (*state == XDG_TOPLEVEL_STATE_MAXIMIZED) maximized = 1;
}

static void late_frame_done(void *d, struct wl_callback *cb, uint32_t t) {
    wl_callback_destroy(cb);
    if (maximized) return;
    ml = full_ml; mt = full_mt; mr = full_mr; mb = full_mb;
    margin = 1;
    draw();
}
static const struct wl_callback_listener late_frame_listener = {late_frame_done};
static void toplevel_close(void *d, struct xdg_toplevel *t) { exit(0); }
static const struct xdg_toplevel_listener toplevel_listener = {toplevel_configure, toplevel_close};

static int delay_ms;  /* CHECKER_DELAY_MS: a slow client, drawing late after each configure */

static void surface_configure(void *d, struct xdg_surface *s, uint32_t serial) {
    if (delay_ms) usleep(delay_ms * 1000);
    xdg_surface_ack_configure(s, serial);
    if (pending_w > 0) width = pending_w;
    if (pending_h > 0) height = pending_h;
    configured = 1;
    if (late_margin) {
        int had_margin = margin;
        ml = mt = mr = mb = 0;
        margin = 0;
        if (!maximized && !had_margin) {
            /* Restored: commit without the margin first, add it one frame later. */
            struct wl_callback *cb = wl_surface_frame(surface);
            wl_callback_add_listener(cb, &late_frame_listener, NULL);
        } else if (!maximized) {
            ml = full_ml; mt = full_mt; mr = full_mr; mb = full_mb;
            margin = 1;
        }
    }
    draw();
    if (maximize_after_map) {  /* maximize after the first windowed frame, like a user would */
        maximize_after_map = 0;
        xdg_toplevel_set_maximized(the_toplevel);
    }
}
static const struct xdg_surface_listener surface_listener = {surface_configure};

int main(void) {
    struct wl_display *display = wl_display_connect(NULL);
    if (!display) return 2;
    if (getenv("CHECKER_MARGIN")) {
        const char *m = getenv("CHECKER_MARGIN");
        if (sscanf(m, "%d,%d,%d,%d", &ml, &mt, &mr, &mb) != 4) ml = mt = mr = mb = atoi(m);
        margin = ml || mt || mr || mb;
    }
    exact = getenv("CHECKER_EXACT") != NULL;
    firefox = getenv("CHECKER_FIREFOX") != NULL;
    late_margin = getenv("CHECKER_LATE_MARGIN") != NULL;
    if (getenv("CHECKER_DELAY_MS")) delay_ms = atoi(getenv("CHECKER_DELAY_MS"));
    if (late_margin) {
        full_ml = ml; full_mt = mt; full_mr = mr; full_mb = mb;
        ml = mt = mr = mb = 0;
        margin = 0;
    }
    if (firefox && !margin) ml = mt = mr = mb = 20;
    struct wl_registry *registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, NULL);
    wl_display_roundtrip(display);
    if (!compositor || !subcomp || !shm || !wm || !viewporter || !fsm) return 3;
    xdg_wm_base_add_listener(wm, &wm_listener, NULL);
    surface = wl_compositor_create_surface(compositor);
    struct wl_surface *scaled = surface;
    if (firefox) {
        content = wl_compositor_create_surface(compositor);
        sub = wl_subcompositor_get_subsurface(subcomp, content, surface);
        wl_subsurface_set_desync(sub);
        scaled = content;
    }
    viewport = wp_viewporter_get_viewport(viewporter, scaled);
    struct wp_fractional_scale_v1 *fs = wp_fractional_scale_manager_v1_get_fractional_scale(fsm, scaled);
    wp_fractional_scale_v1_add_listener(fs, &scale_listener, NULL);
    xsurface = xdg_wm_base_get_xdg_surface(wm, surface);
    xdg_surface_add_listener(xsurface, &surface_listener, NULL);
    struct xdg_toplevel *toplevel = xdg_surface_get_toplevel(xsurface);
    xdg_toplevel_add_listener(toplevel, &toplevel_listener, NULL);
    xdg_toplevel_set_app_id(toplevel, "crisp");
    maximize_after_map = getenv("CHECKER_MAXIMIZED") != NULL;
    the_toplevel = toplevel;
    wl_surface_commit(surface);
    while (wl_display_dispatch(display) >= 0) {}
    return 0;
}
"""

PROTOCOLS = {
    "xdg-shell": "stable/xdg-shell/xdg-shell.xml",
    "fractional-scale-v1": "staging/fractional-scale/fractional-scale-v1.xml",
    "viewporter": "stable/viewporter/viewporter.xml",
}


def build_client(tmp):
    datadir = subprocess.run(["pkg-config", "--variable=pkgdatadir", "wayland-protocols"],
                             capture_output=True, text=True, check=True).stdout.strip()
    sources = [tmp / "checker.c"]
    (tmp / "checker.c").write_text(CLIENT)
    for name, rel in PROTOCOLS.items():
        xml = f"{datadir}/{rel}"
        subprocess.run(["wayland-scanner", "client-header", xml, str(tmp / f"{name}.h")], check=True)
        subprocess.run(["wayland-scanner", "private-code", xml, str(tmp / f"{name}.c")], check=True)
        sources.append(tmp / f"{name}.c")
    subprocess.run(["cc", "-O1", "-I", str(tmp), *map(str, sources), "-o", str(tmp / "checker"),
                    "-lwayland-client", "-lm"], check=True)
    return tmp / "checker"


def grey_pixels(png, view):
    """Pixels inside the window that are neither black nor white (resampled)."""
    img = Image.open(png).convert("L")
    g = view["geometry"]
    x0, y0 = int(g["x"] * SCALE) + 2, int(g["y"] * SCALE) + 2
    x1, y1 = int((g["x"] + g["width"]) * SCALE) - 2, int((g["y"] + g["height"]) * SCALE) - 2
    crop = img.crop((x0, y0, x1, y1))
    hist = crop.histogram()
    return sum(hist[1:255])


def session(native, scenario, extra_config="", plugins="ipc ipc-rules stipc snapping", client_env=None):
    with tempfile.TemporaryDirectory(prefix="wfde-fractional-") as directory:
        tmp = Path(directory)
        runtime = tmp / "runtime"
        runtime.mkdir(mode=0o700)
        config = tmp / "wayfire.ini"
        config.write_text(
            f"[core]\nplugins = {plugins}\nxwayland = false\n"
            f"background_color = {'\\#FF0000FF' if 'windeco' in plugins else '\\#000000FF'}\n"
            "preferred_decoration_mode = client\n"
            f"[workarounds]\nuse_native_buffer_size = {'true' if native else 'false'}\n"
            f"[output:HEADLESS-1]\nmode = 1600x1000@60000\nscale = {SCALE}\n" + extra_config)
        env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime),
               "WAYFIRE_PLUGIN_PATH": str(BUILD / "plugin"),
               "WAYFIRE_PLUGIN_XML_PATH": str(ROOT / "plugin/metadata"),
               "WLR_BACKENDS": "headless", "WLR_HEADLESS_OUTPUTS": "1",
               "WLR_RENDERER": "pixman", "WLR_LIBINPUT_NO_DEVICES": "1"}
        for key in ("WAYLAND_DISPLAY", "WAYFIRE_SOCKET", "DISPLAY"):
            env.pop(key, None)
        log_path = tmp / "wayfire.log"
        with log_path.open("w") as log:
            compositor = subprocess.Popen(["wayfire", "-c", str(config)], env=env, stdout=log, stderr=log)
            client = None
            try:
                ipc = IPC(until(lambda: next(iter(runtime.glob("wayfire-*.socket")), None)))
                env["WAYLAND_DISPLAY"] = next(p.name for p in runtime.glob("wayland-*") if p.suffix != ".lock")
                client = subprocess.Popen([str(build_client(tmp))], env={**env, **(client_env or {})},
                                          stdout=log, stderr=log)
                view = until(lambda: next((v for v in ipc.call("window-rules/list-views")
                                           if v.get("app-id") == "crisp" and v.get("mapped")), None))

                def shot(name):
                    path = tmp / name
                    subprocess.run(["grim", str(path)], env=env, check=True)
                    return path

                def place(x, y, w, h):
                    ipc.call("window-rules/configure-view",
                             {"id": view["id"], "geometry": {"x": x, "y": y, "width": w, "height": h}})
                    time.sleep(.4)
                    return next(v for v in ipc.call("window-rules/list-views") if v["id"] == view["id"])

                return scenario(ipc, place, shot)
            except Exception:
                print(log_path.read_text()[-3000:])
                raise
            finally:
                if client:
                    client.kill()
                compositor.terminate()
                compositor.wait(timeout=5)


# Sizes/positions whose projection at 125% is not a whole number of pixels.
PLACEMENTS = [(13, 17, 401, 301), (50, 40, 403, 299), (101, 77, 398, 302), (101, 77, 402, 300)]


def still(ipc, place, shot):
    bad = []
    for i, p in enumerate(PLACEMENTS):
        v = place(*p)
        grey = grey_pixels(shot(f"still{i}.png"), v)
        if grey:
            bad.append((p, grey))
    return bad


def dragged(ipc, place, shot):
    bad = []
    for i, p in enumerate(PLACEMENTS):
        v = place(*p)
        g = v["geometry"]
        cx, cy = g["x"] + g["width"] // 2, g["y"] + g["height"] // 2
        ipc.call("stipc/move_cursor", dict(x=cx, y=cy))
        ipc.call("stipc/feed_key", {"key": "KEY_LEFTMETA", "state": True})
        ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="press"))
        for step in range(1, 8):  # past the drag threshold, odd logical offsets
            ipc.call("stipc/move_cursor", dict(x=cx + 3 * step, y=cy + step))
            time.sleep(.05)
        time.sleep(.4)
        moved = dict(v, geometry=dict(g, x=g["x"] + 21, y=g["y"] + 7))
        grey = grey_pixels(shot(f"drag{i}.png"), moved)
        ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="release"))
        ipc.call("stipc/feed_key", {"key": "KEY_LEFTMETA", "state": False})
        if grey:
            bad.append((p, grey))
        time.sleep(.3)
    return bad


def window_origin(png):
    """Top-left framebuffer pixel of the checkerboard window on a black background."""
    img = Image.open(png).convert("L")
    w, h = img.size
    px = img.load()
    cols = [x for x in range(w) if any(px[x, y] > 128 for y in range(0, h, 7))]
    rows = [y for y in range(h) if any(px[x, y] > 128 for x in range(0, w, 7))]
    return (cols[0], rows[0]) if cols and rows else None


def drop_shift(ipc, place, shot):
    """Pixel offset between a dragged window and where it lands when released."""
    moved = []
    for i, p in enumerate(PLACEMENTS):
        v = place(*p)
        g = v["geometry"]
        cx, cy = g["x"] + g["width"] // 2, g["y"] + g["height"] // 2
        ipc.call("stipc/move_cursor", dict(x=cx, y=cy))
        ipc.call("stipc/feed_key", {"key": "KEY_LEFTMETA", "state": True})
        ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="press"))
        for step in range(1, 8):
            ipc.call("stipc/move_cursor", dict(x=cx + 3 * step + i, y=cy + step + i))
            time.sleep(.05)
        time.sleep(.4)
        during = window_origin(shot(f"hold{i}.png"))
        ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="release"))
        ipc.call("stipc/feed_key", {"key": "KEY_LEFTMETA", "state": False})
        time.sleep(.5)
        after = window_origin(shot(f"drop{i}.png"))
        if during != after:
            moved.append((p, during, after))
    return moved


def content_top(png, x):
    """First framebuffer row of the checkerboard in column x (or x+1)."""
    img = Image.open(png).convert("L")
    px = img.load()
    for y in range(img.height):
        if px[x, y] > 128 or px[x + 1, y] > 128:
            return y
    return None


def restore_drag(ipc, place, shot):
    """Pull a maximized window off by its title area; its frame must stay under the pointer."""
    v = until(lambda: next((v for v in ipc.call("window-rules/list-views")
                            if v.get("app-id") == "crisp" and v["geometry"]["width"] > 1000), None))
    time.sleep(.5)
    g = v["geometry"]
    px, py = g["x"] + 300, g["y"] + 12           # pointer: 12 logical px below the frame top
    ipc.call("stipc/move_cursor", dict(x=px, y=py))
    ipc.call("stipc/feed_key", {"key": "KEY_LEFTMETA", "state": True})
    ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="press"))
    off = []
    for step in range(1, 25):
        ipc.call("stipc/move_cursor", dict(x=px + 2 * step, y=py + 6 * step))
        time.sleep(.04)
    time.sleep(.6)
    tx, ty = px + 48, py + 144
    top = content_top(shot("restore-hold.png"), int(tx * SCALE))
    expected = (ty - 12) * SCALE
    if top is None or abs(top - expected) > 2:
        off.append(("dragging", top, expected))
    ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="release"))
    ipc.call("stipc/feed_key", {"key": "KEY_LEFTMETA", "state": False})
    time.sleep(.6)
    top = content_top(shot("restore-drop.png"), int(tx * SCALE))
    if top is None or abs(top - expected) > 2:
        off.append(("dropped", top, expected))
    return off


RED = (255, 0, 0)
OUTLINE = (0, 255, 0)
OUTLINE_CONFIG = ('[windeco]\noutline_views = app_id is "crisp"\nshadows = false\nstyle = win11\n'
                  'active_border_color = \\#00FF00FF\ninactive_border_color = \\#00FF00FF\n')


# Chrome's shadow insets with consecutive widths: every fractional phase at 125%.
CHROME_PLACEMENTS = [(101, 77, w, 560) for w in range(800, 804)] + [(102, 78, w, 561) for w in range(800, 804)]


def outline_gaps(ipc, place, shot, placements=PLACEMENTS):
    """Background pixels between windeco's outline and a CSD client's content."""
    gaps = []
    for i, p in enumerate(placements):
        v = place(*p)
        img = Image.open(shot(f"outline{i}.png")).convert("RGB")
        g = v["geometry"]
        cx, cy = int((g["x"] + g["width"] / 2) * SCALE), int((g["y"] + g["height"] / 2) * SCALE)
        lines = {
            "top": [img.getpixel((cx, y)) for y in range(cy, -1, -1)],
            "bottom": [img.getpixel((cx, y)) for y in range(cy, img.height)],
            "left": [img.getpixel((x, cy)) for x in range(cx, -1, -1)],
            "right": [img.getpixel((x, cy)) for x in range(cx, img.width)],
        }
        for side, line in lines.items():
            # From the centre outwards: checkerboard, then the outline, then background.
            k = 0
            while k < len(line) and line[k] in ((0, 0, 0), (255, 255, 255)):
                k += 1
            # The opaque test outline must come right after the checkerboard: anything else is
            # background (a gap) or a partially covered client edge pixel left visible.
            if k < len(line) and line[k] != OUTLINE:
                gaps.append((p, side, line[k]))
    return gaps


RING_PLACEMENTS = [(x, y, w, 300) for (x, y) in ((100, 80), (101, 81), (102, 82), (103, 83))
                   for w in (400, 401, 402, 403)]


def ring_gaps(ipc, place, shot):
    """Background between a Firefox-like subsurface and the ring drawn by its main surface."""
    bad = []
    for i, p in enumerate(RING_PLACEMENTS):
        v = place(*p)
        img = Image.open(shot(f"ring{i}.png")).convert("RGB")
        g = v["geometry"]
        cx, cy = int((g["x"] + g["width"] / 2) * SCALE), int((g["y"] + g["height"] / 2) * SCALE)
        lines = {"top": [img.getpixel((cx, y)) for y in range(cy, -1, -1)],
                 "bottom": [img.getpixel((cx, y)) for y in range(cy, img.height)],
                 "left": [img.getpixel((x, cy)) for x in range(cx, -1, -1)],
                 "right": [img.getpixel((x, cy)) for x in range(cx, img.width)]}
        for side, line in lines.items():
            k = 0  # skip the checkerboard (black, white and greys)
            while k < len(line) and max(line[k]) - min(line[k]) < 8:
                k += 1
            if k < len(line) and line[k][0] > line[k][1] + 40:  # red background, not the green ring
                bad.append((p[:3], side))
    return bad


def main():
    baseline = session(False, still)
    assert baseline, "test should detect blur with logical surface sizes (Wayfire default)"
    print(f"Wayfire default (logical sizes): blurred at {len(baseline)}/{len(PLACEMENTS)} placements")
    bad = session(True, still)
    assert not bad, f"still windows blurred: {bad}"
    print("native buffer sizes: still windows are sharp at every placement")
    bad = session(True, dragged)
    assert not bad, f"dragged windows blurred: {bad}"
    print("dragged windows are sharp")
    global SCALE
    for scale in (1.25, 1.5):
        SCALE = scale
        moved = session(True, drop_shift)
        assert not moved, f"windows moved when released at {scale}: {moved}"
        print(f"released windows stay exactly where they were dragged at {scale:g}x")
    SCALE = 1.25
    for plugins in ("ipc ipc-rules stipc snapping grid", "ipc ipc-rules stipc snapping grid kinetic"):
        off = session(True, restore_drag, plugins=plugins,
                      client_env={"CHECKER_MARGIN": "20,30,20,40", "CHECKER_LATE_MARGIN": "1",
                                  "CHECKER_MAXIMIZED": "1"})
        assert not off, f"window slid away from the pointer after being pulled off maximized ({plugins}): {off}"
        animated = " with the restore animation" if "kinetic" in plugins else ""
        print(f"a window pulled off maximized stays under the pointer when it adds shadows late "
              f"(like Firefox){animated}")
    for margins, exact, placements in (("13", False, PLACEMENTS), ("13", True, PLACEMENTS),
                                       ("16,10,16,32", True, CHROME_PLACEMENTS)):
        env = {"CHECKER_MARGIN": margins, **({"CHECKER_EXACT": "1"} if exact else {})}
        gaps = session(True, lambda *a: outline_gaps(*a, placements=placements),
                       plugins="ipc ipc-rules stipc windeco", extra_config=OUTLINE_CONFIG, client_env=env)
        kind = f"margins {margins}, " + ("anti-aliased exact edges (like Chrome)" if exact else "pixel-snapped edges")
        assert not gaps, f"gaps between outline and window with {kind}: {gaps}"
        print(f"outline touches a client-side decorated window on every side: {kind}")
    gaps = session(True, ring_gaps, plugins="ipc ipc-rules stipc windeco", client_env={"CHECKER_FIREFOX": "1"})
    assert not gaps, (f"gaps between a Firefox-like subsurface and its frame: {gaps}. "
                      "Wayfire needs packaging/patches/wayfire (subsurfaces follow their root's sizing).")
    print("Firefox-like window (integer-scale frame, fractional content subsurface) has no gaps")


if __name__ == "__main__":
    main()
