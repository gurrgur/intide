#!/usr/bin/env python3
"""Drive the nested Wayfire for testing: synthetic input + screenshots.

  drive.py click X Y [BTN_LEFT|BTN_RIGHT|BTN_MIDDLE]
  drive.py move X Y
  drive.py key KEY_A [KEY_LEFTMETA ...]   (pressed together, released in reverse)
  drive.py shot FILE
  drive.py call METHOD [JSON]
"""
import glob
import json
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
sock = max(glob.glob(os.path.join(os.environ["XDG_RUNTIME_DIR"], "wayfire-wayland-*-.socket")), key=os.path.getmtime)
os.environ["WAYFIRE_SOCKET"] = sock
from wfde.common.ipc import Wayfire  # noqa: E402

ipc = Wayfire.get()
display = os.path.basename(sock).split("-")[2]
cmd, args = sys.argv[1], sys.argv[2:]
if cmd == "move":
    ipc.call("stipc/move_cursor", {"x": float(args[0]), "y": float(args[1])})
elif cmd == "click":
    ipc.call("stipc/move_cursor", {"x": float(args[0]), "y": float(args[1])})
    time.sleep(0.15)
    b = args[2] if len(args) > 2 else "BTN_LEFT"
    ipc.call("stipc/feed_button", {"combo": b, "mode": "press"})
    time.sleep(0.05)
    ipc.call("stipc/feed_button", {"combo": b, "mode": "release"})
elif cmd == "key":
    for k in args:
        ipc.call("stipc/feed_key", {"key": k, "state": True})
        time.sleep(0.03)
    for k in reversed(args):
        ipc.call("stipc/feed_key", {"key": k, "state": False})
        time.sleep(0.03)
elif cmd == "type":
    for ch in args[0]:
        k = "KEY_SPACE" if ch == " " else f"KEY_{ch.upper()}"
        ipc.call("stipc/feed_key", {"key": k, "state": True})
        ipc.call("stipc/feed_key", {"key": k, "state": False})
        time.sleep(0.03)
elif cmd == "shot":
    time.sleep(0.4)
    subprocess.run(["grim", args[0]], env=dict(os.environ, WAYLAND_DISPLAY=f"wayland-{display}"), check=True)
elif cmd == "call":
    print(json.dumps(ipc.call(args[0], json.loads(args[1]) if len(args) > 1 else {}), indent=1))
