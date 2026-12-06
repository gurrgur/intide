"""No real compositor/logind calls: exercise owned handles and failure rollback."""
import json
import os
import struct
import unittest
from unittest.mock import Mock, patch

from gi.repository import GLib
from wfde.services.caffeine import Caffeine
from wfde.services import caffeine


class CaffeineFixture(unittest.TestCase):
    def setUp(self):
        p = patch.dict(os.environ, {"WFDE_COMPOSITOR": "wayfire"})
        p.start()
        self.addCleanup(p.stop)
        p = patch.object(caffeine.Wayfire, "get")
        ipc = p.start()
        ipc.return_value.supports.return_value = True
        self.addCleanup(p.stop)
        self.service = Caffeine()
        self.addCleanup(self.service.close)
        self.real_add_watch = GLib.io_add_watch
        self.real_source_remove = GLib.source_remove
        self.sock = Mock()
        self.sock.fileno.return_value = 42
        for target, value in (("socket.socket", self.sock), ("_socket_path", "/fake"),
                              ("GLib.io_add_watch", 10), ("GLib.source_remove", True)):
            p = patch("wfde.services.caffeine." + target, return_value=value)
            p.start()
            self.addCleanup(p.stop)
        self.read_fd, self.write_fd = os.pipe()
        self.addCleanup(os.close, self.read_fd)
        # Give the service a real FD so leaks and close-on-exec are testable.
        self.bus = Mock()
        fds = Mock()
        fds.get.return_value = self.write_fd
        self.bus.call_with_unix_fd_list_sync.return_value = (GLib.Variant("(h)", (0,)), fds)
        p = patch.object(caffeine.Gio, "bus_get_sync", return_value=self.bus)
        p.start()
        self.addCleanup(p.stop)
        self.reply({"result": "ok"})

    def tearDown(self):
        self.service.close()
        try:
            os.close(self.write_fd)
        except OSError:
            pass

    def reply(self, obj):
        body = json.dumps(obj).encode()
        self.sock.recv.side_effect = [struct.pack("<I", len(body)), body]

    def assert_released(self):
        self.assertFalse(self.service.enabled)
        self.assertIsNone(self.service._socket)
        self.assertIsNone(self.service._fd)
        self.assertEqual(self.service._watches, [])
        with self.assertRaises(OSError):
            os.fstat(self.write_fd)

class CaffeineTest(CaffeineFixture):
    def test_enable_disable_and_idempotency(self):
        self.service.set_enabled(True)
        self.assertTrue(self.service.enabled)
        self.assertIsNone(self.service.error)
        self.assertFalse(os.get_inheritable(self.write_fd))
        args = self.bus.call_with_unix_fd_list_sync.call_args.args
        self.assertEqual(args[4].unpack(), ("idle", "wfde", "Caffeine", "block"))
        self.service.set_enabled(True)
        self.bus.call_with_unix_fd_list_sync.assert_called_once()
        self.service.set_enabled(False)
        self.assert_released()
        self.sock.close.assert_called_once()
        self.service.set_enabled(False)
        self.service.close()

    def test_labwc_logind_failure_never_enables(self):
        self.service._labwc = True
        self.test_logind_failure_never_enables()

    def test_fd_setup_failure_rolls_back(self):
        self.service._labwc = True
        with patch.object(caffeine.os, "set_inheritable", side_effect=OSError("fd setup failed")):
            self.service.set_enabled(True)
        self.assert_released()
        self.assertIn("fd setup failed", self.service.error)

    def test_logind_failure_never_enables(self):
        self.bus.call_with_unix_fd_list_sync.side_effect = GLib.Error("denied")
        self.service.set_enabled(True)
        self.assertFalse(self.service.enabled)
        self.assertIn("denied", self.service.error)
        self.sock.connect.assert_not_called()

    def test_compositor_failure_rolls_back(self):
        self.reply({"error": "No such method"})
        self.service.set_enabled(True)
        self.assert_released()
        self.assertIn("updated wfde plugin", self.service.error)
        self.sock.close.assert_called_once()

    def test_timeout_rolls_back(self):
        self.sock.recv.side_effect = TimeoutError("timed out")
        self.service.set_enabled(True)
        self.assert_released()
        self.assertIn("timed out", self.service.error)

    def test_invalid_reply_rolls_back(self):
        self.sock.recv.side_effect = [struct.pack("<I", 65537)]
        self.service.set_enabled(True)
        self.assert_released()
        self.assertIn("Invalid inhibitor reply", self.service.error)

    def test_watch_failure_rolls_back(self):
        with patch.object(caffeine.GLib, "io_add_watch", side_effect=GLib.Error("watch failed")):
            self.service.set_enabled(True)
        self.assert_released()
        self.assertIn("watch failed", self.service.error)

    def test_disconnect_or_plugin_unload_releases_and_notifies(self):
        changed = Mock()
        self.service.connect("changed", changed)
        self.service.set_enabled(True)
        self.assertFalse(self.service._lost())
        self.assert_released()
        self.assertIn("connection lost", self.service.error)
        self.assertEqual(changed.call_count, 2)

    def test_labwc_uses_only_watched_logind_fd(self):
        with patch.dict(os.environ, {"WFDE_COMPOSITOR": "labwc"}):
            self.service = Caffeine()
        with patch.object(caffeine.Wayfire, "get", side_effect=AssertionError("no IPC")):
            self.service.set_enabled(True)
        self.assertTrue(self.service.enabled)
        self.assertIsNone(self.service._socket)
        self.assertEqual(len(self.service._watches), 1)
        self.assertFalse(os.get_inheritable(self.write_fd))
        self.sock.connect.assert_not_called()
        self.service.set_enabled(True)
        self.bus.call_with_unix_fd_list_sync.assert_called_once()
        self.assertEqual(self.bus.call_with_unix_fd_list_sync.call_args.args[4].unpack(),
                         ("idle", "wfde", "Caffeine", "block"))
        self.service.set_enabled(False)
        self.assert_released()

    def test_labwc_watch_failure_rolls_back(self):
        self.service._labwc = True
        with patch.object(caffeine.GLib, "io_add_watch", side_effect=GLib.Error("watch failed")):
            self.service.set_enabled(True)
        self.assert_released()
        self.assertIn("watch failed", self.service.error)

    def test_second_watch_failure_removes_first(self):
        with patch.object(caffeine.GLib, "io_add_watch", side_effect=[11, GLib.Error("watch failed")]), \
                patch.object(caffeine.GLib, "source_remove") as remove:
            self.service.set_enabled(True)
        remove.assert_called_once_with(11)
        self.assert_released()

    def test_labwc_real_fd_loss_releases(self):
        self.service._labwc = True
        with patch.object(caffeine.GLib, "io_add_watch", side_effect=self.real_add_watch), \
                patch.object(caffeine.GLib, "source_remove", side_effect=self.real_source_remove):
            self.service.set_enabled(True)
            # Replace the read end without invalidating the fixture's cleanup descriptor.
            with open("/dev/null") as null:
                os.dup2(null.fileno(), self.read_fd)
            context = GLib.MainContext.default()
            while context.pending():
                context.iteration(False)
        self.assert_released()
        self.assertIn("connection lost", self.service.error)

    def test_shutdown_releases(self):
        self.service.set_enabled(True)
        self.service.close()
        self.assert_released()
        self.assertIsNone(self.service.error)


class FakeConfig:
    def __init__(self, caffeine=False):
        self.values = {caffeine_pref(): caffeine}

    def lookup(self, key, default=None):
        return self.values.get(key, default)

    def set(self, key, value):
        self.values[key] = value


def caffeine_pref():
    return caffeine.PREFERENCE


class CaffeinePersistenceTest(CaffeineFixture):
    """The choice survives session restarts through the shell config."""

    def setUp(self):
        super().setUp()
        self.service._labwc = True
        self.config = FakeConfig()
        self.service._config = self.config
        self.timers = []
        p = patch.object(caffeine.GLib, "timeout_add_seconds",
                         side_effect=lambda delay, cb: self.timers.append(cb) or len(self.timers))
        p.start()
        self.addCleanup(p.stop)

    def test_toggle_is_saved(self):
        self.service.set_enabled(True)
        self.assertTrue(self.config.values[caffeine_pref()])
        self.service.set_enabled(False)
        self.assertFalse(self.config.values[caffeine_pref()])

    def test_failed_enable_is_not_saved(self):
        self.bus.call_with_unix_fd_list_sync.side_effect = GLib.Error("denied")
        self.service.set_enabled(True)
        self.assertFalse(self.config.values[caffeine_pref()])

    def test_shutdown_keeps_the_choice(self):
        self.service.set_enabled(True)
        self.service.close()
        self.assertTrue(self.config.values[caffeine_pref()])

    def test_restore_only_when_left_on(self):
        self.service.restore()
        self.assertFalse(self.service.enabled)
        self.bus.call_with_unix_fd_list_sync.assert_not_called()
        self.config.values[caffeine_pref()] = True
        self.service.restore()
        self.assertTrue(self.service.enabled)
        self.assertEqual(self.timers, [])

    def test_restore_retries_until_the_session_is_ready(self):
        self.config.values[caffeine_pref()] = True
        reply = self.bus.call_with_unix_fd_list_sync.return_value
        self.bus.call_with_unix_fd_list_sync.side_effect = [GLib.Error("not yet"), reply]
        self.service.restore()
        self.assertFalse(self.service.enabled)
        self.assertEqual(len(self.timers), 1)
        self.timers.pop()()
        self.assertTrue(self.service.enabled)
        self.assertIsNone(self.service.error)
        self.assertEqual(self.timers, [])

    def test_restore_gives_up(self):
        self.config.values[caffeine_pref()] = True
        self.bus.call_with_unix_fd_list_sync.side_effect = GLib.Error("denied")
        self.service.restore()
        while self.timers:
            self.timers.pop()()
        self.assertEqual(self.bus.call_with_unix_fd_list_sync.call_count, caffeine.RESTORE_ATTEMPTS)
        self.assertIn("denied", self.service.error)
        self.assertTrue(self.config.values[caffeine_pref()])

    def test_turning_off_cancels_a_pending_restore(self):
        self.config.values[caffeine_pref()] = True
        self.bus.call_with_unix_fd_list_sync.side_effect = GLib.Error("not yet")
        self.service.restore()
        self.assertEqual(len(self.timers), 1)
        self.service.set_enabled(False)
        self.assertFalse(self.config.values[caffeine_pref()])
        self.timers.pop()()  # a timer that already fired finds nothing to do
        self.assertEqual(self.bus.call_with_unix_fd_list_sync.call_count, 1)

    def test_lost_inhibitor_is_reacquired(self):
        self.service.set_enabled(True)
        self.assertFalse(self.service._lost())
        self.assertFalse(self.service.enabled)
        self.assertEqual(len(self.timers), 1)
        self.read_fd2, self.write_fd = os.pipe()
        self.addCleanup(os.close, self.read_fd2)
        self.bus.call_with_unix_fd_list_sync.return_value[1].get.return_value = self.write_fd
        self.timers.pop()()
        self.assertTrue(self.service.enabled)


if __name__ == "__main__":
    unittest.main()
