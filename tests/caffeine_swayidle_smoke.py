"""Real swayidle + private headless labwc + fake logind. No host bus or power commands.

Run: python3 tests/caffeine_swayidle_smoke.py
Requires installed labwc, swayidle, dbus-daemon and PyGObject; installs nothing.
"""
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))


MANAGER = "org.freedesktop.login1.Manager"
SESSION = "org.freedesktop.login1.Session"
ROOT = "/org/freedesktop/login1"
SESSION_PATH = ROOT + "/session/test"
XML = f'''<node><interface name="{MANAGER}">
<method name="GetSession"><arg type="s" direction="in"/><arg type="o" direction="out"/></method>
<method name="Inhibit"><arg type="s" direction="in"/><arg type="s" direction="in"/>
<arg type="s" direction="in"/><arg type="s" direction="in"/><arg type="h" direction="out"/></method>
<property name="BlockInhibited" type="s" access="read"/>
<method name="TestLock"/><method name="TestSleep"/><method name="TestDrop"/>
<signal name="PrepareForSleep"><arg type="b"/></signal>
</interface><interface name="{SESSION}"><signal name="Lock"/></interface></node>'''


def service():
    from gi.repository import Gio, GLib
    bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
    bus.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                  "RequestName", GLib.Variant("(su)", ("org.freedesktop.login1", 0)),
                  None, Gio.DBusCallFlags.NONE, 2000, None)
    held = {}

    def changed():
        bus.emit_signal(None, ROOT, "org.freedesktop.DBus.Properties", "PropertiesChanged",
                        GLib.Variant("(sa{sv}as)", (MANAGER, {
                            "BlockInhibited": GLib.Variant("s", "idle" if held else "")}, [])))

    def lost(fd, *_):
        held.pop(fd)
        os.close(fd)
        changed()
        return False

    def method(conn, sender, path, interface, name, params, invocation):
        if name == "GetSession":
            invocation.return_value(GLib.Variant("(o)", (SESSION_PATH,)))
            return
        if name == "Inhibit":
            what, who, why, mode = params.unpack()
            assert (what, mode) in (("idle", "block"), ("sleep", "delay")), params
            read, write = os.pipe()
            fds = Gio.UnixFDList.new()
            index = fds.append(write)
            if what == "idle":
                held[read] = GLib.io_add_watch(read, GLib.IO_HUP | GLib.IO_ERR, lost)
                changed()
            else:
                os.close(read)  # Harmless delay token, no actual sleeping.
            invocation.return_value_with_unix_fd_list(GLib.Variant("(h)", (index,)), fds)
            os.close(write)
            return
        if name == "TestLock":
            bus.emit_signal(None, SESSION_PATH, SESSION, "Lock", None)
        elif name == "TestSleep":
            bus.emit_signal(None, ROOT, MANAGER, "PrepareForSleep", GLib.Variant("(b)", (True,)))
        elif name == "TestDrop":
            for fd, watch in list(held.items()):
                GLib.source_remove(watch)
                os.close(fd)
                del held[fd]
            changed()
        else:
            raise AssertionError(name)
        invocation.return_value(None)

    info = Gio.DBusNodeInfo.new_for_xml(XML)
    bus.register_object(ROOT, info.interfaces[0], method,
                        lambda *_: GLib.Variant("s", "idle" if held else ""), None)
    bus.register_object(SESSION_PATH, info.interfaces[1], method, None, None)
    print("ready", flush=True)
    GLib.MainLoop().run()


def run(directory):
    from gi.repository import Gio, GLib
    from wfde.services.caffeine import Caffeine
    from wfde.shell.idle import Idle
    log = directory / "swayidle.log"
    markers = directory / "markers"
    context = GLib.MainContext.default()

    def pump(seconds):
        until = time.monotonic() + seconds
        while time.monotonic() < until:
            while context.pending():
                context.iteration(False)
            time.sleep(.01)

    def wait(predicate, seconds=6):
        until = time.monotonic() + seconds
        while not predicate() and time.monotonic() < until:
            pump(.02)
        assert predicate(), log.read_text() if log.exists() else "no swayidle log"

    def lines():
        return markers.read_text().splitlines() if markers.exists() else []

    def mark(name):
        return f"printf '%s\\n' {shlex.quote(name)} >> {shlex.quote(str(markers))}"

    processes = []
    idle = Idle.__new__(Idle)
    idle.pid = None
    idle.cfg = {"commands.lock": "wfde-lock", "power": {
        "screen_off_after": 1, "lock_after": 2, "suspend_after": 3,
        "suspend_after_battery": 2, "lock_on_suspend": True}}
    idle.power = SimpleNamespace(on_battery=False)
    idle._on_battery = False

    def spawn(argv, **kwargs):
        # Exercise actual managed argv, replacing EVERY command with a harmless marker.
        assert argv[:4] == ["swayidle", "-C", "/dev/null", "-w"]
        assert argv.count("lock") == 1
        argv = list(argv)
        for index, arg in enumerate(argv):
            if arg == "timeout":
                argv[index + 2] = mark("auto-" + argv[index + 1])
            elif arg in ("resume", "before-sleep", "lock"):
                argv[index + 1] = mark(arg)
        argv.insert(1, "-d")
        with log.open("a") as output:
            child = subprocess.Popen(argv, stdout=output, stderr=output)
        processes.append(child)
        return (child.pid,)

    bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)

    def call(name):
        bus.call_sync("org.freedesktop.login1", ROOT, MANAGER, name, None, None,
                      Gio.DBusCallFlags.NONE, 2000, None)

    def inhibited():
        result = bus.call_sync("org.freedesktop.login1", ROOT, "org.freedesktop.DBus.Properties",
                               "Get", GLib.Variant("(ss)", (MANAGER, "BlockInhibited")),
                               None, Gio.DBusCallFlags.NONE, 2000, None)
        return result.unpack()[0] == "idle"

    caffeine = Caffeine()
    try:
        with patch("wfde.shell.idle.GLib.spawn_async", side_effect=spawn), \
                patch("wfde.shell.idle.shutil.which", side_effect=lambda n: "/usr/bin/" + n):
            idle.restart()
            wait(lambda: all("auto-" + str(i) in lines() for i in (1, 2, 3)))
            # Already-running commands cannot be undone. A new inhibitor is asynchronous.
            caffeine.set_enabled(True)
            assert caffeine.enabled, caffeine.error
            wait(inhibited)
            pump(.4)
            before = lines()
            pump(3.5)
            assert lines() == before, lines()
            # Disabling notifications alone does not run pending DPMS resume commands.
            assert "resume" not in lines(), lines()
            call("TestLock")
            call("TestSleep")
            wait(lambda: "lock" in lines() and "before-sleep" in lines())
            for battery in (False, True):
                idle.power.on_battery = battery
                idle.restart()  # Config/battery replacement must query BlockInhibited at startup.
                pump(.6)
                before = lines()
                pump(3.5)
                assert lines() == before, lines()
                assert "Not enabling timeouts: idle inhibitor found" in log.read_text()
                manual = len(lines())
                call("TestLock")
                call("TestSleep")
                wait(lambda: "lock" in lines()[manual:] and "before-sleep" in lines()[manual:])
            assert "hidden" not in lines() and "config-lock" not in lines()
            caffeine.set_enabled(False)
            wait(lambda: not inhibited())
            before = len(lines())
            wait(lambda: any(x.startswith("auto-") for x in lines()[before:]))
            caffeine.set_enabled(True)
            wait(inhibited)
            pump(.4)
            before = lines()
            pump(3)
            assert lines() == before, lines()
            call("TestDrop")
            wait(lambda: not caffeine.enabled)
            assert "connection lost" in caffeine.error
            before = len(lines())
            wait(lambda: any(x.startswith("auto-") for x in lines()[before:]))
            idle.stop()
            wait(lambda: all(child.poll() is not None for child in processes))
            caffeine.close()
        print("PASS: real swayidle: idle FD suppresses timers; Lock/before-sleep survive; "
              "config/battery startup inhibited; off/lost FD restore timers; owned children exit")
    finally:
        idle.stop()
        caffeine.close()
        for child in processes:
            if child.poll() is None:
                child.terminate()
                child.wait(timeout=5)


def main():
    with tempfile.TemporaryDirectory(prefix="wfde-caffeine-") as temp:
        directory = Path(temp)
        runtime = directory / "runtime"
        runtime.mkdir(mode=0o700)
        config = directory / "config"
        config.mkdir()
        (config / "rc.xml").write_text("<labwc_config/>")
        for name in ("autostart", "shutdown", "environment"):
            (config / name).write_text("")
        hidden = config / "swayidle"
        hidden.mkdir()
        marker_path = shlex.quote(str(directory / "markers"))
        (hidden / "config").write_text(
            f'timeout 1 "echo hidden >> {marker_path}"\n'
            f'lock "echo config-lock >> {marker_path}"\n')
        # Both bus addresses, HOME and all compositor paths are private before importing Gio.
        bus = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--print-address=1"],
                               stdout=subprocess.PIPE, text=True)
        address = bus.stdout.readline().strip()
        assert address.startswith("unix:")
        os.environ.update(DBUS_SYSTEM_BUS_ADDRESS=address, DBUS_SESSION_BUS_ADDRESS=address,
                          XDG_RUNTIME_DIR=str(runtime), HOME=temp, XDG_CONFIG_HOME=str(config),
                          XDG_CONFIG_DIRS=str(config),
                          WFDE_COMPOSITOR="labwc", WLR_BACKENDS="headless", WLR_RENDERER="pixman",
                          WLR_LIBINPUT_NO_DEVICES="1", WAYLAND_DISPLAY="wayland-0")
        os.environ.pop("WAYLAND_SOCKET", None)
        os.environ.pop("DISPLAY", None)
        fake = compositor = None
        try:
            fake = subprocess.Popen([sys.executable, __file__, "--service"], stdout=subprocess.PIPE, text=True)
            assert fake.stdout.readline().strip() == "ready"
            with (directory / "labwc.log").open("w") as output:
                compositor = subprocess.Popen(["labwc", "-C", str(config)], stdout=output, stderr=output)
            deadline = time.monotonic() + 8
            while not (runtime / "wayland-0").exists() and time.monotonic() < deadline:
                assert compositor.poll() is None, (directory / "labwc.log").read_text()
                time.sleep(.05)
            assert (runtime / "wayland-0").exists()
            run(directory)
        except BaseException:
            for name in ("labwc.log", "swayidle.log", "markers"):
                path = directory / name
                if path.exists():
                    print(f"--- {name} ---\n{path.read_text()}", file=sys.stderr)
            raise
        finally:
            for child in (compositor, fake, bus):
                if child is not None:
                    child.terminate()
                    child.wait(timeout=5)


if __name__ == "__main__":
    service() if "--service" in sys.argv else main()
