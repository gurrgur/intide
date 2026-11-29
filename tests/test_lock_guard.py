"""No real logind or compositor: the sleep guard's decisions and FDs are mocked."""
import os
import unittest
from unittest.mock import Mock, patch

from gi.repository import GLib

from wfde.lock import lock_args
from wfde.shell.idle import LockGuard


class FakeIdle:
    def __init__(self, locker="wfde-lock", lock_on_suspend=True):
        self.locker = locker
        self.cfg = {"power.lock_on_suspend": lock_on_suspend}
        self.lock_calls = 0

    def lock_now(self):
        self.lock_calls += 1


class LockGuardTest(unittest.TestCase):
    def setUp(self):
        self.idle = FakeIdle()
        self.guard = LockGuard.__new__(LockGuard)
        self.guard.idle = self.idle
        self.guard.locked = False
        self.guard._fd = None
        self.guard._timeout = 0
        self.read_fd, self.write_fd = os.pipe()
        self.addCleanup(os.close, self.read_fd)
        self.bus = Mock()
        fds = Mock()
        fds.get.side_effect = lambda _: os.dup(self.write_fd)
        self.bus.call_with_unix_fd_list_sync.return_value = (GLib.Variant("(h)", (0,)), fds)
        self.guard._bus = self.bus
        self.guard._inhibit()  # the shell keeps it while the session is unlocked
        p = patch("wfde.shell.idle.GLib.timeout_add", return_value=7)
        p.start()
        self.addCleanup(p.stop)
        p = patch("wfde.shell.idle.GLib.source_remove", return_value=True)
        p.start()
        self.addCleanup(p.stop)

    def test_sleep_waits_for_the_locker_only_while_unlocked(self):
        self.guard._handle_sleep(True)
        self.assertEqual(self.idle.lock_calls, 1)
        self.assertIsNotNone(self.guard._fd)
        self.assertEqual(self.guard._timeout, 7)

        self.guard.lock_ready()
        self.assertTrue(self.guard.locked)
        self.assertIsNone(self.guard._fd)
        self.assertEqual(self.guard._timeout, 0)

        # Already locked at the next sleep: no delay, and no second locker.
        self.guard._handle_sleep(True)
        self.assertEqual(self.idle.lock_calls, 1)
        self.assertIsNone(self.guard._fd)

        self.guard.lock_released()
        self.assertFalse(self.guard.locked)
        self.assertIsNotNone(self.guard._fd)

    def test_resume_retakes_the_inhibitor_for_the_next_sleep(self):
        self.guard._handle_sleep(True)
        self.guard.lock_ready()
        self.guard._handle_sleep(False)
        self.assertIsNone(self.guard._fd)  # still locked, nothing to wait for
        self.guard.lock_released()
        self.guard._handle_sleep(False)
        self.assertIsNotNone(self.guard._fd)

        # A cancelled sleep keeps the inhibitor and drops the locker deadline.
        self.guard._handle_sleep(True)
        self.assertEqual(self.guard._timeout, 7)
        self.guard._handle_sleep(False)
        self.assertEqual(self.guard._timeout, 0)
        self.assertIsNotNone(self.guard._fd)

    def test_config_can_skip_locking_and_custom_lockers_are_not_awaited(self):
        self.idle.cfg["power.lock_on_suspend"] = False
        self.guard._handle_sleep(True)
        self.assertEqual(self.idle.lock_calls, 0)
        self.assertIsNone(self.guard._fd)

        self.idle.cfg["power.lock_on_suspend"] = True
        self.idle.locker = "swaylock -f"
        self.guard.refresh()  # a config change drops the unused inhibitor
        self.guard._handle_sleep(True)
        self.assertEqual(self.idle.lock_calls, 1)
        self.assertIsNone(self.guard._fd)
        self.guard.lock_ready()  # never sent by a custom locker; harmless
        self.guard.lock_released()

    def test_give_up_after_a_locker_failure(self):
        self.guard._handle_sleep(True)
        self.assertIsNotNone(self.guard._fd)
        self.guard._give_up()
        self.assertIsNone(self.guard._fd)
        self.assertEqual(self.guard._timeout, 0)


class LockArgsTest(unittest.TestCase):
    def test_notifications_are_added_once(self):
        args = lock_args([])
        self.assertEqual(args[0], "-L")
        self.assertTrue(args[1].endswith(" lock-ready"))
        self.assertEqual(args[2], "-U")
        self.assertTrue(args[3].endswith(" lock-released"))

        self.assertEqual(lock_args(["-p"]), ["-p"])
        self.assertEqual(lock_args(["-L", "my-lock", "-U", "my-unlock"]),
                         ["-L", "my-lock", "-U", "my-unlock"])
        only_unlock = lock_args(["--lock-command=x"])
        self.assertEqual(only_unlock[:2], ["--lock-command=x", "-U"])
        self.assertNotIn("-L", only_unlock)


if __name__ == "__main__":
    unittest.main()
