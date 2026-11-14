"""Connection-owned display previews must not reconnect/replay on transport failure."""
import struct
import unittest
from unittest.mock import Mock, patch

from wfde.common.ipc import IPCError, WayfireIPC as Wayfire


class DisplayIPCTest(unittest.TestCase):
    def test_timeout_closes_preview_connection_without_retry(self):
        sock = Mock()
        sock.recv.side_effect = TimeoutError("timed out")
        with patch("wfde.common.ipc.socket.socket", return_value=sock) as connect, \
                patch("wfde.common.ipc._socket_path", return_value="/fake"):
            client = Wayfire(timeout=5)
            with self.assertRaises(TimeoutError):
                client.call("wfde/configure-outputs", {"action": "apply"}, retry=False)
        connect.assert_called_once()
        sock.settimeout.assert_called_once_with(5)
        sock.close.assert_called_once()
        self.assertIsNone(client._req)

    def test_malformed_reply_is_an_actionable_ipc_error(self):
        sock = Mock()
        sock.recv.side_effect = [struct.pack("<I", 1), b"{"]
        with patch("wfde.common.ipc.socket.socket", return_value=sock), \
                patch("wfde.common.ipc._socket_path", return_value="/fake"):
            with self.assertRaisesRegex(IPCError, "Invalid JSON"):
                Wayfire(timeout=5).call("wfde/configure-outputs", {"action": "keep"}, retry=False)
        sock.close.assert_called_once()

    def test_default_reconnect_behavior_is_preserved(self):
        sock = Mock()
        sock.recv.side_effect = OSError("lost connection")
        with patch("wfde.common.ipc.socket.socket", return_value=sock) as connect, \
                patch("wfde.common.ipc._socket_path", return_value="/fake"):
            with self.assertRaises(OSError):
                Wayfire().call("window-rules/list-outputs")
        self.assertEqual(connect.call_count, 2)
        self.assertEqual(sock.close.call_count, 2)


if __name__ == "__main__":
    unittest.main()
