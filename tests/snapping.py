"""Disposable snapping regression: python tests/snapping.py [--stock] [--build-dir DIR].

Never connects to the desktop or writes user configuration. --stock demonstrates
upstream move/grid behavior against the same synthetic windows.
"""
import argparse
import os
import shlex
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from native_task_preview import IPC, until

ROOT = Path(__file__).resolve().parents[1]
CSD_CLIENT = '''
import gi
gi.require_version("Gtk", "4.0")
from gi.repository import Gtk, GLib
app = Gtk.Application(application_id="org.wfde.SnappingTest")
def activate(app):
    window = Gtk.ApplicationWindow(application=app, title="Snapping CSD")
    window.set_default_size(600, 400)
    window.set_titlebar(Gtk.HeaderBar())
    window.set_child(Gtk.Label(label="Disposable snapping regression"))
    window.present()
app.connect("activate", activate)
app.run(None)
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stock", action="store_true")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--scale", type=float, default=1)
    parser.add_argument("--negative-origin", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="wfde-snapping-") as directory:
        tmp = Path(directory)
        runtime = tmp / "runtime"
        runtime.mkdir(mode=0o700)
        if not args.stock:
            flags = shlex.split(subprocess.check_output(
                ["pkg-config", "--cflags", "--libs", "wayfire"], text=True))
            subprocess.run(["c++", "-std=c++17", "-shared", "-fPIC", "-DWLR_USE_UNSTABLE",
                            "-DWAYFIRE_PLUGIN", str(ROOT / "tests/snapping_transaction_fixture.cpp"),
                            "-o", str(tmp / "libsnapping-transaction-fixture.so"), *flags], check=True)
        config = tmp / "wayfire.ini"
        config.write_text("[core]\nplugins = ipc ipc-rules stipc place wm-actions windeco kinetic "
                          + ("move grid" if args.stock else "snapping grid snapping-transaction-fixture")
                          + "\nxwayland = false\npreferred_decoration_mode = server\ntransaction_timeout = 500\n"
                          "[grid]\ntype = none\nslot_c = <super> KEY_UP\nrestore = <super> KEY_DOWN\n"
                          "slot_l = <super> KEY_LEFT\nslot_r = <super> KEY_RIGHT\n"
                          "[wm-actions]\ntoggle_fullscreen = <super> KEY_F\n"
                          "[windeco]\nstyle = win11\ntheme = light\nshadows = true\n"
                          + f"[output:HEADLESS-1]\nscale = {args.scale}\n"
                          + ("position = -1280,-720\n" if args.negative_origin else ""))
        base_config = config.read_text()
        env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime), "XDG_CONFIG_HOME": str(tmp),
               "WAYFIRE_PLUGIN_PATH": str(tmp) + ":" + str(args.build_dir / "plugin"),
               "WAYFIRE_PLUGIN_XML_PATH": str(ROOT / "plugin/metadata"),
               "WLR_BACKENDS": "headless", "WLR_HEADLESS_OUTPUTS": "1",
               "WLR_RENDERER": "gles2", "WLR_RENDERER_ALLOW_SOFTWARE": "1",
               "GDK_BACKEND": "wayland", "GSETTINGS_BACKEND": "memory"}
        for key in ("WAYLAND_DISPLAY", "WAYFIRE_SOCKET", "DISPLAY"):
            env.pop(key, None)
        children = []
        ipc = None
        with (tmp / "wayfire.log").open("w") as log:
            compositor = subprocess.Popen(["wayfire", "-c", str(config)], env=env,
                                          stdout=log, stderr=log)
            try:
                path = until(lambda: next(iter(runtime.glob("wayfire-*.socket")), None))
                ipc = IPC(path)
                output = ipc.call("window-rules/list-outputs")[0]
                print("output", output, flush=True)
                origin = output["geometry"]
                maps = Path(f"/proc/{compositor.pid}/maps").read_text()
                for module in ("windeco", "kinetic") + (() if args.stock else ("snapping",)):
                    paths = {Path(line.split()[-1]).resolve() for line in maps.splitlines()
                             if line.split()[-1].endswith(f"/lib{module}.so")}
                    assert paths == {(args.build_dir / "plugin" / f"lib{module}.so").resolve()}, paths
                env["WAYLAND_DISPLAY"] = next(p.name for p in runtime.glob("wayland-*")
                                              if p.suffix != ".lock")

                def ok(method, data=None):
                    reply = ipc.call(method, data)
                    assert reply.get("result") == "ok", (method, reply)
                    return reply

                def image(name):
                    from PIL import Image
                    path = tmp / (name + ".png")
                    subprocess.run(["grim", "-o", output["name"], str(path)], env=env,
                                   check=True, timeout=5, stderr=log)
                    rendered = Image.open(path).convert("RGB")
                    return rendered.resize((int(origin["width"]), int(origin["height"])))

                def cursor(x, y):
                    ok("stipc/move_cursor", dict(x=int(x + origin["x"]), y=int(y + origin["y"])))

                def button(mode):
                    ok("stipc/feed_button", dict(combo="BTN_LEFT", mode=mode))

                def key(name, state):
                    ok("stipc/feed_key", dict(key=name, state=state))

                def settings(snap=True, snap_off=True):
                    config.write_text(base_config + "\n[snapping]\n"
                                      + f"enable_snap = {str(snap).lower()}\n"
                                      + f"enable_snap_off = {str(snap_off).lower()}\n")
                    time.sleep(.3)

                def super_key(name):
                    key("KEY_LEFTMETA", True)
                    key(name, True)
                    key(name, False)
                    key("KEY_LEFTMETA", False)
                    time.sleep(.35)

                for csd in (False, True):
                    title = "Snapping CSD" if csd else "Snapping SSD"
                    command = ([sys.executable, "-c", CSD_CLIENT] if csd else
                               ["foot", "--config=/dev/null", "--title=" + title, "--override=colors-dark.background=0077aa",
                                "sh", "-c", "read line"])
                    protocol = tmp / (title + ".wayland.log")
                    with protocol.open("w") as protocol_log:
                        child = subprocess.Popen(command, env={**env, "WAYLAND_DEBUG": "client"},
                                                 stdout=log, stderr=protocol_log)
                    children.append(child)
                    view = until(lambda: next((v for v in ipc.call("window-rules/list-views")
                                               if v.get("title") == title), None))
                    view_id = view["id"]

                    def info():
                        return next(v for v in ipc.call("window-rules/list-views") if v["id"] == view_id)

                    time.sleep(1)
                    normal = info()["geometry"]
                    super_key("KEY_UP")
                    maximized = info()["geometry"]
                    assert maximized["width"] > normal["width"], (normal, maximized)
                    press_x = maximized["x"] + maximized["width"] // 3
                    press_y = maximized["y"] + 12
                    title_color = image("maximized").getpixel((int(press_x), int(press_y)))
                    cursor(int(press_x), int(press_y))
                    button("press")
                    cursor(int(press_x + 12), int(press_y + 12))
                    time.sleep(.1)
                    cursor(420, 260)
                    time.sleep(.08)
                    rendered = image("dragging")
                    # Check actual rendered titlebar, not the unmoved logical view geometry.
                    matches = lambda y: max(abs(a - b) for a, b in
                        zip(rendered.getpixel((420, y)), title_color)) <= 3
                    title_rows = [y for y in range(180, 275) if all(matches(y + d) for d in range(4))]
                    button("release")
                    time.sleep(.35)
                    restored = info()["geometry"]
                    print(title, "normal", normal, "maximized", maximized, "dragged", restored,
                          "cursor", (420, 260), "rendered title rows", title_rows[:4], flush=True)
                    assert title_rows and abs(title_rows[0] - 248) <= 3, (title_color, title_rows)
                    assert abs(restored["width"] - normal["width"]) <= 2, (normal, restored)
                    assert abs(restored["height"] - normal["height"]) <= 2, (normal, restored)
                    assert abs(260 - restored["y"] - 12) <= 3, "titlebar grab moved away from cursor"

                    def size_is(geometry, width, height):
                        assert abs(geometry["width"] - width) <= 2, geometry
                        assert abs(geometry["height"] - height) <= 2, geometry

                    def drag_to(x, y):
                        g = info()["geometry"]
                        sx, sy = int(g["x"] + g["width"] / 3), int(g["y"] + 12)
                        cursor(sx, sy)
                        button("press")
                        cursor(sx + 12, sy + 12)
                        time.sleep(.06)
                        cursor(x, y)
                        time.sleep(.1)
                        button("release")
                        time.sleep(.4)

                    # Ordinary titlebar movement keeps its absolute grab offset.
                    before = info()["geometry"]
                    sx = int(before["x"] + before["width"] / 3)
                    if not args.stock:
                        until(lambda: any("wl_keyboard" in line and ".enter(" in line
                                          for line in protocol.read_text().splitlines()))
                    start = protocol.stat().st_size
                    drag_to(sx + 30, before["y"] + 42)
                    if not args.stock:
                        focus_events = [line for line in protocol.read_bytes()[start:].decode(errors="replace").splitlines()
                                        if "wl_keyboard" in line and ".leave(" in line]
                        assert not focus_events, (title, focus_events)
                    moved = info()["geometry"]
                    assert abs(moved["x"] - before["x"] - 30) <= 2, (before, moved)
                    assert abs(moved["y"] - before["y"] - 30) <= 2, (before, moved)

                    area = output["workarea"]
                    w, h = area["width"], area["height"]
                    for name, x, y, width, height in (
                        ("left", 1, h / 2, w / 2, h),
                        ("right", w - 1, h / 2, w / 2, h),
                        ("top-left", 1, 1, w / 2, h / 2),
                        ("top-right", w - 1, 1, w / 2, h / 2),
                        ("bottom-left", 1, h - 1, w / 2, h / 2),
                        ("bottom-right", w - 1, h - 1, w / 2, h / 2),
                        ("maximize", w / 2, 1, w, h),
                    ):
                        before_snap = info()["geometry"]
                        drag_to(x + area["x"], y + area["y"])
                        size_is(info()["geometry"], width, height)
                        super_key("KEY_DOWN")
                        size_is(info()["geometry"], normal["width"], normal["height"])
                        restored = info()["geometry"]
                        assert all(abs(restored[k] - before_snap[k]) <= 2 for k in before_snap), (
                            before_snap, restored)
                        print("PASS", title, "edge", name, "and full restore", flush=True)

                    for name, width, height in (("KEY_LEFT", w / 2, h),
                                                ("KEY_RIGHT", w / 2, h), ("KEY_UP", w, h)):
                        super_key(name)
                        size_is(info()["geometry"], width, height)
                        super_key("KEY_DOWN")
                        size_is(info()["geometry"], normal["width"], normal["height"])
                    before_fullscreen = info()["geometry"]
                    super_key("KEY_F")
                    size_is(info()["geometry"], origin["width"], origin["height"])
                    super_key("KEY_F")
                    size_is(info()["geometry"], normal["width"], normal["height"])
                    restored = info()["geometry"]
                    assert all(abs(restored[k] - before_fullscreen[k]) <= 2 for k in restored), (
                        before_fullscreen, restored)
                    print("PASS", title, "normal move, keyboard slots and fullscreen restore", flush=True)

                    super_key("KEY_LEFT")
                    drag_to(420, 260)
                    size_is(info()["geometry"], normal["width"], normal["height"])
                    assert abs(info()["geometry"]["y"] - 248) <= 3, info()
                    print("PASS", title, "half-tile snap-off preserves titlebar and restore size", flush=True)

                    super_key("KEY_UP")
                    g = info()["geometry"]
                    cursor(g["width"] / 3, g["y"] + 12)
                    button("press")
                    cursor(g["width"] / 3 + 2, g["y"] + 14)
                    button("release")
                    size_is(info()["geometry"], w, h)
                    print("PASS", title, "sub-threshold release leaves maximized state", flush=True)

                    if not args.stock:
                        super_key("KEY_DOWN")
                        settings(snap=False)
                        drag_to(1, h / 2)
                        size_is(info()["geometry"], normal["width"], normal["height"])
                        super_key("KEY_UP")  # Keyboard snapping remains independent of the edge switch.
                        size_is(info()["geometry"], w, h)
                        settings(snap_off=False)
                        drag_to(420, 260)
                        size_is(info()["geometry"], w, h)
                        super_key("KEY_DOWN")
                        size_is(info()["geometry"], normal["width"], normal["height"])
                        settings()
                        super_key("KEY_UP")
                        print("PASS", title, "edge and snap-off switches, independent keyboard slots", flush=True)

                    if csd and not args.stock:
                        # C(V,H) is committed before restore A(V,U); B(U) then indirectly replaces A.
                        ok("snapping-test/arm", {"view-id": view_id})
                        time.sleep(.05)
                        cursor(int(w / 3), 12)
                        button("press")
                        time.sleep(.03)
                        cursor(int(w / 3) + 12, 24)
                        time.sleep(.06)
                        cursor(420, 260)
                        button("release")
                        cursor(600, 350)
                        state = ok("snapping-test/status")
                        assert state["restore_seen"] and not state["blocker_applied"], state
                        time.sleep(.7)
                        state = ok("snapping-test/status")
                        assert state["blocker_applied"] and state["replacement_applied"], state
                        assert state["replacement_has_view"] and not state["restore_applied"], state
                        size_is(info()["geometry"], normal["width"], normal["height"])
                        assert abs(info()["geometry"]["y"] - 248) <= 3, info()
                        before = info()["geometry"]
                        drag_to(before["x"] + before["width"] / 3 + 30, before["y"] + 42)
                        after = info()["geometry"]
                        assert abs(after["x"] - before["x"] - 30) <= 2, (before, after)
                        assert abs(after["y"] - before["y"] - 30) <= 2, (before, after)
                        print("PASS indirect A(V,U) -> B(U) replacement without A applied signal; "
                              "saved release position and subsequent movement", flush=True)
                        super_key("KEY_UP")

                        corner = (int(w - 30), int(h - 30))
                        waiting_color = image("before-unload").getpixel(corner)
                        cursor(int(w / 3), 12)
                        button("press")
                        time.sleep(.03)
                        ok("stipc/delay_next_tx")
                        cursor(int(w / 3) + 12, 24)
                        time.sleep(.06)
                        # IPC geometry reports pending state; pixels prove restore has not applied.
                        assert image("waiting-unload").getpixel(corner) == waiting_color
                        config.write_text(base_config.replace("snapping grid", "grid"))
                        time.sleep(.3)  # Unload cancels the waiting restore and input grab.
                        button("release")
                        time.sleep(.6)
                        settings()
                        before = info()["geometry"]
                        drag_to(before["x"] + before["width"] / 3 + 30, before["y"] + 42)
                        after = info()["geometry"]
                        assert abs(after["x"] - before["x"] - 30) <= 2, (before, after)
                        assert abs(after["y"] - before["y"] - 30) <= 2, (before, after)
                        print("PASS", title, "unload during delayed restore; reloaded movement works", flush=True)
                        super_key("KEY_UP")

                    if csd:
                        cursor(int(w / 3), 12)
                        button("press")
                        time.sleep(.03)
                        ok("stipc/delay_next_tx")
                        cursor(int(w / 3) + 12, 24)
                        time.sleep(.06)  # Let GTK send xdg_toplevel.move before releasing its serial.
                        cursor(420, 260)
                        button("release")
                        cursor(600, 350)  # A released drag must not follow subsequent pointer motion.
                        time.sleep(.7)
                        size_is(info()["geometry"], normal["width"], normal["height"])
                        assert abs(info()["geometry"]["y"] - 248) <= 3, info()
                        print("PASS forced transaction timeout: release before CSD restore applies", flush=True)

                        ok("wayfire/create-headless-output", {"width": 800, "height": 600})
                        outputs = until(lambda: (o if len(o) == 2 else None)
                                        if (o := ipc.call("window-rules/list-outputs")) else None)
                        second = next(o for o in outputs if o["name"] != output["name"])
                        target = second["geometry"]
                        first = output
                        for delayed in (False, True):
                            if delayed:
                                super_key("KEY_UP")
                                waiting_color = image("before-cross").getpixel(corner)
                            g = info()["geometry"]
                            sx, sy = int(g["x"] + g["width"] / 3), int(g["y"] + 12)
                            cursor(sx, sy)
                            button("press")
                            time.sleep(.03)
                            if delayed:
                                ok("stipc/delay_next_tx")
                            cursor(sx + 12, sy + 12)
                            time.sleep(.06)
                            if delayed:
                                assert image("waiting-cross").getpixel(corner) == waiting_color
                            # Only one destination motion: no second event may repair its slot.
                            cursor(target["x"] - origin["x"] + 1,
                                   target["y"] - origin["y"] + target["height"] / 2)
                            button("release")
                            cursor(600, 350)
                            time.sleep(.7)
                            assert info()["output-id"] == second["id"], info()
                            area = second["workarea"]
                            size_is(info()["geometry"], area["width"] / 2, area["height"])
                            assert abs(info()["geometry"]["x"] - area["x"]) <= 2, info()
                            print("PASS direct destination-edge immediate release; delayed restore =",
                                  delayed, flush=True)
                            output, origin = second, target
                            super_key("KEY_DOWN")
                            # Return to the source, leaving the next trial independent.
                            drag_to(first["geometry"]["x"] - origin["x"] + 420,
                                    first["geometry"]["y"] - origin["y"] + 260)
                            assert info()["output-id"] == first["id"], info()
                            output, origin = first, first["geometry"]
                        drag_to(target["x"] - origin["x"] + 400,
                                target["y"] - origin["y"] + 200)
                        assert info()["output-id"] == second["id"], info()
                        output, origin = second, target
                        print("PASS cross-output move uses destination logical coordinates", flush=True)
                        super_key("KEY_UP")
                        cursor(int(origin["width"] / 3), 12)
                        button("press")
                        time.sleep(.03)
                        ok("stipc/delay_next_tx")
                        cursor(int(origin["width"] / 3) + 12, 24)
                        time.sleep(.06)
                        ok("wayfire/destroy-headless-output", {"output": second["name"]})
                        time.sleep(.6)
                        output = ipc.call("window-rules/list-outputs")[0]
                        origin = output["geometry"]
                        button("release")
                        assert compositor.poll() is None
                        assert info()["output-id"] == output["id"], info()
                        super_key("KEY_UP")
                        super_key("KEY_DOWN")
                        print("PASS output removal during delayed restore cancels grab", flush=True)
                        w, h = origin["width"], origin["height"]

                    # Destroy while a tiled drag is pending: no stale callback/input grab.
                    super_key("KEY_UP")
                    cursor(int(w / 3), 12)
                    button("press")
                    time.sleep(.03)
                    ok("stipc/delay_next_tx")
                    cursor(int(w / 3) + 12, 24)
                    time.sleep(.06)
                    child.terminate()
                    child.wait(timeout=5)
                    time.sleep(.2)
                    button("release")
                    assert compositor.poll() is None
                    print("PASS", title, "unmap during restore releases grab", flush=True)
                assert compositor.poll() is None
            except BaseException:
                print((tmp / "wayfire.log").read_text()[-10000:])
                raise
            finally:
                if ipc:
                    ipc.close()
                for child in children:
                    if child.poll() is None:
                        child.terminate()
                    child.wait(timeout=5)
                if compositor.poll() is None:
                    compositor.terminate()
                compositor.wait(timeout=10)


if __name__ == "__main__":
    main()
