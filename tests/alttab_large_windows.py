"""Disposable headless Wayfire test: Alt+Tab with large windows (GLES renderer).

Run after `meson compile -C build`: python tests/alttab_large_windows.py [build-dir]
Requires wayfire (with stipc), foot and Mesa's software GLES renderer (llvmpipe).

Thumbnails of large windows are shrunk in several halving steps. A step's buffer
used to live in a std::vector that could reallocate while the previous buffer was
still the source of the next copy: Wayfire logged "Failed to get source texture
for auxilliary_buffer_t copy!" and, on real GPUs, crashed.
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


def key(ipc, name, state):
    ipc.call("stipc/feed_key", {"key": name, "state": state})


def run(scale):
    ini = (ROOT / "data/wayfire.ini").read_text()
    ini = re.sub(r"@[a-z_]+@", "/nonexistent", ini)
    ini = re.sub(r"(?m)^plugins = (.*)$", lambda m: "plugins = " + m.group(1).replace("autostart ", "") + " stipc",
                 ini)
    ini += f"\n[output:HEADLESS-1]\nmode = 3840x2160@60000\nscale = {scale}\n"
    with tempfile.TemporaryDirectory(prefix="wfde-alttab-") as directory:
        tmp = Path(directory)
        runtime = tmp / "runtime"
        runtime.mkdir(mode=0o700)
        (tmp / "wayfire.ini").write_text(ini)
        env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime),
               "WAYFIRE_PLUGIN_PATH": str(BUILD / "plugin"),
               "WAYFIRE_PLUGIN_XML_PATH": str(ROOT / "plugin/metadata"),
               "WLR_BACKENDS": "headless", "WLR_HEADLESS_OUTPUTS": "1",
               "WLR_RENDERER": "gles2", "WLR_RENDERER_ALLOW_SOFTWARE": "1", "WLR_LIBINPUT_NO_DEVICES": "1"}
        for name in ("WAYLAND_DISPLAY", "WAYFIRE_SOCKET", "DISPLAY"):
            env.pop(name, None)
        log_path = tmp / "wayfire.log"
        children = []
        with log_path.open("w") as log:
            compositor = subprocess.Popen(["wayfire", "-c", str(tmp / "wayfire.ini")], env=env,
                                          stdout=log, stderr=log)
            try:
                ipc = IPC(until(lambda: next(iter(runtime.glob("wayfire-*.socket")), None)))
                env["WAYLAND_DISPLAY"] = next(p.name for p in runtime.glob("wayland-*") if p.suffix != ".lock")
                for i in range(3):
                    children.append(subprocess.Popen(["foot", "--config=/dev/null", f"--title=w{i}", "sleep", "60"],
                                                     env=env, stdout=log, stderr=log))
                views = until(lambda: (v if len(v) >= 3 else None) if (v := [
                    x for x in ipc.call("window-rules/list-views")
                    if x.get("role") == "toplevel" and x.get("mapped")]) else None, timeout=30)
                for v in views:  # large windows: several halving steps per thumbnail
                    ipc.call("wfde/activate", {"id": v["id"]})
                    key(ipc, "KEY_LEFTMETA", True)
                    key(ipc, "KEY_UP", True)
                    key(ipc, "KEY_UP", False)
                    key(ipc, "KEY_LEFTMETA", False)
                    time.sleep(.5)
                for rounds in range(1, 5):
                    key(ipc, "KEY_LEFTALT", True)
                    for _ in range(rounds):
                        key(ipc, "KEY_TAB", True)
                        key(ipc, "KEY_TAB", False)
                        time.sleep(.3)
                    time.sleep(.4)
                    key(ipc, "KEY_LEFTALT", False)
                    time.sleep(.4)
                    assert compositor.poll() is None, "Wayfire crashed during Alt+Tab"
                text = log_path.read_text()
                assert "Failed to get source texture" not in text, "thumbnail copied from an invalid buffer"
            except Exception:
                print(log_path.read_text()[-3000:])
                raise
            finally:
                for child in children:
                    child.kill()
                compositor.terminate()
                compositor.wait(timeout=5)


def main():
    for scale in (1.0, 1.5):
        run(scale)
        print(f"Alt+Tab with maximized 4K windows at {scale:g}x: no crash, thumbnails copied from valid buffers")


if __name__ == "__main__":
    main()
