"""Disposable headless Wayfire test. Never connects to an existing session.

Run after `meson compile -C build`: python tests/native_task_preview.py
Requires wayfire, foot, grim, Pillow, wayland-scanner, C compiler and wayland-client development files.
"""
import json
import os
from pathlib import Path
import select
import socket
import struct
import subprocess
import tempfile
import time

from render_backend import BUILD, WAYFIRE, RENDERER, check_renderer

ROOT = Path(__file__).resolve().parents[1]


def until(check):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        value = check()
        if value:
            return value
        time.sleep(.03)
    raise AssertionError("nested compositor did not reach expected state")


class IPC:
    def __init__(self, path):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.settimeout(2)
        self.sock.connect(str(path))

    def call(self, method, data=None):
        body = json.dumps(dict(method=method, data=data or {})).encode()
        self.sock.sendall(struct.pack("<I", len(body)) + body)
        def exact(n):
            buf = b""
            while len(buf) < n:
                chunk = self.sock.recv(n - len(buf))
                if not chunk:
                    raise RuntimeError("nested compositor disconnected")
                buf += chunk
            return buf
        n, = struct.unpack("<I", exact(4))
        assert n < 1024 * 1024
        return json.loads(exact(n))

    def close(self):
        self.sock.close()


LOCK_CLIENT = r'''
#include <stdio.h>
#include <string.h>
#include <wayland-client.h>
#include "lock.h"
static struct ext_session_lock_manager_v1 *manager;
static int is_locked;
static void global(void *data, struct wl_registry *r, uint32_t name, const char *interface, uint32_t version) {
    if (!strcmp(interface, "ext_session_lock_manager_v1"))
        manager = wl_registry_bind(r, name, &ext_session_lock_manager_v1_interface, 1);
}
static void removed(void *data, struct wl_registry *r, uint32_t name) {}
static void locked(void *data, struct ext_session_lock_v1 *lock) { is_locked = 1; puts("locked"); fflush(stdout); }
static void finished(void *data, struct ext_session_lock_v1 *lock) { puts("finished"); fflush(stdout); }
int main(void) {
    struct wl_display *display = wl_display_connect(NULL);
    if (!display) return 2;
    struct wl_registry *registry = wl_display_get_registry(display);
    const struct wl_registry_listener rl = {global, removed};
    wl_registry_add_listener(registry, &rl, NULL);
    wl_display_roundtrip(display);
    if (!manager) return 3;
    struct ext_session_lock_v1 *lock = ext_session_lock_manager_v1_lock(manager);
    const struct ext_session_lock_v1_listener ll = {locked, finished};
    ext_session_lock_v1_add_listener(lock, &ll, NULL);
    while (!is_locked && wl_display_dispatch(display) >= 0) {}
    if (getchar() == 'u') {
        ext_session_lock_v1_unlock_and_destroy(lock);
        wl_display_roundtrip(display);
    }
    return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory(prefix="wfde-native-preview-") as directory:
        tmp = Path(directory)
        runtime = tmp / "runtime"
        runtime.mkdir(mode=0o700)
        config = tmp / "wayfire.ini"
        config.write_text("[core]\nplugins = ipc ipc-rules stipc session-lock wfde place\nxwayland = false\n")
        env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime),
               "WAYFIRE_PLUGIN_PATH": str(BUILD / "plugin"),
               "WAYFIRE_PLUGIN_XML_PATH": str(ROOT / "plugin/metadata"),
               "WLR_BACKENDS": "headless", "WLR_HEADLESS_OUTPUTS": "1",
               "WLR_RENDERER": RENDERER, "WLR_RENDERER_ALLOW_SOFTWARE": "1"}
        for key in ("WAYLAND_DISPLAY", "WAYFIRE_SOCKET", "DISPLAY"):
            env.pop(key, None)
        children = []
        with (tmp / "wayfire.log").open("w") as log:
            compositor = subprocess.Popen([WAYFIRE, "-c", str(config)], env=env, stdout=log, stderr=log)
            try:
                path = until(lambda: next(iter(runtime.glob("wayfire-*.socket")), None))
                ipc = IPC(path)
                check_renderer(compositor, tmp / "wayfire.log")
                owner = IPC(path)
                other = IPC(path)
                env["WAYLAND_DISPLAY"] = next(p.name for p in runtime.glob("wayland-*") if p.suffix != ".lock")
                test_titles = ["HH", "HH " * 100 + "END", "HH medium title", "HH 漢字 العربية",
                               "Preview test 4", "Preview test 5"]
                for i in range(6):
                    children.append(subprocess.Popen(["foot", "--config=/dev/null", "--override=colors-dark.background=0077aa", f"--title={test_titles[i]}",
                        "sh", "-c", ("printf 'Synthetic preview test\\n\\033[?1000h\\033[?1006h'; "
                                     "stty raw -echo; cat > \"$1\"" if i == 5
                                     else "printf 'Synthetic preview test\\n'; read line"),
                        "wfde-input", str(tmp / "pointer-input")], env=env,
                        stdout=log, stderr=log))
                views = until(lambda: (v if len(v) == 6 and all(w["mapped"] for w in v) else None)
                              if (v := ipc.call("window-rules/list-views")) else None)
                ids = [v["id"] for v in views]
                output = ipc.call("window-rules/list-outputs")[0]
                generation = 0
                def request(action="show", connection=None, **changes):
                    nonlocal generation
                    generation += 1
                    data = dict(action=action, generation=generation, output=output["name"], ids=ids,
                                anchor=dict(x=400, y=680, width=40, height=40))
                    data.update(changes)
                    return (connection or owner).call("wfde/task-preview", data)
                def ok(reply):
                    assert reply.get("result") == "ok", reply
                def bad(reply):
                    assert "error" in reply, reply
                def focus(view):
                    ok(ipc.call("wfde/activate", {"id": view}))
                def focused():
                    return (ipc.call("window-rules/get-focused-view").get("info") or {}).get("id")
                def click(x=100, y=550):
                    ipc.call("stipc/move_cursor", dict(x=x, y=y))
                    ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="press"))
                    ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="release"))
                bad(request(dark="dark"))
                bad(request(animations=1))
                for font in (12, "", "x" * 513):
                    reply = request(font=font)
                    assert "error" in reply, (font, reply)
                bad(request(ids=[]))
                bad(request(ids=ids * 12))
                bad(request(ids=[ids[0], ids[0]]))
                bad(request(ids=[ids[0], 2147483647]))
                bad(request(output="not-an-output"))
                bad(request(anchor=dict(x=-1, y=680, width=40, height=40)))
                bad(request(anchor=dict(x=0, y=680, width=2147483647, height=40)))
                bad(request(tasks="not-an-array"))
                bad(request(tasks=[dict(output=output["name"], x=-1, y=680, width=40, height=40)]))
                bad(request(tasks=[dict(output="missing", x=600, y=680, width=40, height=40)]))
                focus(ids[-1])
                ok(request())
                time.sleep(.15)
                # Capture only this disposable synthetic compositor, never the parent session.
                subprocess.run(["grim", str(tmp / "synthetic.png")], env=env, check=True, stderr=log, timeout=5)
                from PIL import Image
                pixel = Image.open(tmp / "synthetic.png").convert("RGB").getpixel((118, 590))
                assert all(abs(a - b) < 12 for a, b in zip(pixel, (0, 119, 170))), pixel
                print("PASS bounded native thumbnail rendering (synthetic pixels only)")
                # Configured size must survive title rendering and retargeting.
                heights = []
                for font in ("Monospace 8", "Monospace 16"):
                    ok(request(font=font, animations=False))
                    time.sleep(.15)
                    subprocess.run(["grim", str(tmp / "font.png")], env=env, check=True, stderr=log, timeout=5)
                    image = Image.open(tmp / "font.png").convert("RGB")
                    regions = (image.crop((46, 500, 190, 524)),)
                    heights.append([region.convert("L").point(lambda p: 255 if p > 200 else 0).getbbox()
                                    for region in regions])
                for small, large in zip(*heights):
                    assert small and large and large[3] - large[1] > small[3] - small[1], heights
                print("PASS configured font size in native titles")
                # Same glyphs must retain size when a title is short, long/ellipsized or mixed-script.
                title_ids = [next(v["id"] for v in views if v["title"] == title) for title in test_titles]
                for font, prefix_width in (("Monospace 10", 16), ("Monospace 16", 26)):
                    ok(request(ids=title_ids, font=font, animations=False))
                    time.sleep(.15)
                    subprocess.run(["grim", str(tmp / "length.png")], env=env, check=True, stderr=log, timeout=5)
                    image = Image.open(tmp / "length.png").convert("L")
                    # At 16pt, mixed-script fallback shifts below the existing 24px clip.
                    bounds = [image.crop((46 + 220 * i, 500, 46 + 220 * i + prefix_width, 524))
                              .point(lambda p: 255 if p > 200 else 0).getbbox()
                              for i in range(4 if font == "Monospace 10" else 3)]
                    assert all(bounds), (font, bounds)
                    # Fallback fonts may move the baseline, but must not resize the Latin prefix.
                    sizes = [(b[2] - b[0], b[3] - b[1]) for b in bounds]
                    assert all(size == sizes[0] for size in sizes), (font, bounds)
                ok(request(font="Monospace 10", animations=False))
                print("PASS text-length-independent title size")
                bad(owner.call("wfde/task-preview", dict(action="hide", generation=generation)))
                ok(request("hide", connection=other))  # cannot hide another client's popup
                click()
                until(lambda: focused() == ids[0])
                print("PASS validation, stale request, client ownership, card click-to-focus")
                focus(ids[-1])
                ok(request(ids=[ids[0]]))
                click(420, 550)  # singleton is centered above its anchor
                until(lambda: focused() == ids[0])
                print("PASS single-window hover preview activation")
                focus(ids[-1])
                tasks = [dict(output=output["name"], x=x, y=680, width=40, height=40)
                         for x in (400, 600)]
                ok(request(tasks=tasks, animations=False))
                click(620, 700)  # a different live running taskbutton, not the popup's anchor
                reply = request("retarget", tasks=tasks, animations=False)
                assert reply.get("reused"), "different running anchor dismissed preview"
                click(420, 700)
                assert request("retarget", tasks=tasks).get("reused"), "owning anchor dismissed preview"
                click(900, 400)  # not an announced running button: still a real outside click
                time.sleep(.25)
                assert request("retarget", tasks=tasks).get("visible") is False, "real outside click preserved preview"
                # Closed-state input must not create a native popup either.
                click(620, 700)
                assert request("retarget", tasks=tasks).get("visible") is False
                print("PASS any running anchor preserves preview; real outside dismisses; closed input stays closed")
                # Announce a rectangle over a real terminal client to prove events pass through.
                recorded = tmp / "pointer-input"
                target = next(v for v in ipc.call("window-rules/list-views")
                              if v.get("title") == "Preview test 5")
                focus(target["id"])
                geom = target["geometry"]
                x, y = int(geom["x"]) + 40, max(100, int(geom["y"]) + 40)
                task = dict(output=output["name"], x=x - 10, y=y - 10, width=20, height=20)
                ok(request(tasks=[task], animations=False))
                before = recorded.stat().st_size
                click(x, y)
                until(lambda: recorded.stat().st_size > before)
                assert request("retarget", tasks=[task]).get("reused"), "input recipient click dismissed preview"
                ok(request("hide"))
                print("PASS announced task anchor passes pointer input to underlying Wayland client")
                focus(ids[-1])
                ok(request("toggle"))
                click(420, 700)  # owning anchor press must not pre-dismiss before release/IPC
                ok(request("toggle"))
                click()
                assert focused() == ids[-1], "second grouped click reopened preview"
                ok(request("toggle"))
                click()
                until(lambda: focused() == ids[0])
                focus(ids[-1])
                ok(request())  # hover-shown group must hide on click, too
                click(420, 700)
                ok(request("toggle"))
                click()
                assert focused() == ids[-1], "hover-shown toggle did not hide"
                ipc.call("stipc/move_cursor", dict(x=420, y=700))
                ok(request())
                ok(request("leave"))
                ok(request("toggle"))
                time.sleep(.3)
                click()
                assert focused() == ids[-1], "pending leave resurrected a toggled-off popup"
                for dismiss in ("outside", "escape", "leave"):
                    ok(request(animations=True))
                    if dismiss == "outside":
                        click(900, 400)
                    elif dismiss == "escape":
                        ipc.call("stipc/feed_key", {"key": "KEY_ESC", "state": True})
                        ipc.call("stipc/feed_key", {"key": "KEY_ESC", "state": False})
                    else:
                        ipc.call("stipc/move_cursor", dict(x=420, y=700))
                        ok(request("leave"))
                        time.sleep(.45)  # 400ms leave grace
                    focus(ids[-1])
                    # Includes visual-only closing tail: it is not a live popup.
                    ok(request("toggle", animations=False))
                    click()
                    until(lambda: focused() == ids[0])
                    focus(ids[-1])
                ok(request("toggle", animations=True))
                click(420, 700)
                assert focused() == ids[-1], "opening popup intercepted owning taskbar icon"
                ok(request("toggle", animations=True))
                time.sleep(.3)
                click()
                assert focused() == ids[-1], "toggle during opening reopened popup"
                print("PASS immediate grouped toggle, anchor click, hover toggle and stale native dismissal")
                # Six 220px cards do not fit the 1280px output: they scroll instead of paging.
                ok(request(animations=False))
                first = request("scroll", delta=0)
                assert first.get("visible") and first["scroll"] == 0 and first["max-scroll"] > 0, first
                bad(request("scroll", connection=other))  # (an owner's invalid request closes its preview)
                assert "scroll" not in request("scroll", delta=10, connection=other), "foreign client scrolled"
                end = request("scroll", delta=100000)
                assert end["scroll"] == end["max-scroll"], end
                assert request("scroll", delta=-30)["scroll"] == end["max-scroll"] - 30
                request("scroll", delta=100000)
                click(1150, 550)  # the last card, scrolled into view
                until(lambda: focused() == ids[5])
                focus(ids[-1])
                ok(request(animations=False))
                assert request("scroll", delta=0)["scroll"] == 0, "a new preview starts unscrolled"
                print("PASS horizontal scrolling instead of pages, scrolled card activation")
                # A minimized view must stay minimized until its card is clicked.
                ok(ipc.call("wfde/minimize", dict(id=ids[0])))
                ok(request(animations=False))
                time.sleep(.15)
                assert next(v for v in ipc.call("window-rules/list-views") if v["id"] == ids[0])["minimized"]
                # Its last contents are shown, at reduced opacity: between card and window colour.
                subprocess.run(["grim", str(tmp / "minimized.png")], env=env, check=True, stderr=log, timeout=5)
                shown = Image.open(tmp / "minimized.png").convert("RGB")
                dimmed, normal = shown.getpixel((118, 590)), shown.getpixel((338, 590))
                assert all(abs(a - b) < 12 for a, b in zip(normal, (0, 119, 170))), normal
                assert 20 < dimmed[2] < 150 and dimmed[1] < 110, ("minimized thumbnail not dimmed", dimmed)
                click()
                until(lambda: focused() == ids[0])
                print("PASS minimized window shows its dimmed contents and restores on click")
                focus(ids[-1])
                ok(request())
                ok(request("leave"))
                ipc.call("stipc/move_cursor", dict(x=100, y=550))
                time.sleep(.3)
                click()
                until(lambda: focused() == ids[0])
                print("PASS 400ms pointer bridge")
                focus(ids[-1])
                ipc.call("stipc/move_cursor", dict(x=420, y=700))
                ok(request())
                ok(request("leave"))
                time.sleep(.55)
                click()
                assert focused() == ids[-1], "preview survived leave grace"
                print("PASS delayed leave teardown")
                ok(request())
                owner.close()
                # A new connection can activate after disconnect teardown.
                owner = IPC(path)
                focus(ids[-1])
                ok(request(connection=owner))
                print("PASS disconnect and replacement")
                ok(ipc.call("wayfire/create-headless-output", {"width": 800, "height": 600}))
                outputs = until(lambda: (o if len(o) == 2 else None)
                                if (o := ipc.call("window-rules/list-outputs")) else None)
                second = next(o for o in outputs if o["name"] != output["name"])
                ok(request(connection=owner, output=second["name"],
                           anchor=dict(x=100, y=int(second["geometry"]["height"]) - 40, width=40, height=40)))
                cross_tasks = [dict(output=output["name"], x=600, y=680, width=40, height=40)]
                cross_anchor = dict(x=100, y=int(second["geometry"]["height"]) - 40, width=40, height=40)
                ok(request(output=second["name"], anchor=cross_anchor, tasks=cross_tasks, animations=False))
                click(620, 700)
                assert request("retarget", output=second["name"], anchor=cross_anchor,
                               tasks=cross_tasks).get("reused"), "running anchor on another output dismissed preview"
                ok(ipc.call("wayfire/destroy-headless-output", {"output": second["name"]}))
                ok(request(connection=owner))
                print("PASS cross-output hosting and output-removal cleanup")
                ok(ipc.call("window-rules/close-view", {"id": ids[1]}))
                until(lambda: len(ipc.call("window-rules/list-views")) == 5)
                click()
                until(lambda: focused() == ids[0])
                ids.pop(1)
                print("PASS target-unmap updates remaining cards")
                focus(ids[-2])
                ok(request(connection=owner))
                closing_id = ids[-1]
                time.sleep(.3)  # opening slide
                ipc.call("stipc/move_cursor", dict(x=1089, y=511))
                time.sleep(.15)  # hover the close button first, as a user does
                click(1089, 511)  # the last card's close button, not card activation
                until(lambda: len(ipc.call("window-rules/list-views")) == 4)
                assert focused() == ids[-2], "close button activated its target"
                assert closing_id not in [v["id"] for v in ipc.call("window-rules/list-views")]
                ids.pop()
                click(200, 550)  # the popup shrank around its centre: the first card moved right
                until(lambda: focused() == ids[0])
                print("PASS close-only target and card removal")
                def pixel_at(name, point=(16, 510)):
                    subprocess.run(["grim", "-l", "0", str(tmp / name)], env=env, check=True, stderr=log, timeout=5)
                    return Image.open(tmp / name).convert("RGB").getpixel(point)
                # Exercise the shell's running -> pinned-empty route, not just raw hide IPC.
                import sys
                from types import SimpleNamespace
                from unittest.mock import Mock, patch
                sys.path.insert(0, str(ROOT))
                from wfde.shell.previews import PreviewManager
                def send_hover(data):
                    reply = request(**{k: v for k, v in data.items() if k != "generation"})
                    ok(reply)
                    if data["action"] == "retarget":
                        assert reply.get("reused"), ("return abandoned closing popup", reply)
                hover = PreviewManager(SimpleNamespace(send=send_hover), Mock())
                empty = SimpleNamespace(group=SimpleNamespace(windows=[]))
                with patch.dict(sys.modules, {"wfde.shell.surface": SimpleNamespace(
                        FlyoutManager=SimpleNamespace(current=None))}):
                    for count, animated, forced in ((1, True, False), (2, True, False),
                                                     (1, False, False), (2, True, True)):
                        focus(ids[-1])
                        ok(request("hide"))
                        point = (316 if count == 1 else 206, 530)
                        backdrop = pixel_at("empty-backdrop.png", point)
                        running = Mock()
                        running.group.windows = ids[:count]
                        running.tasklist.preview_data.return_value = dict(
                            output=output["name"], ids=ids[:count], anchor=dict(
                                x=400, y=680, width=40, height=40), dark=False, animations=animated)
                        ipc.call("stipc/move_cursor", dict(x=420, y=700))
                        hover.enter(running)
                        hover._show()
                        time.sleep(.3)
                        opened = pixel_at("empty-opened.png", point)
                        assert all(abs(v - 246) < 3 for v in opened), opened
                        ipc.call("stipc/move_cursor", dict(x=620, y=700))
                        hover.leave(running)
                        started = time.monotonic()
                        if forced:
                            hover.cancel()
                        else:
                            hover.enter(empty)
                            hover._switch()  # the switch delay elapsed
                        if animated and not forced:
                            time.sleep(.035)  # Let the first 16ms animation frame reach the renderer.
                        early = pixel_at("empty-early.png", point)
                        elapsed = time.monotonic() - started
                        if animated and not forced:
                            assert elapsed < .12, ("capture missed closing tail", elapsed)
                            assert early != backdrop, ("hover forced immediate hide", count, early)
                            assert early != opened, ("hover did not begin closing", count, early)
                            if count == 2:
                                ipc.call("stipc/move_cursor", dict(x=420, y=700))
                                hover.enter(running)  # Reuse the closing node; keep input callbacks alive.
                                hover._switch()
                                time.sleep(.22)
                                assert pixel_at("empty-return.png", point) == opened
                                click(320, 550)
                                until(lambda: focused() == ids[0])
                                focus(ids[-1])
                                ipc.call("stipc/move_cursor", dict(x=620, y=700))
                                hover.leave(running)
                                hover.enter(empty)
                                hover._switch()
                                elapsed = 0
                            time.sleep(max(0, .17 - elapsed))
                            assert pixel_at("empty-closed.png", point) == backdrop
                            assert request("retarget", ids=ids[:count]).get("visible") is False
                        else:
                            assert early == backdrop, ("forced/reduced-motion close animated", early, backdrop)
                        hover.cancel()
                print("PASS running->empty shell hover: singleton/group 120ms pixel tail, no stranded popup, immediate forced/reduced-motion close")
                ok(request(dark=False, animations=False))
                assert all(abs(v - 246) < 3 for v in pixel_at("light.png"))
                ok(request(dark=True, animations=False))
                assert all(abs(v - 40) < 3 for v in pixel_at("dark.png"))
                print("PASS theme palette and disabled animation settles immediately")
                focus(ids[-1])
                ipc.call("stipc/move_cursor", dict(x=209, y=511))
                hot = pixel_at("close-hover.png", (201, 502))
                assert hot[0] > 170 and hot[1] < 70 and hot[2] < 80, hot
                ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="press"))
                ipc.call("stipc/move_cursor", dict(x=100, y=550))
                ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="release"))
                assert len(ipc.call("window-rules/list-views")) == 4
                assert focused() == ids[-1], "release on a different target activated a card"
                print("PASS close hover feedback and press/release target separation")
                focus(ids[-1])
                ipc.call("stipc/move_cursor", dict(x=420, y=700))
                ok(request("hide"))
                ok(request(dark=False, animations=True))
                assert pixel_at("opening.png") != (246, 246, 246)
                time.sleep(.3)
                opened = pixel_at("opened.png")
                assert all(abs(v - 246) < 3 for v in opened), opened
                ok(request("leave"))
                time.sleep(.45)  # inside 120ms visual tail, after 400ms pointer grace
                tail = pixel_at("tail.png")
                assert tail != (246, 246, 246), tail
                click()
                assert focused() == ids[-1], "closing tail still accepts input"
                ok(request(dark=True, animations=True))  # cancels previous tail/timer
                time.sleep(.4)
                assert all(abs(v - 40) < 3 for v in pixel_at("reopened.png"))
                click()
                until(lambda: focused() == ids[0])
                ok(request(dark=False, animations=True))
                ok(request("hide"))  # forced cancellation must not animate
                assert pixel_at("cancelled.png") != (246, 246, 246)
                focus(ids[-1])
                ok(request(connection=owner, animations=True))
                print("PASS opening, visual-only dismissal, rapid reopen and forced cancellation")
                # A -> B -> C keeps the drawn shell, retargets size/position from its current
                # frame, and never repeats the 40px opening slide or drops to zero opacity.
                ipc.call("stipc/move_cursor", dict(x=420, y=700))
                ok(request("hide"))
                def anchor(x, y=680):
                    return dict(x=x, y=y, width=40, height=40)
                def bounds(name, y=492):
                    subprocess.run(["grim", str(tmp / name)], env=env, check=True, stderr=log, timeout=5)
                    image = Image.open(tmp / name).convert("RGB")
                    xs = [x for x in range(image.width)
                          if all(abs(v - 246) < 3 for v in image.getpixel((x, y))) ]
                    assert xs, (name, "popup vanished or repeated opening slide")
                    return min(xs), max(xs)
                ok(request(ids=ids[:1], anchor=anchor(100), dark=False, animations=False))
                a = bounds("scrub-a.png")
                reused = request("retarget", ids=ids[:2], anchor=anchor(700), dark=False, animations=True)
                ok(reused)
                assert reused.get("reused") is True, reused
                b_mid = bounds("scrub-b-mid.png")
                assert a[0] <= b_mid[0] < 505, (a, b_mid)
                assert a[1] <= b_mid[1] < 945, (a, b_mid)
                ipc.call("stipc/move_cursor", dict(x=520, y=700))
                reused = request("retarget", ids=ids[2:3], anchor=anchor(500), dark=False, animations=True)
                assert reused.get("reused") is True, reused
                c_mid = bounds("scrub-c-mid.png")
                assert min(b_mid[0], 413) - 5 <= c_mid[0] <= 505, (b_mid, c_mid)
                assert 220 < b_mid[1] - b_mid[0] < 440, b_mid
                assert 220 < c_mid[1] - c_mid[0] < 440, c_mid
                time.sleep(.25)
                c = bounds("scrub-c.png")
                assert abs(c[0] - 413) < 5 and abs(c[1] - 626) < 5, c
                ok(request("toggle", ids=ids[2:3], anchor=anchor(500), dark=False, animations=True))
                focus(ids[-1])
                click(520, 550)
                assert focused() == ids[-1], "toggle after retarget did not hide"
                # Disabled animations jump directly to final geometry, including mid-transition.
                ok(request(ids=ids[:1], anchor=anchor(100), dark=False, animations=True))
                ok(request(ids=ids[:2], anchor=anchor(700), dark=False, animations=False))
                reduced = bounds("scrub-reduced.png")
                assert abs(reduced[0] - 503) < 5 and abs(reduced[1] - 936) < 5, reduced
                click(610, 550)
                until(lambda: focused() == ids[0])
                focus(ids[-1])
                ok(request(ids=ids[:2], anchor=anchor(700), dark=False, animations=False))
                ipc.call("stipc/move_cursor", dict(x=720, y=550))
                ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="press"))
                ok(request("retarget", ids=ids[2:3], anchor=anchor(700), dark=False, animations=False))
                ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="release"))
                assert focused() == ids[-1], "old card press activated new retarget content"
                click(720, 550)
                until(lambda: focused() == ids[2])
                focus(ids[-1])
                ipc.call("stipc/move_cursor", dict(x=420, y=700))
                # Retarget an opening frame, then a closing tail; callbacks must survive both.
                ok(request(ids=ids[:1], anchor=anchor(100), dark=False, animations=True))
                ipc.call("stipc/move_cursor", dict(x=720, y=700))
                ok(request(ids=ids[:2], anchor=anchor(700), dark=False, animations=True))
                time.sleep(.25)
                bounds("scrub-opening-retarget.png")
                ok(request("leave"))
                time.sleep(.45)  # into the 120ms closing tail after the 400ms grace
                ipc.call("stipc/move_cursor", dict(x=520, y=700))
                reused = request("retarget", ids=ids[2:3], anchor=anchor(500), dark=False, animations=True)
                assert reused.get("reused") is True, reused
                time.sleep(.25)
                bounds("scrub-closing-retarget.png")
                click(520, 550)
                until(lambda: focused() == ids[2])
                ok(request(ids=ids[:2], anchor=anchor(700), dark=False, animations=True))
                ok(request(ids=ids[:1], anchor=anchor(100), dark=False, animations=True))
                ok(request("hide"))
                time.sleep(.3)
                focus(ids[-1])
                click(120, 550)
                assert focused() == ids[-1], "forced cancellation left a retarget alive"
                missed = request("retarget", ids=ids[:1], anchor=anchor(100))
                ok(missed)
                assert missed.get("visible") is False, missed
                click(120, 550)
                assert focused() == ids[-1], "missed retarget reopened without first-hover delay"
                ok(request(ids=ids[:1], anchor=anchor(100), animations=False))
                ok(request("retarget", ids=ids[:2], anchor=anchor(700), animations=True))
                owner.close()
                owner = IPC(path)
                missed = request("retarget", ids=ids[:1], anchor=anchor(100))
                assert missed.get("visible") is False, missed
                print("PASS A->B->C same-node reuse, continuous geometry, reduced motion, stale presses, opening/closing retarget, toggle and cancellation")
                # Reconciliation outside popup + new anchor must not erase leave dismissal.
                ipc.call("stipc/move_cursor", dict(x=1000, y=400))
                ok(request(ids=ids[:1], anchor=anchor(100), animations=False))
                ok(request("leave"))
                ok(request("retarget", ids=ids[:2], anchor=anchor(700), animations=False))
                time.sleep(.5)
                missed = request("retarget", ids=ids[:1], anchor=anchor(100))
                assert missed.get("visible") is False, "reconciliation cancelled grace dismissal"
                print("PASS outside-pointer reconciliation retains grace dismissal")

                # Sample actual thumbnail alpha relative to chrome, not only popup bounds.
                # Synthetic clients have zero red; dividing cancels the global closing fade.
                def content_fade(name):
                    subprocess.run(["grim", "-l", "0", str(tmp / name)], env=env, check=True, stderr=log, timeout=5)
                    image = Image.open(tmp / name).convert("RGB")
                    chrome = image.getpixel((316, 530))[0]
                    content = image.getpixel((420, 590))[0]
                    def channel(value):
                        value /= 255
                        if RENDERER == "vulkan":
                            return value / 12.92 if value <= .04045 else ((value + .055) / 1.055) ** 2.4
                        return value
                    chrome, content = channel(chrome), channel(content)
                    bg_chrome, bg_content = map(channel, backdrop)
                    chrome_fill, card_fill = channel(246), channel(252)
                    alpha = (chrome - bg_chrome) / (chrome_fill - bg_chrome)
                    assert alpha > .2, (name, chrome, content)
                    # The fading card is drawn over fading chrome, not directly over the desktop.
                    under_card = chrome_fill * alpha + bg_content * (1-alpha)
                    card = card_fill * alpha + under_card * (1-alpha)
                    return (card - content) / (alpha * card)
                for mid_fade in (False, True):
                    ipc.call("stipc/move_cursor", dict(x=420, y=700))
                    ok(request("hide"))
                    subprocess.run(["grim", str(tmp / "content-backdrop.png")], env=env, check=True, stderr=log, timeout=5)
                    background = Image.open(tmp / "content-backdrop.png").convert("RGB")
                    backdrop = [background.getpixel(p)[0] for p in ((316, 530), (420, 590))]
                    ok(request(ids=ids[:1], dark=False, animations=False))
                    ok(request("retarget", ids=ids[1:2], dark=False, animations=True))
                    time.sleep(.07 if mid_fade else .22)
                    before = content_fade("content-before.png")
                    if mid_fade:
                        ok(request("retarget", ids=ids[2:3], dark=False, animations=True))
                        rapid = content_fade("content-rapid.png")
                        assert rapid >= before - .10, ("rapid retarget alpha jump", before, rapid)
                        before = rapid
                    ipc.call("stipc/feed_key", {"key": "KEY_ESC", "state": True})
                    ipc.call("stipc/feed_key", {"key": "KEY_ESC", "state": False})
                    after = content_fade("content-closing.png")
                    assert abs(after - before) < .14, ("closing content alpha flash", mid_fade, before, after)
                ok(request("hide"))
                print("PASS settled/mid-retarget closing and rapid-retarget thumbnail pixel alpha continuity")
                # Closing a minimized card must neither restore it nor focus another card.
                ok(ipc.call("wfde/minimize", dict(id=ids[1])))
                ok(request(ids=[ids[1], ids[2]]))
                click(397, 511)
                until(lambda: len(ipc.call("window-rules/list-views")) == 3)
                assert focused() == ids[-1]
                click(507, 511)  # remaining singleton recenters and can close too
                until(lambda: len(ipc.call("window-rules/list-views")) == 2)
                assert focused() == ids[-1]
                ids[:] = [ids[0], ids[-1]]
                ok(request(animations=True))
                print("PASS minimized close, singleton recentering and empty-group teardown")
                # Lock without surfaces exercises timeout black fallback and cancellation.
                protocol = "/usr/share/wayland-protocols/staging/ext-session-lock/ext-session-lock-v1.xml"
                subprocess.run(["wayland-scanner", "client-header", protocol, str(tmp / "lock.h")], check=True)
                subprocess.run(["wayland-scanner", "private-code", protocol, str(tmp / "lock-protocol.c")], check=True)
                (tmp / "lock.c").write_text(LOCK_CLIENT)
                subprocess.run(["cc", str(tmp / "lock.c"), str(tmp / "lock-protocol.c"),
                                "-lwayland-client", "-o", str(tmp / "lock")], check=True)
                ipc.call("stipc/move_cursor", dict(x=420, y=700))
                ok(request(animations=True))
                time.sleep(.3)
                ok(request("leave"))
                time.sleep(.21)  # lock during the closing tail, not just a settled popup
                locker = subprocess.Popen([str(tmp / "lock")], env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log)
                children.append(locker)
                assert select.select([locker.stdout], [], [], 5)[0], "lock timeout"
                assert locker.stdout.readline().strip() == b"locked"
                bad(request(connection=owner))
                subprocess.run(["grim", str(tmp / "locked.png")], env=env, check=True, stderr=log, timeout=5)
                assert Image.open(tmp / "locked.png").convert("RGB").getpixel((118, 590)) == (0, 0, 0)
                click()
                assert focused() != ids[0]
                locker.stdin.write(b"u\n"); locker.stdin.flush()
                locker.wait(timeout=5)
                click()
                assert focused() != ids[0], "cancelled popup survived unlock"
                subprocess.run(["grim", str(tmp / "unlocked.png")], env=env, check=True, stderr=log, timeout=5)
                assert Image.open(tmp / "unlocked.png").convert("RGB").getpixel((118, 590)) != (0, 119, 170)
                ok(request(connection=owner))
                locker = subprocess.Popen([str(tmp / "lock")], env=env, stdin=subprocess.PIPE,
                                          stdout=subprocess.PIPE, stderr=log)
                children.append(locker)
                assert select.select([locker.stdout], [], [], 5)[0]
                assert locker.stdout.readline().strip() == b"locked"
                locker.terminate()
                locker.wait(timeout=5)
                bad(request(connection=owner))
                assert compositor.poll() is None
                print("PASS closing-tail lock cancellation, locked input, abandoned lock rejection")
                ipc.close(); owner.close(); other.close()
            except BaseException:
                print((tmp / "wayfire.log").read_text()[-6000:])
                raise
            finally:
                for child in children:
                    if child.poll() is None:
                        child.terminate()
                    child.wait(timeout=5)
                if compositor.poll() is None:
                    compositor.terminate()
                compositor.wait(timeout=10)


if __name__ == "__main__":
    main()
