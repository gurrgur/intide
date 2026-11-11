"""Disposable headless Wayfire test: kinetic animations are visual only.

Run after `meson compile -C build`: python tests/kinetic_input.py [build-dir]
Requires wayfire (with stipc), GTK 4 and Mesa's software GLES renderer.

A GTK window (client-side title bar, like Firefox) is maximized and its restore
button clicked without moving the pointer; then it is minimized under the
pointer. The window only gets a single pointer leave each time, as without
animations. Input used to follow the animated picture: the client got enter
and motion events while the window shrank, and could keep a hover state.
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from view_picker import IPC, ROOT, until  # noqa: E402

BUILD = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "build"

CLIENT = r'''
import gi
gi.require_version("Gtk", "4.0")
from gi.repository import Gtk, GLib

def activate(app):
    window = Gtk.ApplicationWindow(application=app, title="kinetic-input")
    window.set_default_size(600, 400)
    header = Gtk.HeaderBar()
    window.set_titlebar(header)
    window.maximize()
    window.present()

    def report():
        def walk(widget):
            child = widget.get_first_child()
            while child:
                yield child
                yield from walk(child)
                child = child.get_next_sibling()
        for child in walk(header):
            if "maximize" in child.get_css_classes():
                ok, bounds = child.compute_bounds(window)
                print("BUTTON", bounds.origin.x + bounds.size.width / 2,
                      bounds.origin.y + bounds.size.height / 2, flush=True)
        return False
    GLib.timeout_add(1500, report)

app = Gtk.Application(application_id="org.wfde.KineticInput")
app.connect("activate", activate)
app.run([])
'''


def run(scale):
    ini = (ROOT / "data/wayfire.ini").read_text()
    ini = re.sub(r"@[a-z_]+@", "/nonexistent", ini)
    ini = re.sub(r"(?m)^plugins = (.*)$", lambda m: "plugins = " + m.group(1).replace("autostart ", "") + " stipc",
                 ini)
    ini += f"\n[output:HEADLESS-1]\nmode = 2560x1440@60000\nscale = {scale}\n"
    with tempfile.TemporaryDirectory(prefix="wfde-kinetic-input-") as directory:
        tmp = Path(directory)
        runtime = tmp / "runtime"
        runtime.mkdir(mode=0o700)
        (tmp / "wayfire.ini").write_text(ini)
        (tmp / "client.py").write_text(CLIENT)
        env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime),
               "WAYFIRE_PLUGIN_PATH": str(BUILD / "plugin"),
               "WAYFIRE_PLUGIN_XML_PATH": str(ROOT / "plugin/metadata"),
               "WLR_BACKENDS": "headless", "WLR_HEADLESS_OUTPUTS": "1",
               "WLR_RENDERER": "gles2", "WLR_RENDERER_ALLOW_SOFTWARE": "1", "WLR_LIBINPUT_NO_DEVICES": "1"}
        for name in ("WAYLAND_DISPLAY", "WAYFIRE_SOCKET", "DISPLAY"):
            env.pop(name, None)
        log_path = tmp / "wayfire.log"
        wire = tmp / "wayland-debug.log"
        client = None
        with log_path.open("w") as log:
            compositor = subprocess.Popen(["wayfire", "-c", str(tmp / "wayfire.ini")], env=env,
                                          stdout=log, stderr=log)
            try:
                ipc = IPC(until(lambda: next(iter(runtime.glob("wayfire-*.socket")), None)))
                env["WAYLAND_DISPLAY"] = next(p.name for p in runtime.glob("wayland-*") if p.suffix != ".lock")
                client = subprocess.Popen([sys.executable, str(tmp / "client.py")],
                                          env={**env, "GDK_BACKEND": "wayland", "WAYLAND_DEBUG": "1"},
                                          stdout=subprocess.PIPE, stderr=wire.open("w"), text=True)
                line = ""
                deadline = time.monotonic() + 30
                while not line.startswith("BUTTON"):
                    assert time.monotonic() < deadline, "client did not report its title bar"
                    line = client.stdout.readline()
                bx, by = map(float, line.split()[1:])
                view = next(v for v in ipc.call("window-rules/list-views") if v.get("role") == "toplevel")

                def pointer_events(action, wait):
                    mark = wire.stat().st_size
                    action()
                    time.sleep(wait)
                    return re.findall(r"wl_pointer#\d+\.(enter|leave|motion)", wire.read_text()[mark:])

                ipc.call("stipc/move_cursor", {"x": bx, "y": by})
                time.sleep(.5)
                events = pointer_events(lambda: (
                    ipc.call("stipc/feed_button", {"combo": "BTN_LEFT", "mode": "press"}),
                    ipc.call("stipc/feed_button", {"combo": "BTN_LEFT", "mode": "release"})), 1.5)
                geometry = next(v for v in ipc.call("window-rules/list-views") if v["id"] == view["id"])["geometry"]
                assert geometry["width"] < 2560 / scale, f"window not restored: {geometry}"
                assert events == ["leave"], f"unmaximize away from the pointer sent {events}"

                ipc.call("stipc/move_cursor", {"x": geometry["x"] + geometry["width"] / 2,
                                               "y": geometry["y"] + geometry["height"] / 2})
                time.sleep(.5)
                events = pointer_events(lambda: ipc.call("wfde/minimize", {"id": view["id"]}), 1.0)
                assert events == ["leave"], f"minimize under the pointer sent {events}"
                assert compositor.poll() is None, "Wayfire crashed"
            except Exception:
                print(log_path.read_text()[-3000:])
                raise
            finally:
                if client:
                    client.kill()
                compositor.terminate()
                compositor.wait(timeout=5)


def main():
    for scale in (1.0, 1.5):
        run(scale)
        print(f"PASS kinetic at {scale:g}x: unmaximize and minimize send one pointer leave, no animated hover")


if __name__ == "__main__":
    main()
