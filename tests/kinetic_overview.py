"""Private headless regression: python tests/kinetic_overview.py after Meson build.

Requires wayfire, foot, grim, Pillow and C++/pkg-config. No live session changes.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import time

from native_task_preview import IPC, until
from render_backend import BUILD, WAYFIRE, RENDERER, check_renderer

ROOT = Path(__file__).resolve().parents[1]


def main():
    with tempfile.TemporaryDirectory(prefix="wfde-kinetic-overview-") as directory:
        tmp = Path(directory)
        runtime = tmp / "runtime"
        runtime.mkdir(mode=0o700)
        flags = shlex.split(subprocess.check_output(
            ["pkg-config", "--cflags", "--libs", "wayfire"], text=True))
        subprocess.run(["c++", "-std=c++17", "-shared", "-fPIC", "-DWLR_USE_UNSTABLE",
                        "-DWAYFIRE_PLUGIN", str(ROOT / "tests/kinetic_overview_fixture.cpp"),
                        "-o", str(tmp / "libkinetic-overview-fixture.so"), *flags], check=True)
        config = tmp / "wayfire.ini"
        # Long linear channels make mid-animation assertions independent of frame rate.
        config.write_text("[core]\nplugins = ipc ipc-rules stipc place kinetic overview kinetic-overview-fixture\n"
                          "xwayland = false\nvwidth = 1\nvheight = 1\n"
                          "[overview]\ntoggle = <super> KEY_TAB\nduration = 600\ninclude_minimized = true\n"
                          "[kinetic]\nopen_duration = 0\nopen_fade_duration = 0\n"
                          "minimize_duration = 2000\nminimize_curve = linear\n"
                          "minimize_fade_duration = 2000\nminimize_fade_curve = linear\n"
                          "restore_duration = 2000\nrestore_curve = linear\n"
                          "restore_fade_duration = 2000\nrestore_fade_curve = linear\n")
        env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime), "XDG_CONFIG_HOME": str(tmp),
               "WAYFIRE_PLUGIN_PATH": str(tmp) + ":" + str(BUILD / "plugin"),
               "WAYFIRE_PLUGIN_XML_PATH": str(ROOT / "plugin/metadata"),
               "WLR_BACKENDS": "headless", "WLR_HEADLESS_OUTPUTS": "1",
               "WLR_RENDERER": RENDERER, "WLR_RENDERER_ALLOW_SOFTWARE": "1"}
        for name in ("WAYLAND_DISPLAY", "WAYFIRE_SOCKET", "DISPLAY"):
            env.pop(name, None)
        children = []
        ipc = None
        with (tmp / "wayfire.log").open("w") as log:
            compositor = subprocess.Popen([WAYFIRE, "-c", str(config)], env=env, stdout=log, stderr=log)
            try:
                ipc = IPC(until(lambda: next(iter(runtime.glob("wayfire-*.socket")), None)))
                check_renderer(compositor, tmp / "wayfire.log")
                env["WAYLAND_DISPLAY"] = next(p.name for p in runtime.glob("wayland-*") if p.suffix != ".lock")
                maps = Path(f"/proc/{compositor.pid}/maps").read_text().splitlines()
                for name in ("kinetic", "overview"):
                    assert {Path(line.split()[-1]).resolve() for line in maps
                            if line.endswith(f"/lib{name}.so")} == {(BUILD / f"plugin/lib{name}.so").resolve()}
                children.append(subprocess.Popen(
                    ["foot", "--config=/dev/null", "--title=Kinetic overview regression",
                     "--override=colors-dark.background=993333", "sh", "-c", "read line"],
                    env=env, stdout=log, stderr=log))
                view = until(lambda: next((v for v in ipc.call("window-rules/list-views")
                                           if v.get("title") == "Kinetic overview regression"), None))
                view_id = view["id"]

                def ok(method, data=None):
                    reply = ipc.call(method, data)
                    assert reply.get("result") == "ok", (method, reply)
                    return reply

                def state(minimized=None):
                    data = {"id": view_id}
                    if minimized is not None:
                        data["minimized"] = minimized
                    return ok("kinetic-test/inspect", data)

                def key(name, pressed):
                    ok("stipc/feed_key", {"key": name, "state": pressed})

                def tap(name):
                    key(name, True)
                    key(name, False)

                def enter():
                    key("KEY_LEFTMETA", True)
                    tap("KEY_TAB")
                    key("KEY_LEFTMETA", False)
                    assert state()["overview"]

                def image(name):
                    from PIL import Image
                    path = tmp / f"{name}.png"
                    subprocess.run(["grim", str(path)], env=env, check=True, timeout=5, stderr=log)
                    return Image.open(path).convert("RGB").tobytes()

                def suppressed(minimized):
                    s = state(minimized)
                    assert s["overview"] and s["minimized"] == minimized and not s["transform"], s
                    time.sleep(.1)
                    s = state()
                    assert not s["transform"] and s["enabled"], s

                def outside_cycle():
                    normal = image("normal")
                    for minimized in (True, False):
                        state(minimized)
                        time.sleep(.2)
                        s = state()
                        assert not s["overview"] and s["minimized"] == minimized and s["transform"], s
                        assert 0 < s["alpha"] < 1 and s["scale"] < 1 and s["dy"] != 0, s
                        assert image("moving") != normal, "animation did not change rendered pixels"
                        until(lambda: not state()["transform"])
                        assert state()["enabled"] == (not minimized)
                    assert image("restored") == normal, "restore did not return normal rendered contents"

                time.sleep(.4)
                outside_cycle()
                print("PASS outside overview: minimize/restore state, motion, fade and rendered pixels")
                enter()
                suppressed(True)  # Opening lifetime.
                suppressed(False)
                time.sleep(.7)
                stable = image("overview")
                suppressed(True)
                suppressed(False)
                assert image("overview-restored") == stable, "suppressed animations changed overview contents"
                tap("KEY_ESC")
                assert state()["overview"], "overview released activation before closing transition"
                suppressed(True)  # Closing lifetime.
                suppressed(False)
                until(lambda: not state()["overview"])
                outside_cycle()
                print("PASS opening/active/closing inhibition; normal animations resume after exit")

                # Entering overview retires either already-running channel before its next frame.
                for minimized in (True, False):
                    state(minimized)
                    time.sleep(.2)
                    assert state()["transform"]
                    enter()
                    until(lambda: not state()["transform"])
                    assert state()["minimized"] == minimized
                    time.sleep(.7)
                    assert state()["enabled"]
                    if minimized:
                        # One window: keyboard selection restores it during overview's exit.
                        tap("KEY_RIGHT")
                        tap("KEY_ENTER")
                        s = state()
                        assert s["overview"] and not s["minimized"] and not s["transform"], s
                    else:
                        tap("KEY_ESC")
                    until(lambda: not state()["overview"])
                    assert not state()["transform"] and state()["enabled"]
                    if minimized:
                        # Prepare a minimized window for the running-restore case.
                        state(True)
                        until(lambda: not state()["transform"])
                print("PASS running minimize/restore retired on entry; minimized selection restores on exit")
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
