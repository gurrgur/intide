"""Headless splash regression and screenshot: python tests/wfde_splash.py [output.png].

Requires wayfire, grim, Pillow, GTK4 and Gtk4LayerShell. Uses no live session.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from PIL import Image, ImageChops

from native_task_preview import until

ROOT = Path(__file__).resolve().parents[1]
SHELL_SURFACE = r'''
import gi
import sys

gi.require_version("Gtk", "4.0")
gi.require_version("Gtk4LayerShell", "1.0")
from gi.repository import Gtk, GLib, Gtk4LayerShell as Layer

name = sys.argv[1]
window = Gtk.Window()
Layer.init_for_window(window)
Layer.set_namespace(window, "wfde-" + name)
desktop = name == "desktop"
Layer.set_layer(window, Layer.Layer.BACKGROUND if desktop else Layer.Layer.TOP)
for edge in (Layer.Edge.LEFT, Layer.Edge.RIGHT, Layer.Edge.BOTTOM):
    Layer.set_anchor(window, edge, True)
Layer.set_anchor(window, Layer.Edge.TOP, desktop)
window.set_default_size(1, 48)
css = Gtk.CssProvider()
css.load_from_string("window { background: " + ("#205080" if desktop else "#cc6622") + "; }")
Gtk.StyleContext.add_provider_for_display(window.get_display(), css, 800)
window.present()
GLib.MainLoop().run()
'''


def run(screenshot, start_shell):
    with tempfile.TemporaryDirectory(prefix="wfde-splash-") as directory:
        tmp = Path(directory)
        runtime = tmp / "runtime"
        runtime.mkdir(mode=0o700)
        config = tmp / "wayfire.ini"
        config.write_text("[core]\nplugins = wfde-splash\nxwayland = false\n"
                          "background_color = \\#666666FF\n")
        env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime), "XDG_CONFIG_HOME": str(tmp),
               "WAYFIRE_PLUGIN_PATH": str(ROOT / "build/plugin"),
               "WAYFIRE_PLUGIN_XML_PATH": str(ROOT / "plugin/metadata"),
               "WLR_BACKENDS": "headless", "WLR_HEADLESS_OUTPUTS": "1",
               "WLR_RENDERER": "gles2", "WLR_RENDERER_ALLOW_SOFTWARE": "1"}
        for key in ("WAYLAND_DISPLAY", "WAYFIRE_SOCKET", "DISPLAY"):
            env.pop(key, None)
        with (tmp / "wayfire.log").open("w+") as log:
            processes = [subprocess.Popen(["wayfire", "-c", str(config)], env=env, stdout=log, stderr=log)]
            try:
                socket = until(lambda: next((p for p in runtime.glob("wayland-*") if p.is_socket()), None))
                env["WAYLAND_DISPLAY"] = socket.name

                def capture():
                    path = tmp / "frame.png"
                    subprocess.run(["grim", str(path)], env=env, check=True, stderr=log, timeout=5)
                    with Image.open(path) as image:
                        return image.convert("RGB")

                def splash_frame():
                    image = capture()
                    if image.getpixel((0, 0)) == (17, 22, 34):
                        return image

                first = until(splash_frame)
                x, y = first.width // 2, first.height // 2
                tile = (x - 80, y - 80, x + 80, y + 80)
                blank = Image.new("RGB", (160, 160), (17, 22, 34))

                def has_spinner(frame):
                    return ImageChops.difference(frame.crop(tile), blank).getbbox() is not None

                time.sleep(.2)
                spinning = splash_frame()
                assert spinning and has_spinner(spinning), "spinner missing"
                time.sleep(.08)
                later = splash_frame()
                assert later and has_spinner(later), "spinner disappeared"
                assert spinning.crop(tile).tobytes() != later.crop(tile).tobytes(), "spinner is static"
                if screenshot:
                    spinning.save(screenshot)

                if start_shell:
                    for name in ("desktop", "taskbar"):
                        processes.append(subprocess.Popen([sys.executable, "-c", SHELL_SURFACE, name],
                                                          env={**env, "LD_PRELOAD": "libgtk4-layer-shell.so.0"},
                                                          stdout=log, stderr=log))
                        if name == "desktop":
                            # Desktop alone must not dismiss the splash.
                            time.sleep(.4)
                            assert splash_frame(), "splash dismissed before taskbar mapped"

                    # Complete the reveal well before the independent 5 s safety timeout.
                    deadline = time.monotonic() + 2
                    blended = False
                    while True:
                        frame = capture()
                        corner = frame.getpixel((0, 0))
                        if corner == (32, 80, 128) and frame.getpixel((x, frame.height - 20)) == (204, 102, 34):
                            break
                        blended |= 22 < corner[1] < 80
                        assert time.monotonic() < deadline, "desktop and taskbar did not dismiss the splash"
                    assert blended, "splash disappeared without fading into the desktop"
                else:
                    until(lambda: capture().getpixel((0, 0)) == (102, 102, 102))
            except BaseException:
                log.seek(0)
                print(log.read()[-10000:])
                raise
            finally:
                for process in reversed(processes):
                    if process.poll() is None:
                        process.terminate()
                    process.wait(timeout=5)


if __name__ == "__main__":
    run(sys.argv[1] if len(sys.argv) > 1 else None, start_shell=True)
    run(None, start_shell=False)
    print("PASS animated spinner, desktop crossfade after both surfaces map, and timeout fallback")
