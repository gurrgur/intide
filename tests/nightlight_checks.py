"""Headless checks: private fake gammastep, stubbed UI/services, private DBus."""
import contextlib
import io
import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import gi

gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib
from wfde.services import nightlight
from wfde.shell.app import Shell


def drain_until(done):
    loop = GLib.MainLoop()
    timed_out = []

    def check():
        if done():
            loop.quit()
            return False
        return True

    def timeout():
        timed_out.append(True)
        loop.quit()
        return False

    check_id = GLib.timeout_add(5, check)
    timeout_id = GLib.timeout_add(3000, timeout)
    loop.run()
    if timed_out:
        GLib.source_remove(check_id)
        raise AssertionError("private child/DBus operation timed out")
    GLib.source_remove(timeout_id)


class NightLightChecks(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="wfde-gammastep-", dir="/tmp")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.fake = self.root / "gammastep"
        self.fake.write_text("#!/bin/sh\nexit 0\n")
        self.fake.chmod(0o700)
        self.cfg = {"night_light.enabled": True,
                    "night_light": {"temperature": 4300, "schedule": "manual"}}
        config = Mock()
        config.__getitem__ = Mock(side_effect=self.cfg.__getitem__)
        for p in (patch.dict(os.environ, {"PATH": str(self.root)}),
                  patch.object(nightlight.Config, "get", return_value=config),
                  patch.object(nightlight, "CONFIG_DIR", str(self.root / "config"))):
            p.start()
            self.addCleanup(p.stop)
        self.service = nightlight.NightLight()

    def apply_and_reap(self):
        exited = Mock(wraps=self.service._on_exit)
        with patch.object(self.service, "_on_exit", exited), \
             patch.object(GLib, "spawn_async", wraps=GLib.spawn_async) as spawn:
            self.service.apply()
            pid = self.service.pid
            self.assertIsNotNone(pid)
            drain_until(lambda: exited.called)
        self.assertIsNone(self.service.pid)
        with self.assertRaises(ChildProcessError):
            os.waitpid(pid, os.WNOHANG)
        return spawn.call_args.args[0], exited.call_args.args

    def test_actual_pygobject_spawn_and_reaping(self):
        argv, (_, status) = self.apply_and_reap()
        self.assertEqual(argv, ["gammastep", "-m", "wayland", "-P", "-O", "4300"])
        self.assertEqual(status, 0)
        self.assertTrue(self.cfg["night_light.enabled"])

    def test_schedule_calibration_preserved(self):
        for mode, fields, expected in (
            ("hours", {"from": "23:45", "to": "00:15"},
             "dusk-time=23:45-00:15\ndawn-time=23:45-00:15\n"),
            ("sunset", {"latitude": 52.5, "longitude": 13.4},
             "location-provider=manual\n[manual]\nlat=52.5\nlon=13.4\n"),
        ):
            with self.subTest(mode=mode):
                self.cfg["night_light"].update(schedule=mode, **fields)
                argv, _ = self.apply_and_reap()
                conf = self.root / "config/gammastep.ini"
                self.assertEqual(argv, ["gammastep", "-c", str(conf)])
                self.assertEqual(conf.read_text(), "[general]\ntemp-day=6500\ntemp-night=4300\n"
                                 "fade=1\nadjustment-method=wayland\n" + expected)

    def test_stop_and_reapply_reaps_old_child(self):
        self.fake.write_text("#!/usr/bin/python3\nimport signal\nsignal.pause()\n")
        exited = Mock(wraps=self.service._on_exit)
        with patch.object(self.service, "_on_exit", exited):
            self.service.apply()
            old_pid = self.service.pid
            self.fake.write_text("#!/bin/sh\nexit 0\n")
            self.service.apply()
            new_pid = self.service.pid
            self.assertNotEqual(old_pid, new_pid)
            drain_until(lambda: exited.call_count == 2)
        self.assertIsNone(self.service.pid)
        for pid in (old_pid, new_pid):
            with self.assertRaises(ChildProcessError):
                os.waitpid(pid, os.WNOHANG)

    def test_missing_executable_is_optional(self):
        self.fake.unlink()
        service = nightlight.NightLight()
        with patch.object(GLib, "spawn_async") as spawn:
            service.apply()
        self.assertFalse(service.available)
        spawn.assert_not_called()
        self.assertIsNone(service.pid)

    def test_spawn_failure_is_reported(self):
        # Availability can change between construction and apply().
        self.fake.unlink()
        with contextlib.redirect_stdout(io.StringIO()) as output:
            self.service.apply()
        self.assertIn("wfde: gammastep:", output.getvalue())
        self.assertIsNone(self.service.pid)
        self.assertTrue(self.cfg["night_light.enabled"])


class ShellStartupChecks(unittest.TestCase):
    def setUp(self):
        # No service implementation may connect to a bus or launch anything.
        self.idle = Mock()
        self.night = Mock()
        self.night.get.return_value.apply.side_effect = AssertionError("spawn failed")
        stubs = {
            "wfde.shell.windows": SimpleNamespace(WindowTracker=Mock()),
            "wfde.shell.clock": SimpleNamespace(CalendarFlyout=Mock()),
            "wfde.shell.menus": SimpleNamespace(PowerMenu=Mock(), RunDialog=Mock()),
            "wfde.shell.notifications": SimpleNamespace(Banners=Mock()),
            "wfde.shell.osd": SimpleNamespace(OSD=Mock()),
            "wfde.shell.quicksettings": SimpleNamespace(QuickSettings=Mock()),
            "wfde.shell.startmenu": SimpleNamespace(StartMenu=Mock()),
            "wfde.services.caffeine": SimpleNamespace(Caffeine=Mock()),
            "wfde.services.nightlight": SimpleNamespace(NightLight=self.night),
            "wfde.shell.idle": SimpleNamespace(Idle=self.idle),
            "wfde.services.bluetooth": SimpleNamespace(Bluetooth=Mock()),
        }
        for p in (patch.dict(sys.modules, stubs),
                  patch("wfde.shell.app.Config.get", return_value=Mock()),
                  patch("wfde.shell.app.Gdk.Display.get_default", return_value=Mock()),
                  patch.object(Shell, "_load_css"), patch.object(Shell, "_sync_monitors")):
            p.start()
            self.addCleanup(p.stop)

    def test_nightlight_failure_continues_and_registers_action_on_private_bus(self):
        with tempfile.TemporaryDirectory(prefix="wfde-dbus-", dir="/tmp") as tmp:
            config = Path(tmp) / "bus.conf"
            # No service directories/includes: nothing on this bus can autoactivate.
            config.write_text('<busconfig><type>session</type><listen>unix:tmpdir=' + tmp +
                              '</listen><policy context="default"><allow own="*"/>'
                              '<allow send_destination="*"/><allow receive_sender="*"/>'
                              '</policy></busconfig>')
            with subprocess.Popen(["/usr/bin/dbus-daemon", "--nofork", "--print-address=1",
                                   "--config-file=" + str(config)],
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as daemon:
                try:
                    self.assertTrue(select.select([daemon.stdout], [], [], 3)[0])
                    address = daemon.stdout.readline().strip()
                    self.assertTrue(address.startswith("unix:"), address)
                    flags = (Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT |
                             Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION)
                    server = Gio.DBusConnection.new_for_address_sync(address, flags, None, None)
                    client = Gio.DBusConnection.new_for_address_sync(address, flags, None, None)
                    try:
                        app = Mock()
                        app.get_dbus_connection.return_value = server
                        with self.assertLogs("wfde.shell.app", level="ERROR") as logs:
                            shell = Shell(app)
                        self.assertIn("night light startup failed", logs.output[0])
                        self.assertIn("AssertionError: spawn failed", logs.output[0])
                        self.idle.assert_called_once()
                        shell.action = Mock()

                        def call(interface, method, params):
                            replies = []
                            client.call(server.get_unique_name(), "/org/wfde/Shell", interface,
                                        method, params, None, Gio.DBusCallFlags.NO_AUTO_START,
                                        2000, None, lambda conn, result: replies.append(result))
                            drain_until(lambda: bool(replies))
                            return client.call_finish(replies[0])

                        xml = call("org.freedesktop.DBus.Introspectable", "Introspect", None).unpack()[0]
                        self.assertIn('interface name="org.wfde.Shell"', xml)
                        self.assertIn('method name="Action"', xml)
                        call("org.wfde.Shell", "Action", GLib.Variant("(s)", ("start-menu",)))
                        shell.action.assert_called_once_with("start-menu")
                    finally:
                        client.close_sync(None)
                        server.close_sync(None)
                finally:
                    daemon.terminate()
                    daemon.wait(timeout=3)

    def test_unrelated_startup_failure_is_not_hidden(self):
        self.night.get.return_value.apply.side_effect = None
        self.idle.side_effect = RuntimeError("idle failed")
        with patch.object(Shell, "_register_dbus") as register:
            with self.assertRaisesRegex(RuntimeError, "idle failed"):
                Shell(Mock())
        register.assert_not_called()


if __name__ == "__main__":
    unittest.main()
