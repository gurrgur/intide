"""Disposable headless smoke: python tests/bundled_plugins.py after Meson build.

Requires wayfire, foot, grim, Pillow and the shell's GTK4/Gtk4LayerShell bindings.
Never connects to an existing compositor or writes user configuration.
"""
import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

from native_task_preview import IPC, until
from render_backend import BUILD, WAYFIRE, RENDERER, check_renderer

ROOT = Path(__file__).resolve().parents[1]
PLUGINS = ("wfde", "kinetic", "edge-clamp", "overview", "alttab", "menu-focus", "windeco", "snapping")

# Synthetic on-demand layer surface, not the real shell or its settings.
MENU = r'''
import gi
import sys
gi.require_version("Gtk", "4.0")
gi.require_version("Gtk4LayerShell", "1.0")
from gi.repository import Gtk, GLib, Gtk4LayerShell as Layer
window = Gtk.Window(title="Disposable smoke menu")
Layer.init_for_window(window)
Layer.set_namespace(window, "wfde-smoke-menu")
Layer.set_layer(window, Layer.Layer.TOP)
Layer.set_anchor(window, Layer.Edge.TOP, True)
Layer.set_anchor(window, Layer.Edge.LEFT, True)
Layer.set_keyboard_mode(window, Layer.KeyboardMode.ON_DEMAND)
window.set_default_size(200, 100)
window.set_child(Gtk.Entry(text="Synthetic menu"))
window.present()
loop = GLib.MainLoop()
GLib.timeout_add(250, lambda: (print("ready", flush=True), False)[1])
GLib.io_add_watch(sys.stdin, GLib.IO_IN, lambda *_: (loop.quit(), False)[1])
loop.run()
window.destroy()
'''


def main():
    for name in PLUGINS:
        assert (BUILD / "plugin" / f"lib{name}.so").is_file(), name
        metadata = ET.parse(ROOT / "plugin/metadata" / f"{name}.xml")
        assert metadata.find(f".//plugin[@name='{name}']") is not None, name
    with tempfile.TemporaryDirectory(prefix="wfde-bundled-plugins-") as directory:
        tmp = Path(directory)
        runtime = tmp / "runtime"
        runtime.mkdir(mode=0o700)
        config = tmp / "wayfire.ini"
        config.write_text("[core]\nplugins = ipc ipc-rules stipc place resize grid vswitch wm-actions "
                          + " ".join(PLUGINS) + "\nxwayland = false\npreferred_decoration_mode = server\n"
                          "[overview]\ntoggle = <super> KEY_TAB | wfde:taskview\n"
                          "[alttab]\nnext = <alt> KEY_TAB\ndelay = 0\n")
        env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime), "XDG_CONFIG_HOME": str(tmp),
               "WAYFIRE_PLUGIN_PATH": str(BUILD / "plugin"),
               "WAYFIRE_PLUGIN_XML_PATH": str(ROOT / "plugin/metadata"),
               "WLR_BACKENDS": "headless", "WLR_HEADLESS_OUTPUTS": "1",
               "WLR_RENDERER": RENDERER, "WLR_RENDERER_ALLOW_SOFTWARE": "1"}
        for key in ("WAYLAND_DISPLAY", "WAYFIRE_SOCKET", "DISPLAY"):
            env.pop(key, None)
        children = []
        ipc = None
        with (tmp / "wayfire.log").open("w") as log:
            compositor = subprocess.Popen([WAYFIRE, "-c", str(config)], env=env, stdout=log, stderr=log)
            try:
                path = until(lambda: next(iter(runtime.glob("wayfire-*.socket")), None))
                ipc = IPC(path)
                check_renderer(compositor, tmp / "wayfire.log")
                env["WAYLAND_DISPLAY"] = next(p.name for p in runtime.glob("wayland-*") if p.suffix != ".lock")
                mappings = Path(f"/proc/{compositor.pid}/maps").read_text().splitlines()
                for name in PLUGINS:
                    paths = {Path(line.split()[-1]).resolve() for line in mappings
                             if line.split()[-1].endswith(f"/lib{name}.so")}
                    assert paths == {(BUILD / "plugin" / f"lib{name}.so").resolve()}, (name, paths)
                print(f"PASS all eight modules mapped exclusively from {BUILD / 'plugin'}; metadata parses")

                def ok(method, data=None):
                    reply = ipc.call(method, data)
                    assert reply.get("result") == "ok", (method, reply)
                    return reply

                def focused():
                    return (ipc.call("window-rules/get-focused-view").get("info") or {}).get("id")

                def key(name, state):
                    return ok("stipc/feed_key", {"key": name, "state": state})

                def tap(name):
                    key(name, True)
                    key(name, False)

                def image(name):
                    from PIL import Image
                    target = tmp / f"{name}.png"
                    subprocess.run(["grim", str(target)], env=env, check=True, timeout=5, stderr=log)
                    return Image.open(target).convert("RGB").tobytes()

                for i in range(3):
                    children.append(subprocess.Popen(
                        ["foot", "--config=/dev/null", f"--title=Bundled smoke {i}",
                         f"--override=colors-dark.background={('993333', '339933', '333399')[i]}",
                         "sh", "-c", "printf 'Disposable bundled plugin smoke\\n'; read line"],
                        env=env, stdout=log, stderr=log))
                views = until(lambda: (v if len(v) == 3 and all(w["mapped"] for w in v) else None)
                              if (v := ipc.call("window-rules/list-views")) else None)
                ids = [v["id"] for v in views]
                ok("wfde/activate", {"id": ids[-1]})
                until(lambda: focused() == ids[-1])
                time.sleep(.5)
                normal = image("normal")
                assert ok("wfde/trigger", {"name": "taskview"})["handled"]
                time.sleep(.5)
                assert image("overview") != normal, "taskview binding did not change rendered scene"
                tap("KEY_ESC")
                time.sleep(.5)
                assert focused() == ids[-1], "overview Escape changed focus"
                print("PASS wfde:taskview binding renders overview and Escape preserves focus")

                normal = image("normal-after-overview")
                key("KEY_LEFTALT", True)
                tap("KEY_TAB")
                time.sleep(.3)
                assert image("alttab") != normal, "Alt+Tab did not render switcher"
                key("KEY_LEFTALT", False)
                until(lambda: focused() in ids and focused() != ids[-1])
                print("PASS Alt+Tab selects another synthetic window on modifier release")

                ok("wfde/minimize", {"id": ids[0]})
                until(lambda: next(v for v in ipc.call("window-rules/list-views") if v["id"] == ids[0])["minimized"])
                ok("wfde/activate", {"id": ids[0]})
                until(lambda: focused() == ids[0])
                assert not next(v for v in ipc.call("window-rules/list-views") if v["id"] == ids[0])["minimized"]
                print("PASS taskbar activation restores minimized window with all plugins loaded")

                menu = subprocess.Popen([sys.executable, "-c", MENU],
                    env={**env, "GDK_BACKEND": "wayland", "GSETTINGS_BACKEND": "memory",
                         "LD_PRELOAD": "libgtk4-layer-shell.so.0"},
                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log)
                children.append(menu)
                assert select.select([menu.stdout], [], [], 5)[0], "synthetic menu timeout"
                assert menu.stdout.readline().strip() == b"ready", "synthetic menu failed"
                ok("stipc/move_cursor", {"x": 50, "y": 50})
                for mode in ("press", "release"):
                    ok("stipc/feed_button", {"combo": "BTN_LEFT", "mode": mode})
                until(lambda: focused() not in ids)
                menu_focus = focused()
                children.append(subprocess.Popen(
                    ["foot", "--config=/dev/null", "--title=Menu pending window",
                     "sh", "-c", "read line"], env=env, stdout=log, stderr=log))
                pending = until(lambda: next((v for v in ipc.call("window-rules/list-views")
                                              if v.get("title") == "Menu pending window"), None))
                time.sleep(.3)
                assert focused() == menu_focus, "new window stole on-demand menu focus"
                menu.stdin.write(b"close\n")
                menu.stdin.flush()
                menu.wait(timeout=5)
                until(lambda: focused() == pending["id"])
                ok("wfde/activate", {"id": ids[0]})
                until(lambda: focused() == ids[0])
                print("PASS menu-focus defers new-window focus until menu closes; taskbar activation wins afterward")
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
