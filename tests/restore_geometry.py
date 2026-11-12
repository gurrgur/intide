"""Disposable maximize/restore geometry regression: python tests/restore_geometry.py [--build-dir DIR].

1. A slow client (acks configures late and keeps committing frames at its old size, like
   Chrome with a heavy page) is maximized after a top-left resize. It must end up filling
   the workarea, not at its old size in the bottom-right corner. Needs Wayfire with
   packaging/patches/wayfire/0002 (wayfire-wfde 0.11.0-2, Ubuntu 0.11.0-0wfde3).
2. If Chromium is installed: restoring it from maximized (keyboard and title bar drag)
   keeps its size; it used to lose its 2x10 px resize border on every restore.

Never connects to the desktop or writes user configuration.
Requires wayfire, wayland-scanner, a C compiler and wayland-client development files.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

from native_task_preview import IPC

ROOT = Path(__file__).resolve().parents[1]


def until(check, timeout=30):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = check()
        if value:
            return value
        time.sleep(.05)
    raise TimeoutError("condition not met")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="wfde-restore-") as directory:
        tmp = Path(directory)
        runtime = tmp / "runtime"
        runtime.mkdir(mode=0o700)
        protocol = "/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml"
        subprocess.run(["wayland-scanner", "client-header", protocol, str(tmp / "xdg-shell.h")], check=True)
        subprocess.run(["wayland-scanner", "private-code", protocol, str(tmp / "xdg-shell.c")], check=True)
        subprocess.run(["cc", "-O1", "-I", str(tmp), str(ROOT / "tests/slow_configure_client.c"),
                        str(tmp / "xdg-shell.c"), "-o", str(tmp / "slow"), "-lwayland-client"], check=True)
        # wfde's own GTK styling for Chromium (square frame, no shadow), as in a session.
        for version, sheets in (("gtk-4.0", ("gtk4-session.css", "chromium.css")),
                                ("gtk-3.0", ("gtk3-session.css", "chromium.css"))):
            (tmp / version).mkdir()
            (tmp / version / "gtk.css").write_text(
                "".join(f'@import url("{(ROOT / "data" / s).as_uri()}");\n' for s in sheets))
        config = tmp / "wayfire.ini"
        config.write_text(
            "[core]\nplugins = ipc ipc-rules stipc wfde wm-actions resize grid snapping windeco kinetic\n"
            "xwayland = false\npreferred_decoration_mode = server\n"
            "[grid]\ntype = none\nslot_c = <super> KEY_UP\nrestore = <super> KEY_DOWN\n"
            "[resize]\nactivate = <super> BTN_RIGHT\n"
            '[windeco]\nstyle = win11\noutline_views = app_id is "chromium" | app_id is "slow-client"\n'
            "[output:HEADLESS-1]\nmode = 2560x1440\nscale = 1\n")
        env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime), "XDG_CONFIG_HOME": str(tmp), "HOME": str(tmp),
               "WAYFIRE_PLUGIN_PATH": str(args.build_dir / "plugin"),
               "WAYFIRE_PLUGIN_XML_PATH": str(ROOT / "plugin/metadata"),
               "WLR_BACKENDS": "headless", "WLR_HEADLESS_OUTPUTS": "1", "WLR_RENDERER": "pixman",
               "GNOME_DESKTOP_SESSION_ID": "this-is-deprecated", "XDG_CURRENT_DESKTOP": "wfde",
               "GSETTINGS_BACKEND": "memory"}
        for key in ("WAYLAND_DISPLAY", "WAYFIRE_SOCKET", "DISPLAY", "DBUS_SESSION_BUS_ADDRESS"):
            env.pop(key, None)
        children = []
        with (tmp / "wayfire.log").open("w") as log:
            compositor = subprocess.Popen(["wayfire", "-c", str(config)], env=env, stdout=log, stderr=log)
            try:
                ipc = IPC(until(lambda: next(iter(runtime.glob("wayfire-*.socket")), None)))
                env["WAYLAND_DISPLAY"] = next(p.name for p in runtime.glob("wayland-*") if p.suffix != ".lock")
                area = ipc.call("window-rules/list-outputs")[0]["workarea"]
                call = ipc.call

                def key(name):
                    call("stipc/feed_key", dict(key="KEY_LEFTMETA", state=True))
                    call("stipc/feed_key", dict(key=name, state=True))
                    call("stipc/feed_key", dict(key=name, state=False))
                    call("stipc/feed_key", dict(key="KEY_LEFTMETA", state=False))

                def drag(x0, y0, x1, y1, combo="BTN_LEFT", steps=25):
                    call("stipc/move_cursor", dict(x=int(x0), y=int(y0)))
                    time.sleep(.05)
                    call("stipc/feed_button", dict(combo=combo, mode="press"))
                    time.sleep(.05)
                    for i in range(1, steps + 1):
                        call("stipc/move_cursor", dict(x=int(x0 + (x1 - x0) * i / steps),
                                                       y=int(y0 + (y1 - y0) * i / steps)))
                        time.sleep(.01)
                    time.sleep(.05)
                    call("stipc/feed_button", dict(combo=combo, mode="release"))

                def view_of(**match):
                    return until(lambda: next((v for v in call("window-rules/list-views")
                                               if v.get("mapped") and all(v.get(k) == x for k, x in match.items())),
                                              None))

                def info(view_id):
                    return next(v for v in call("window-rules/list-views") if v["id"] == view_id)

                def size(geometry):
                    return int(geometry["width"]), int(geometry["height"])

                # 1. Slow client maximize.
                delay = 400
                children.append(subprocess.Popen([str(tmp / "slow")], env={**env, "DELAY_MS": str(delay)},
                                                 stdout=log, stderr=log))
                slow = view_of(title="Slow client")["id"]
                time.sleep(.5)
                call("window-rules/configure-view", {"id": slow, "geometry": dict(x=400, y=300, width=1000, height=700)})
                time.sleep(delay / 1000 + .6)
                start = info(slow)["geometry"]
                assert size(start) == (1000, 700), start
                # Resize from the top-left corner: Wayfire keeps the bottom-right gravity afterwards.
                call("stipc/feed_key", dict(key="KEY_LEFTMETA", state=True))
                drag(start["x"] + 40, start["y"] + 40, start["x"] - 10, start["y"] - 10, combo="BTN_RIGHT", steps=10)
                call("stipc/feed_key", dict(key="KEY_LEFTMETA", state=False))
                time.sleep(delay / 1000 + .6)
                normal = info(slow)["geometry"]
                for attempt in range(3):
                    key("KEY_UP")
                    deadline = time.monotonic() + 1.5
                    while time.monotonic() < deadline:
                        maximized = info(slow)
                        time.sleep(.05)
                    assert maximized["tiled-edges"] == 15, maximized
                    assert maximized["geometry"] == area, (attempt, maximized["geometry"], area)
                    key("KEY_DOWN")
                    time.sleep(delay / 1000 + .8)
                    restored = info(slow)["geometry"]
                    assert restored == normal, (attempt, normal, restored)
                print(f"PASS slow client (acks after {delay} ms) maximizes to the workarea and restores exactly",
                      flush=True)
                children.pop().kill()

                # 2. Chromium restore size.
                chromium = shutil.which("chromium") or shutil.which("chromium-browser")
                if not chromium:
                    print("SKIP Chromium restore size: chromium not installed", flush=True)
                    return
                profile = tmp / "chromium"
                (profile / "Default").mkdir(parents=True)
                (profile / "Default" / "Preferences").write_text('{"extensions":{"theme":{"system_theme":1}}}')
                children.append(subprocess.Popen(
                    [chromium, "--ozone-platform=wayland", f"--user-data-dir={profile}", "--no-first-run",
                     "--no-default-browser-check", "--disable-gpu", "--password-store=basic",
                     "--window-size=1000,700", "--window-position=300,200", "about:blank"],
                    env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
                browser = view_of(**{"app-id": "chromium"})["id"]
                time.sleep(3)
                normal = size(info(browser)["geometry"])
                for attempt in range(3):
                    key("KEY_UP")
                    time.sleep(1.2)
                    assert info(browser)["geometry"] == area, info(browser)
                    key("KEY_DOWN")
                    time.sleep(1.2)
                    assert size(info(browser)["geometry"]) == normal, ("keyboard", attempt, normal, info(browser))
                for attempt in range(3):
                    g = info(browser)["geometry"]
                    drag(g["x"] + g["width"] * .7, g["y"] + 12, area["width"] / 2, 2)
                    time.sleep(1.2)
                    g = info(browser)["geometry"]
                    assert g == area, ("drag maximize", attempt, g)
                    drag(g["x"] + g["width"] * .7, g["y"] + 12, area["width"] / 2, 500)
                    time.sleep(1.2)
                    assert size(info(browser)["geometry"]) == normal, ("drag", attempt, normal, info(browser))
                print(f"PASS Chromium keeps its {normal[0]}x{normal[1]} size over keyboard and title bar restores",
                      flush=True)
            finally:
                for child in children:
                    child.terminate()
                    try:
                        child.wait(10)
                    except subprocess.TimeoutExpired:
                        child.kill()
                compositor.terminate()
                compositor.wait(10)


if __name__ == "__main__":
    sys.exit(main())
