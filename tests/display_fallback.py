"""Disposable headless Wayfire test: a session never stays without an enabled display.

Run after `meson compile -C build`: python tests/display_fallback.py [build-dir]
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from view_picker import IPC, ROOT, until  # noqa: E402

BUILD = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "build"


def run(plugins, scenario, prepare=None):
    with tempfile.TemporaryDirectory(prefix="wfde-fallback-") as directory:
        tmp = Path(directory)
        runtime = tmp / "runtime"
        runtime.mkdir(mode=0o700)
        config = tmp / "wayfire.ini"
        # The docked profile: the first display (think laptop panel) is off.
        config.write_text(f"[core]\nplugins = {plugins}\nxwayland = false\n"
                          "[output:HEADLESS-1]\nmode = off\n")
        if prepare is not None:
            prepare(config)
        env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime), "WAYFIRE_CONFIG_FILE": str(config),
               "WAYFIRE_PLUGIN_PATH": str(BUILD / "plugin"),
               "WAYFIRE_PLUGIN_XML_PATH": str(ROOT / "plugin/metadata"),
               "WLR_BACKENDS": "headless", "WLR_HEADLESS_OUTPUTS": "1",
               "WLR_RENDERER": "pixman", "WLR_LIBINPUT_NO_DEVICES": "1"}
        for key in ("WAYLAND_DISPLAY", "WAYFIRE_SOCKET", "DISPLAY"):
            env.pop(key, None)
        log_path = tmp / "wayfire.log"
        with log_path.open("w") as log:
            compositor = subprocess.Popen(["wayfire", "-c", str(config)], env=env, stdout=log, stderr=log)
            try:
                ipc = IPC(until(lambda: next(iter(runtime.glob("wayfire-*.socket")), None)))
                scenario(ipc)
            except Exception:
                print(log_path.read_text()[-3000:])
                raise
            finally:
                compositor.terminate()
                compositor.wait(timeout=5)


def enabled(ipc):
    # Wayfire shows an invisible placeholder (NOOP-1) when every display is off.
    return sorted(o["name"] for o in ipc.call("window-rules/list-outputs") if not o["name"].startswith("NOOP"))


def settle(ipc, expected):
    try:
        return until(lambda: enabled(ipc) == expected or None, timeout=3)
    except AssertionError:
        raise AssertionError(f"enabled outputs {enabled(ipc)}, expected {expected}")


def without_wfde(ipc):
    time.sleep(1)
    assert enabled(ipc) == [], "the test setup should reproduce a session without displays"


def with_wfde(ipc):
    settle(ipc, ["HEADLESS-1"])
    print("login with every connected display off: the first display is turned on")
    second = ipc.call("wayfire/create-headless-output", {"width": 800, "height": 600})
    assert second.get("result") == "ok", second
    name = second["output"]["name"]
    # Docking: the saved profile applies again (first display off, the new one on).
    settle(ipc, [name])
    print("connecting another display restores the saved layout")
    ipc.call("wayfire/destroy-headless-output", {"output": name})
    settle(ipc, ["HEADLESS-1"])
    print("disconnecting the only enabled display turns the other one back on")


if __name__ == "__main__":
    run("ipc ipc-rules", without_wfde)
    run("ipc ipc-rules wfde", with_wfde)
