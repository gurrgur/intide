"""Start a private headless compositor and run actual taskbar pointer checks.

python tests/run_windowlist_labwc.py --compositor /path/to/labwc --pointer /path/to/pointer
Pointer is built from packaging/arch-labwc/smoke-pointer.c; no live socket/input used.
"""
import argparse
import ctypes.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--compositor", required=True, type=Path)
parser.add_argument("--pointer", required=True, type=Path)
args = parser.parse_args()
with tempfile.TemporaryDirectory(prefix="wfde-windowlist-") as tmp:
    root = Path(tmp)
    config, runtime = root / "config", root / "runtime"
    config.mkdir()
    runtime.mkdir(mode=0o700)
    for name in ("autostart", "shutdown", "environment"):
        (config / name).write_text("")
    (config / "rc.xml").write_text("<labwc_config/>")
    env = {k: v for k, v in os.environ.items()
           if k not in ("DISPLAY", "WAYLAND_DISPLAY", "DBUS_SESSION_BUS_ADDRESS", "LD_PRELOAD")}
    env.update(XDG_RUNTIME_DIR=str(runtime), XDG_CONFIG_HOME=str(config),
               WLR_BACKENDS="headless", WLR_HEADLESS_OUTPUTS="1", WLR_RENDERER="pixman",
               LIBSEAT_BACKEND="noop", GDK_BACKEND="wayland", GSK_RENDERER="cairo",
               WFDE_TEST_POINTER=str(args.pointer.resolve()))
    # Match bin/wfde-shell's required load order, without modifying system config.
    env["LD_PRELOAD"] = ctypes.util.find_library("gtk4-layer-shell") or "libgtk4-layer-shell.so.0"
    with (root / "compositor.log").open("w") as log:
        compositor = subprocess.Popen([str(args.compositor.resolve()), "-C", str(config)],
                                      env=env, stdout=log, stderr=log)
        try:
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline:
                sockets = [p for p in runtime.glob("wayland-*") if p.is_socket()]
                if sockets:
                    break
                if compositor.poll() is not None:
                    raise RuntimeError((root / "compositor.log").read_text())
                time.sleep(.03)
            else:
                raise TimeoutError("headless compositor did not create socket")
            env["WAYLAND_DISPLAY"] = sockets[0].name
            subprocess.run([sys.executable, str(Path(__file__).with_name("windowlist_labwc.py"))],
                           env=env, check=True, timeout=30)
        finally:
            compositor.terminate()
            try:
                compositor.wait(timeout=5)
            except subprocess.TimeoutExpired:
                compositor.kill()
                compositor.wait()
