"""Disposable headless Wayfire test for wfde/pick-view. Never connects to an existing session.

Run after `meson compile -C build`: python tests/view_picker.py [build-dir]
Requires wayfire (with stipc) and foot.
"""
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "build"


def until(check, timeout=8):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = check()
        if value:
            return value
        time.sleep(.03)
    raise AssertionError("headless compositor did not reach expected state")


class IPC:
    def __init__(self, path):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.settimeout(3)
        self.sock.connect(str(path))

    def send(self, method, data=None):
        body = json.dumps(dict(method=method, data=data or {})).encode()
        self.sock.sendall(struct.pack("<I", len(body)) + body)

    def read(self):
        def exact(n):
            buf = b""
            while len(buf) < n:
                chunk = self.sock.recv(n - len(buf))
                if not chunk:
                    raise ConnectionError("closed")
                buf += chunk
            return buf
        (n,) = struct.unpack("<I", exact(4))
        return json.loads(exact(n))

    def call(self, method, data=None):
        self.send(method, data)
        return self.read()

    def close(self):
        self.sock.close()


def main():
    with tempfile.TemporaryDirectory(prefix="wfde-view-picker-") as directory:
        tmp = Path(directory)
        runtime = tmp / "runtime"
        runtime.mkdir(mode=0o700)
        config = tmp / "wayfire.ini"
        config.write_text("[core]\nplugins = ipc ipc-rules stipc wfde place\nxwayland = false\n")
        env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime),
               "WAYFIRE_PLUGIN_PATH": str(BUILD / "plugin"),
               "WAYFIRE_PLUGIN_XML_PATH": str(ROOT / "plugin/metadata"),
               "WLR_BACKENDS": "headless", "WLR_HEADLESS_OUTPUTS": "1",
               "WLR_RENDERER": "pixman", "WLR_LIBINPUT_NO_DEVICES": "1"}
        for key in ("WAYLAND_DISPLAY", "WAYFIRE_SOCKET", "DISPLAY"):
            env.pop(key, None)
        children = []
        log_path = tmp / "wayfire.log"
        with log_path.open("w") as log:
            compositor = subprocess.Popen(["wayfire", "-c", str(config)], env=env, stdout=log, stderr=log)
            try:
                path = until(lambda: next(iter(runtime.glob("wayfire-*.socket")), None))
                ipc = IPC(path)
                env["WAYLAND_DISPLAY"] = next(p.name for p in runtime.glob("wayland-*") if p.suffix != ".lock")
                recorded = tmp / "pointer-input"
                recorded.touch()
                # Mouse reporting on: any click that reaches the terminal is written to the file.
                children.append(subprocess.Popen(
                    ["foot", "--config=/dev/null", "--app-id=picker-target", "--title=Picker target",
                     "sh", "-c", "printf '\\033[?1000h\\033[?1006h'; stty raw -echo; cat > \"$1\"",
                     "sh", str(recorded)], env=env, stdout=log, stderr=log))
                view = until(lambda: next((v for v in ipc.call("window-rules/list-views")
                                           if v.get("app-id") == "picker-target" and v.get("mapped")), None))
                g = view["geometry"]
                cx, cy = g["x"] + g["width"] // 2, g["y"] + g["height"] // 2

                events = IPC(path)
                assert events.call("window-rules/events/watch", {"events": ["wfde-pick#"]}).get("result") == "ok"

                def event():
                    return events.read()

                def ok(reply):
                    assert reply.get("result") == "ok", reply

                def click(button="BTN_LEFT"):
                    ipc.call("stipc/move_cursor", dict(x=cx, y=cy))
                    ipc.call("stipc/feed_button", dict(combo=button, mode="press"))
                    ipc.call("stipc/feed_button", dict(combo=button, mode="release"))

                owner = IPC(path)
                ok(owner.call("wfde/pick-view", {"action": "start", "token": 7}))
                assert "error" in IPC(path).call("wfde/pick-view", {"action": "start", "token": 8})
                click()
                picked = event()
                assert picked == {"event": "wfde-pick#", "token": 7, "cancelled": False, "id": view["id"],
                                  "app-id": "picker-target", "title": "Picker target"}, picked
                time.sleep(.3)
                assert recorded.read_bytes() == b"", "pick click reached the window"
                print("left click picks the window under the pointer; the click does not reach it")

                ok(owner.call("wfde/pick-view", {"action": "start", "token": 9}))
                ipc.call("stipc/feed_key", {"key": "KEY_ESC", "state": True})
                ipc.call("stipc/feed_key", {"key": "KEY_ESC", "state": False})
                assert event() == {"event": "wfde-pick#", "token": 9, "cancelled": True}
                print("Escape cancels")

                ok(owner.call("wfde/pick-view", {"action": "start", "token": 10}))
                click("BTN_RIGHT")
                assert event() == {"event": "wfde-pick#", "token": 10, "cancelled": True}
                time.sleep(.3)
                assert recorded.read_bytes() == b"", "cancel click reached the window"
                print("right click cancels")

                ok(owner.call("wfde/pick-view", {"action": "start", "token": 11}))
                ok(IPC(path).call("wfde/pick-view", {"action": "cancel"}))  # not the owner: ignored
                owner.close()
                assert event() == {"event": "wfde-pick#", "token": 11, "cancelled": True}
                print("closing the owning connection cancels; other clients cannot cancel")

                second = IPC(path)
                ok(second.call("wfde/pick-view", {"action": "start", "token": 12}))
                ok(second.call("wfde/pick-view", {"action": "cancel"}))
                assert event() == {"event": "wfde-pick#", "token": 12, "cancelled": True}
                click()
                time.sleep(.3)
                assert recorded.read_bytes() != b"", "input not restored after the pick"
                print("normal input works again afterwards")
            except Exception:
                print(log_path.read_text()[-4000:])
                raise
            finally:
                for child in children:
                    child.kill()
                compositor.terminate()
                compositor.wait(timeout=5)


if __name__ == "__main__":
    main()
