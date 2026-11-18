"""Disposable end-to-end trace capture; never attaches to the desktop session.

python tests/event_trace_headless.py [wfde-build] [patched-wayfire-binary]
"""
import json
import os
from pathlib import Path
import stat
import shlex
import subprocess
import sys
import tempfile

from view_picker import IPC, ROOT, until

BUILD = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else ROOT / "build"
CORE = ROOT / "packaging/arch-wayfire/src"
WAYFIRE = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 else CORE / "build/src/wayfire"

CLIENT = """
import gi
gi.require_version('Gtk', '4.0')
from gi.repository import Gtk
app = Gtk.Application(application_id='org.wfde.TraceFixture')
def activate(app):
    window = Gtk.ApplicationWindow(application=app, default_width=300, default_height=200)
    area = Gtk.DrawingArea()
    area.set_draw_func(lambda area, cr, width, height: (cr.set_source_rgb(0.2, 0.3, 0.4), cr.paint()))
    area.add_tick_callback(lambda area, clock: (area.queue_draw() or True))
    window.set_child(area)
    window.present()
app.connect('activate', activate)
app.run([])
"""


def main():
    with tempfile.TemporaryDirectory(prefix="wfde-event-trace-") as directory:
        tmp = Path(directory)
        runtime = tmp / "runtime"
        runtime.mkdir(mode=0o700)
        desktop = tmp / "share/applications/org.wfde.TraceFixture.desktop"
        desktop.parent.mkdir(parents=True)
        desktop.write_text("[Desktop Entry]\nType=Application\nName=Trace fixture application\nExec=true\n")
        config = tmp / "wayfire.ini"
        config.write_text("[core]\nplugins = ipc ipc-rules wfde\nxwayland = false\n"
                          "compositor_render_budget = 1.25\nclient_render_budget = 3.75\n"
                          "[output:HEADLESS-1]\nmode = 800x600@60000\n")
        env = {**os.environ, "XDG_RUNTIME_DIR": str(runtime), "XDG_DATA_HOME": str(tmp / "share"),
               "WAYFIRE_PLUGIN_PATH": str(BUILD / "plugin"),
               "WAYFIRE_PLUGIN_XML_PATH": f"{ROOT / 'plugin/metadata'}:{CORE / 'wayfire-0.11.0/metadata'}",
               "WLR_BACKENDS": "headless", "WLR_HEADLESS_OUTPUTS": "1",
               "WLR_RENDERER": "pixman", "WLR_LIBINPUT_NO_DEVICES": "1",
               "WLR_NO_HARDWARE_CURSORS": "1"}
        for key in ("WAYLAND_DISPLAY", "WAYFIRE_SOCKET", "DISPLAY", "WAYFIRE_CONFIG_FILE"):
            env.pop(key, None)
        client = None
        with (tmp / "wayfire.log").open("w") as log:
            compositor = subprocess.Popen([str(WAYFIRE), "-c", str(config)], env=env, stdout=log, stderr=log)
            try:
                ipc = IPC(until(lambda: next(iter(runtime.glob("wayfire-*.socket")), None)))
                for name, value in (("compositor_render_budget", 1.25), ("client_render_budget", 3.75)):
                    option = ipc.call("wayfire/get-config-option", {"option": f"core/{name}"})
                    assert float(option["value"]) == value, option
                reply = ipc.call("wfde/trace-events", {"action": "start", "max_events": 20000})
                assert reply.get("result") == "ok" and reply["cursor_tracing"], reply
                display = until(lambda: next((p.name for p in runtime.glob("wayland-*")
                                              if not p.name.endswith(".lock")), None))
                client = subprocess.Popen([sys.executable, "-c", CLIENT],
                                          env={**env, "WAYLAND_DISPLAY": display, "GSK_RENDERER": "cairo"},
                                          stdout=log, stderr=log)
                until(lambda: ipc.call("wfde/trace-events", {"action": "status"}).get("events", 0) > 100)
                protocol = CORE / "wayfire-0.11.0/subprojects/wlroots/protocol/wlr-virtual-pointer-unstable-v1.xml"
                for mode, filename in (("client-header", "virtual-pointer-client-protocol.h"),
                                       ("private-code", "virtual-pointer.c")):
                    subprocess.run(["wayland-scanner", mode, str(protocol), str(tmp / filename)], check=True)
                flags = shlex.split(subprocess.check_output(
                    ["pkg-config", "--cflags", "--libs", "wayland-client"], text=True))
                pointer = tmp / "cursor-client"
                subprocess.run(["cc", "-UNDEBUG", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                                str(ROOT / "tests/cursor_trace_client.c"), str(tmp / "virtual-pointer.c"),
                                *flags, "-o", str(pointer)], check=True)
                subprocess.run([str(pointer)], env={**env, "WAYLAND_DISPLAY": display}, check=True, timeout=10)
                created = ipc.call("wayfire/create-headless-output",  {"width": 640, "height": 480})
                assert created.get("result") == "ok", created
                ipc.call("wayfire/destroy-headless-output", {"output": created["output"]["name"]})
                path = tmp / "capture.json"
                reply = ipc.call("wfde/trace-events", {"action": "stop", "path": str(path)})
                assert reply.get("result") == "ok" and not reply["running"], reply
                trace = json.loads(path.read_text())
                names = {event["name"] for event in trace["traceEvents"]}
                required = {"frame_requested", "frame_callback_sent", "commit_received", "composition",
                            "render_pass_submit", "output_commit", "presented", "output_created", "output_destroyed",
                            "pointer_motion_received", "cursor_position_updated", "pointer_dispatch_complete",
                            "cursor_state_at_commit", "software_cursor_draw", "cursor_presentation_feedback"}
                assert required <= names, required - names
                assert any("Trace fixture application [org.wfde.TraceFixture]" in event.get("args", {}).get("name", "")
                           for event in trace["traceEvents"] if event["name"] == "process_name"), "Missing app ID label"
                assert any(name.startswith("scheduler:") for name in names), "Missing scheduler diagnostics"
                assert trace["metadata"]["cursor_tracing"] is True
                motions = [event for event in trace["traceEvents"] if event["name"] == "pointer_motion_received"]
                assert {event["args"]["absolute"] for event in motions} == {False, True}
                assert all(event["args"]["motion_id"] > 0 for event in motions)
                assert any(event["args"].get("software_cursor_visible") for event in trace["traceEvents"]
                           if event["name"] == "cursor_state_at_commit")
                assert trace["metadata"]["dropped_events"] == 0
                assert stat.S_IMODE(path.stat().st_mode) == 0o600
                for label, compositor_budget, client_budget, reason in (
                        ("early-clients", 1.25, -1, "scheduler: unknown-refresh"),
                        ("disabled", -1, 3.75, "scheduler: disabled")):
                    changed = ipc.call("wayfire/set-config-options", {
                        "core/compositor_render_budget": compositor_budget,
                        "core/client_render_budget": client_budget,
                        "workarounds/dynamic_repaint_delay": True})
                    assert changed.get("result") == "ok", changed
                    started = ipc.call("wfde/trace-events", {"action": "start", "max_events": 20000})
                    assert started.get("result") == "ok", started
                    until(lambda: ipc.call("wfde/trace-events", {"action": "status"}).get("events", 0) > 100)
                    extra = tmp / f"{label}.json"
                    stopped = ipc.call("wfde/trace-events", {"action": "stop", "path": str(extra)})
                    assert stopped.get("result") == "ok", stopped
                    extra_names = {event["name"] for event in json.loads(extra.read_text())["traceEvents"]}
                    assert {reason, "callbacks_sent", "composition"} <= extra_names, extra_names
                print(f"headless capture/export/hotplug and independent budget toggles passed: {reply['events']} events")
            except Exception:
                print((tmp / "wayfire.log").read_text()[-6000:])
                raise
            finally:
                if client:
                    client.terminate()
                    client.wait(timeout=5)
                compositor.terminate()
                compositor.wait(timeout=5)


if __name__ == "__main__":
    main()
