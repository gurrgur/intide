"""Settings-side display protocol checks. Profiles and persistence are tested in Rust."""
import os
from pathlib import Path
import socket
import tempfile
import unittest
from unittest.mock import patch

from intide.common import display_backend as backend
from intide.common.ipc import IPCError


def output(name="eDP-1"):
    return dict(name=name, enabled=True, modes=[dict(width=1920, height=1080, refresh=59.951, current=True)],
                position={"x": 0, "y": 0}, scale=1.25, transform="normal", adaptive_sync=False, vrr_available=True)


class DisplayBackendTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.env = patch.dict(os.environ, XDG_CONFIG_HOME=self.directory.name,
                              XDG_RUNTIME_DIR=self.directory.name, WAYLAND_DISPLAY="intide-private")
        self.env.start()
        self.addCleanup(self.env.stop)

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


if __name__ == "__main__":
    unittest.main()
