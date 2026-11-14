"""Pure display profile/protocol checks. No output enumeration or desktop writes."""
import os
from pathlib import Path
import socket
import tempfile
import unittest
from unittest.mock import patch

from wfde.common import display_backend as backend
from wfde.common.ipc import IPCError


def output(name="eDP-1"):
    return dict(name=name, enabled=True, modes=[dict(width=1920, height=1080, refresh=59.951, current=True)],
                position={"x": 0, "y": 0}, scale=1.25, transform="normal", adaptive_sync=False, vrr_available=True)


class DisplayBackendTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.env = patch.dict(os.environ, XDG_CONFIG_HOME=self.directory.name,
                              XDG_RUNTIME_DIR=self.directory.name, WAYLAND_DISPLAY="wfde-private")
        self.env.start()
        self.addCleanup(self.env.stop)
        backend.init()

    def test_profile_keeps_exact_connector_mode_transform_vrr(self):
        o = output()
        o.update(transform="flipped-270", adaptive_sync=True)
        _, text = backend.profile([o])
        self.assertIn('output "eDP-1" enable mode 1920x1080@59.951Hz', text)
        self.assertIn("scale 1.25000000 transform flipped-270 adaptive_sync on", text)
        o["vrr_available"] = False
        self.assertNotIn("adaptive_sync", backend.profile([o])[1])

    def test_unsafe_identifiers_cannot_be_kanshi_globs_or_commands(self):
        for name in ('*', 'DP-1"', 'DP-1\nexec bad', '$(bad)', 'DP_1', '', 'DP-1\\'):
            with self.subTest(name=name), self.assertRaises(IPCError):
                backend.profile([output(name)])
        with self.assertRaises(IPCError):
            backend.profile([output(), output()])

    def test_topology_profiles_accumulate_replace_and_include_disabled(self):
        path = backend.config_path()
        original = path.read_bytes()
        first, dock = output(), output("DP-1")
        backend.persist([first])
        standalone = path.read_text()
        first["enabled"] = False
        backend.persist([first, dock])
        self.assertIn('output "eDP-1" disable', path.read_text())
        self.assertTrue(path.read_text().startswith(standalone))
        dock["position"]["x"] = 20
        backend.persist([dock, first])
        self.assertEqual(path.read_text().count("profile wfde-"), 2)
        self.assertIn("position 20,0", path.read_text())
        self.assertTrue(path.read_bytes().startswith(original))
        self.assertFalse((Path(self.directory.name) / "kanshi").exists())

    def test_startup_recovers_interrupted_persistence_but_init_is_nondestructive(self):
        original = backend.config_path().read_bytes()
        backend.atomic_write(backend.journal_path(), original)
        backend.persist([output()])
        backend.init()
        self.assertNotEqual(backend.config_path().read_bytes(), original)
        backend.init(recover=True)
        self.assertEqual(backend.config_path().read_bytes(), original)
        self.assertFalse(backend.journal_path().exists())

    def test_unreadable_invalid_and_nonfinite_values_fail_closed(self):
        path = backend.config_path()
        path.write_bytes(b"\xff")
        with self.assertRaises(UnicodeError):
            backend.persist([output()])
        for value in (float("nan"), float("inf"), -1, 100):
            o = output()
            o["scale"] = value
            with self.assertRaises(IPCError):
                backend.profile([o])

    def test_strict_bounded_pipe_protocol(self):
        for data in (b'{"result":"ok"}\n', b'{"result":NaN}\n', b'{} trailing\n'):
            left, right = socket.socketpair()
            try:
                left.sendall(data)
                if data.startswith(b'{"result":"ok"}'):
                    self.assertEqual(backend.receive(right), {"result": "ok"})
                else:
                    with self.assertRaises(IPCError):
                        backend.receive(right)
            finally:
                left.close()
                right.close()

    def test_no_mode_on_enabled_head_rejected(self):
        o = output()
        o["modes"][0]["current"] = False
        with self.assertRaises(IPCError):
            backend.request(o)


if __name__ == "__main__":
    unittest.main()
