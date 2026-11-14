"""Private fixtures/mocks only: never contact a host service or display."""
import contextlib
import importlib.machinery
import importlib.util
import io
import os
from pathlib import Path
import select
import signal
import sys
import stat
import subprocess
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import Mock, patch


ROOT = Path(__file__).resolve().parents[1]
loader = importlib.machinery.SourceFileLoader("wfde_perfetto", str(ROOT / "bin/wfde-perfetto"))
spec = importlib.util.spec_from_loader(loader.name, loader)
recorder = importlib.util.module_from_spec(spec)
loader.exec_module(recorder)


def message(field, value):
    assert len(value) < 128
    return bytes([field * 8 + 2, len(value)]) + value


def service_state(category=b"labwc", source=b"track_event"):
    categories = message(1, message(1, category))
    descriptor = message(1, source) + message(6, categories)
    return message(2, message(1, descriptor) + b"\x10\x01")


class PerfettoTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.runtime = self.root / "runtime"
        self.runtime.mkdir(mode=0o700)
        self.directory = self.runtime / "wfde-perfetto"
        self.output = self.root / "capture.pftrace"
        self.env = {"XDG_RUNTIME_DIR": str(self.runtime), "PATH": "/mock/bin"}
        self.stack = contextlib.ExitStack()
        self.addCleanup(self.stack.close)
        self.stack.enter_context(patch.dict(os.environ, self.env, clear=True))
        self.stack.enter_context(patch.object(recorder.shutil, "which", side_effect=lambda n: "/mock/bin/" + n))
        self.stack.enter_context(patch.object(recorder.os, "access", return_value=True))
        self.run = self.stack.enter_context(patch.object(recorder.subprocess, "run"))
        self.run.side_effect = self.tool
        self.child = Mock()
        self.child.wait.return_value = 0
        self.popen = self.stack.enter_context(patch.object(recorder.subprocess, "Popen", return_value=self.child))
        self.stdout = self.stack.enter_context(contextlib.redirect_stdout(io.StringIO()))
        self.stderr = self.stack.enter_context(contextlib.redirect_stderr(io.StringIO()))

    def tool(self, argv, **kwargs):
        if "--query-raw" in argv:
            return subprocess.CompletedProcess(argv, 0, service_state(), b"")
        return subprocess.CompletedProcess(argv, 0, "", "")

    def main(self, *args):
        return recorder.main(["--output", str(self.output), *args])

    def test_defaults_exact_config_commands_environment_and_cleanup(self):
        def spawn(argv, **kwargs):
            config = Path(argv[3])
            self.assertEqual(argv, ["/mock/bin/perfetto", "--txt", "-c", str(config),
                                    "--no-clobber", "-o", str(self.output)])
            self.assertEqual(config.parent, self.directory)
            self.assertEqual(stat.S_IMODE(config.stat().st_mode), 0o600)
            self.assertEqual(config.read_text(), '''buffers {
  size_kb: 32768
  fill_policy: RING_BUFFER
}
duration_ms: 15000
data_sources {
  config {
    name: "track_event"
    track_event_config {
      disabled_categories: "*"
      enabled_categories: "labwc"
    }
  }
}
incremental_state_config {
  clear_period_ms: 1000
}
''')
            self.assertTrue(kwargs["start_new_session"])
            self.assertEqual(kwargs["env"]["PERFETTO_CONSUMER_SOCK_NAME"], str(self.directory / "consumer"))
            self.assertEqual(kwargs["env"]["PERFETTO_PRODUCER_SOCK_NAME"], str(self.directory / "producer"))
            current = os.umask(0o077)
            os.umask(current)
            self.assertEqual(current, 0o077)
            return self.child
        self.popen.side_effect = spawn
        before = os.umask(0o077)
        os.umask(before)
        self.assertEqual(self.main(), 0)
        after = os.umask(before)
        self.assertEqual(after, before)
        self.assertEqual(self.run.call_args_list[0].args[0],
                         ["/mock/bin/systemctl", "--user", "start", "wfde-perfetto.service"])
        self.assertEqual(self.run.call_args_list[1].args[0], ["/mock/bin/perfetto", "--query-raw"])
        self.assertEqual(stat.S_IMODE(self.directory.stat().st_mode), 0o700)
        self.assertEqual(list(self.directory.iterdir()), [])
        self.assertNotIn("PERFETTO_PRODUCER_SOCK_NAME", os.environ)
        self.child.send_signal.assert_not_called()

    def test_service_runtime_cleanup_does_not_mask_recorder_result(self):
        def spawn(argv, **kwargs):
            Path(argv[3]).unlink()
            return self.child
        self.popen.side_effect = spawn
        for status in (0, 1):
            with self.subTest(status=status):
                self.child.wait.return_value = status
                self.assertEqual(self.main(), status)
                if status:
                    self.assertIn("recorder failed", self.stderr.getvalue())

    def test_unrelated_owner_cannot_replace_a_readonly_ancestor(self):
        foreign = self.root / "foreign"
        foreign.mkdir(mode=0o755)
        runtime = foreign / "runtime"
        runtime.mkdir(mode=0o700)
        os.environ["XDG_RUNTIME_DIR"] = str(runtime)
        real_lstat = Path.lstat
        def lstat(path):
            info = real_lstat(path)
            if path == foreign:
                return SimpleNamespace(st_mode=info.st_mode, st_uid=os.getuid() + 1)
            return info
        with patch.object(Path, "lstat", lstat):
            self.assertEqual(self.main(), 1)
        self.assertIn("directory owner", self.stderr.getvalue())
        self.assertFalse((runtime / "wfde-perfetto").exists())
        self.run.assert_not_called()

    def test_argument_bounds(self):
        for option, values in (("--duration", ["0", "3601", "1.5", "bad"]),
                               ("--buffer-mb", ["0", "257", "-1"])):
            for value in values:
                with self.subTest(option=option, value=value), self.assertRaises(SystemExit) as error:
                    self.main(option, value)
                self.assertEqual(error.exception.code, 2)
        self.run.assert_not_called()
        for duration, buffer_mb in ((1, 1), (3600, 256)):
            with patch.object(recorder, "record") as record:
                self.assertEqual(self.main("--duration", str(duration), "--buffer-mb", str(buffer_mb)), 0)
                self.assertEqual(record.call_args.args[-2:], (duration, buffer_mb))

    def test_missing_runtime(self):
        del os.environ["XDG_RUNTIME_DIR"]
        self.assertEqual(self.main(), 1)
        self.assertIn("XDG_RUNTIME_DIR", self.stderr.getvalue())
        self.run.assert_not_called()

    def test_unsafe_directories(self):
        for path in (self.runtime, self.directory, self.output.parent):
            if not path.exists():
                path.mkdir(mode=0o700)
            for mode in (0o755, 0o770):
                with self.subTest(path=path, mode=mode):
                    path.chmod(mode)
                    self.assertEqual(self.main(), 1)
                    self.run.assert_not_called()
                    path.chmod(0o700)
        with patch.object(recorder.os, "getuid", return_value=os.getuid() + 1):
            self.assertEqual(self.main(), 1)
        self.run.assert_not_called()

    def test_symlink_directory_and_socket(self):
        self.directory.symlink_to(self.root, target_is_directory=True)
        self.assertEqual(self.main(), 1)
        self.directory.unlink()
        self.directory.mkdir(mode=0o700)
        (self.directory / "producer").symlink_to(self.root / "absent")
        self.assertEqual(self.main(), 1)
        (self.directory / "producer").unlink()
        (self.directory / "consumer").write_text("not a socket")
        self.assertEqual(self.main(), 1)
        self.run.assert_not_called()

    def test_runtime_and_output_ancestor_symlinks(self):
        link = self.root / "link"
        link.symlink_to(self.runtime, target_is_directory=True)
        with patch.dict(os.environ, {"XDG_RUNTIME_DIR": str(link)}):
            self.assertEqual(self.main(), 1)
        self.output = link / "capture"
        self.assertEqual(self.main(), 1)
        self.run.assert_not_called()

    def test_relative_runtime_and_missing_output_parent(self):
        with patch.dict(os.environ, {"XDG_RUNTIME_DIR": "relative"}):
            self.assertEqual(self.main(), 1)
        self.output = self.root / "absent" / "capture"
        self.assertEqual(self.main(), 1)
        self.run.assert_not_called()

    def test_existing_output_and_dangling_symlink_are_not_overwritten(self):
        self.output.write_text("keep me")
        self.assertEqual(self.main(), 1)
        self.assertEqual(self.output.read_text(), "keep me")
        self.output.unlink()
        self.output.symlink_to(self.root / "absent")
        self.assertEqual(self.main(), 1)
        self.assertTrue(self.output.is_symlink())
        self.run.assert_not_called()

    def test_custom_sockets_rejected_before_service_start(self):
        for kind in ("PRODUCER", "CONSUMER"):
            with patch.dict(os.environ, {f"PERFETTO_{kind}_SOCK_NAME": "/custom/socket"}):
                self.assertEqual(self.main(), 1)
        self.assertIn("use perfetto --txt", self.stderr.getvalue())
        self.run.assert_not_called()

    def test_missing_tools_and_service_failure(self):
        with patch.object(recorder.shutil, "which", return_value=None):
            self.assertEqual(self.main(), 1)
        with patch.object(recorder.os, "access", return_value=False):
            self.assertEqual(self.main(), 1)
        with patch.object(recorder.shutil, "which", side_effect=lambda n: None if n == "systemctl" else n):
            self.assertEqual(self.main(), 1)
        self.run.assert_not_called()
        self.run.side_effect = None
        self.run.return_value = subprocess.CompletedProcess([], 1, "", "no user bus")
        self.assertEqual(self.main(), 1)
        self.assertIn("no user bus", self.stderr.getvalue())
        self.popen.assert_not_called()
        self.assertEqual(list(self.directory.iterdir()), [])

    def test_readiness_retries_and_times_out_without_capture(self):
        queries = [subprocess.TimeoutExpired("perfetto", 1),
                   subprocess.CompletedProcess([], 1, b"", b"failure"),
                   subprocess.CompletedProcess([], 0, service_state(b"other"), b""),
                   subprocess.CompletedProcess([], 0, service_state(), b"")]
        self.run.side_effect = queries
        with patch.object(recorder.time, "sleep"):
            recorder.ready("perfetto", self.env)
        self.assertEqual(self.run.call_count, 4)
        self.run.reset_mock()
        self.run.side_effect = self.tool
        with patch.object(recorder, "registered", return_value=False), \
                patch.object(recorder.time, "monotonic", side_effect=[0, 0, 11]), \
                patch.object(recorder.time, "sleep"):
            self.assertEqual(self.main(), 1)
        self.assertIn("no registered labwc", self.stderr.getvalue())
        self.popen.assert_not_called()

    def test_query_requires_exact_source_and_category_and_rejects_bad_proto(self):
        self.assertTrue(recorder.registered(service_state()))
        for data in (b"", service_state(b"labwc-extra"), service_state(source=b"other")):
            self.assertFalse(recorder.registered(data))
        for data in (b"\x80", b"\x00", b"\x12\x7f", b"\x0b"):
            with self.assertRaises(recorder.CaptureError):
                recorder.registered(data)
        self.assertEqual(list(recorder.fields(b"\x09" + b"a" * 8 + b"\x15" + b"b" * 4)),
                         [(1, b"a" * 8), (2, b"b" * 4)])

    def test_failure_cleanup_retains_partial_output(self):
        self.output.write_bytes(b"partial")
        self.directory.mkdir(mode=0o700)
        self.child.wait.return_value = 3
        with self.assertRaisesRegex(recorder.CaptureError, "exit 3"):
            recorder.record("perfetto", self.env, self.directory, self.output, 15, 32)
        self.assertEqual(self.output.read_bytes(), b"partial")
        self.assertEqual(list(self.directory.iterdir()), [])
        self.popen.side_effect = OSError("spawn failed")
        with self.assertRaises(OSError):
            recorder.record("perfetto", self.env, self.directory, self.output, 15, 32)
        self.assertEqual(list(self.directory.iterdir()), [])

    def test_sigint_and_sigterm_forward_once_and_wait_for_flush(self):
        self.directory.mkdir(mode=0o700)
        for sig in (signal.SIGINT, signal.SIGTERM):
            with self.subTest(signal=sig):
                original = signal.getsignal(sig)
                self.child.reset_mock()
                def wait():
                    handler = signal.getsignal(sig)
                    handler(sig, None)
                    handler(sig, None)
                    self.child.send_signal.assert_called_once_with(sig)
                    self.assertEqual(len(list(self.directory.glob("*.pbtxt"))), 1)
                    self.output.write_bytes(b"flushed")
                    return 0
                self.child.wait.side_effect = wait
                recorder.record("perfetto", self.env, self.directory, self.output, 15, 32)
                self.assertEqual(self.output.read_bytes(), b"flushed")
                self.assertEqual(list(self.directory.iterdir()), [])
                self.assertEqual(signal.getsignal(sig), original)
                self.child.kill.assert_not_called()
                self.child.terminate.assert_not_called()

    def test_signal_during_spawn_forwarded_after_child_exists(self):
        self.directory.mkdir(mode=0o700)
        def spawn(*args, **kwargs):
            signal.getsignal(signal.SIGTERM)(signal.SIGTERM, None)
            return self.child
        self.popen.side_effect = spawn
        recorder.record("perfetto", self.env, self.directory, self.output, 15, 32)
        self.child.send_signal.assert_called_once_with(signal.SIGTERM)
        self.child.wait.assert_called_once()

    def test_unit_is_optional_private_and_has_no_session_attachment(self):
        unit = (ROOT / "session/systemd/wfde-perfetto.service").read_text()
        for line in ("ExecStart=/usr/bin/traced", "RuntimeDirectory=wfde-perfetto",
                     "RuntimeDirectoryMode=0700", "UMask=0077",
                     "Environment=PERFETTO_PRODUCER_SOCK_NAME=%t/wfde-perfetto/producer",
                     "Environment=PERFETTO_CONSUMER_SOCK_NAME=%t/wfde-perfetto/consumer"):
            self.assertIn(line + "\n", unit)
        for forbidden in ("[Install]", "WantedBy", "PartOf", "traced_probes", "listen", "tcp"):
            self.assertNotIn(forbidden, unit)


class RecorderProcessTest(unittest.TestCase):
    def test_terminal_signals_reach_recorder_once_and_flush(self):
        for sig in (signal.SIGINT, signal.SIGTERM):
            with self.subTest(signal=sig), tempfile.TemporaryDirectory() as temporary:
                directory = Path(temporary)
                fake = directory / "fake-perfetto"
                fake.write_text(f'''#!{sys.executable}
import os, signal, sys, time
from pathlib import Path
output = Path(sys.argv[-1])
def stop(signum, frame):
    with output.open("a") as stream:
        stream.write(str(signum) + "\\n")
    time.sleep(0.1)
    with output.open("a") as stream:
        stream.write("flushed\\n")
    sys.exit(0)
signal.signal(signal.SIGINT, stop)
signal.signal(signal.SIGTERM, stop)
signal.alarm(5)
print("ready", flush=True)
while True:
    time.sleep(0.1)
''')
                fake.chmod(0o700)
                output = directory / "trace"
                runner = ("import os, runpy; from pathlib import Path; "
                          f"m = runpy.run_path({str(ROOT / 'bin/wfde-perfetto')!r}); "
                          f"m['record']({str(fake)!r}, os.environ.copy(), "
                          f"Path({temporary!r}), Path({str(output)!r}), 15, 32)")
                with subprocess.Popen([sys.executable, "-c", runner], stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE, start_new_session=True) as process:
                    try:
                        readable, _, _ = select.select([process.stdout], [], [], 5)
                        self.assertTrue(readable, "private fixture did not become ready")
                        self.assertEqual(process.stdout.readline(), b"ready\n")
                        # Simulate terminal delivery to the helper's foreground group.
                        os.killpg(process.pid, sig)
                        _, stderr = process.communicate(timeout=5)
                        self.assertEqual(process.returncode, 0, stderr.decode())
                        self.assertEqual(output.read_text(), f"{sig}\nflushed\n")
                        self.assertEqual(list(directory.glob("*.pbtxt")), [])
                    finally:
                        if process.poll() is None:
                            process.kill()
                            process.wait()


if __name__ == "__main__":
    unittest.main()
