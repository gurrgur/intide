"""Exercise real watchdog on private fake Wayland protocol server; no desktop IPC."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from intide.common import display_backend as backend
from tests.labwc_support import helper

ROOT = Path(__file__).resolve().parent.parent
TRANSFORMS = ("normal", "90", "180", "270", "flipped", "flipped-90", "flipped-180", "flipped-270")


def request(output):
    """Native enumeration to the exact protocol request (Hz -> mHz)."""
    mode = next((m for m in output["modes"] if m.get("current")), None) or output["modes"][0]
    return dict(name=output["name"], enabled=output["enabled"], width=mode["width"], height=mode["height"],
                refresh=round(mode["refresh"] * 1000), x=output["position"]["x"], y=output["position"]["y"],
                scale=output["scale"], transform=TRANSFORMS.index(output["transform"]), vrr=output["adaptive_sync"])


def profile(outputs):
    """The kanshi profile intide-helper writes for these outputs."""
    return subprocess.run([helper(), "display-profile"], input=json.dumps(outputs), capture_output=True,
                          text=True, check=True).stdout


class NativeDisplayTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not shutil.which("wayland-scanner") or not shutil.which("cc"):
            raise unittest.SkipTest("C compiler and wayland-scanner required")
        if subprocess.run(["pkg-config", "--exists", "wayland-client", "wayland-server", "json-c"]).returncode:
            raise unittest.SkipTest("Wayland/json-c development files required")
        cls.build = tempfile.TemporaryDirectory(prefix="intide-display-build-")
        cls.addClassCleanup(cls.build.cleanup)
        directory = Path(cls.build.name)
        xml = ROOT / "native/display/wlr-output-management-unstable-v1.xml"
        for kind, name in (("client-header", "wlr-output-management-unstable-v1-client-protocol.h"),
                           ("server-header", "server.h"), ("private-code", "protocol.c")):
            subprocess.run(["wayland-scanner", kind, str(xml), str(directory / name)], check=True)
        for source, binary, package in (("native/display/display-helper.c", "helper", "wayland-client"),
                                        ("tests/display_mock_compositor.c", "server", "wayland-server")):
            flags = subprocess.check_output(["pkg-config", "--cflags", "--libs", package, "json-c"], text=True).split()
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-DPREVIEW_TIMEOUT_MS=800",
                            "-I" + str(directory), str(ROOT / source), str(directory / "protocol.c"),
                            *flags, "-lm", "-o", str(directory / binary)], check=True)
        cls.helper = str(directory / "helper")
        cls.server_binary = str(directory / "server")

    def setUp(self):
        self.runtime = tempfile.TemporaryDirectory(prefix="intide-output-test-")
        self.addCleanup(self.runtime.cleanup)
        self.log = Path(self.runtime.name) / "applies"
        self.env = {**os.environ, "XDG_RUNTIME_DIR": self.runtime.name}

    def start(self, behavior="normal"):
        self.server = subprocess.Popen([self.server_binary, behavior, str(self.log)], env=self.env,
                                       stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        self.addCleanup(self.cleanup_process, self.server)
        # Server ready line is not JSON.
        import select
        self.assertTrue(select.select([self.server.stdout], [], [], 5)[0])
        self.env["WAYLAND_DISPLAY"] = self.server.stdout.readline().decode().strip()
        self.assertTrue(self.env["WAYLAND_DISPLAY"])
        child = subprocess.Popen([self.helper, "--preview"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE, env=self.env, bufsize=0)
        self.addCleanup(self.cleanup_process, child)
        baseline = backend.receive(child.stdout, 5)
        expected = [request(o) for o in baseline]
        desired = [dict(expected[0], x=100, y=40, scale=1.25, transform=1, vrr=True)]
        return child, {"action": "apply", "expected": expected, "outputs": desired}

    @staticmethod
    def cleanup_process(child):
        if child.poll() is None:
            child.terminate()
            try:
                child.wait(timeout=3)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait(timeout=3)
        for stream in (child.stdin, child.stdout, child.stderr):
            if stream:
                stream.close()

    def positions(self):
        return [int(line.split()[0]) for line in self.log.read_text().splitlines()] if self.log.exists() else []

    def test_apply_enumerates_real_state_and_keep(self):
        child, command = self.start()
        backend.send(child.stdin, command)
        result = backend.checked(backend.receive(child.stdout))
        output = result["outputs"][0]
        self.assertEqual(output["position"], {"x": 100, "y": 40})
        self.assertEqual((output["scale"], output["transform"], output["adaptive_sync"]), (1.25, "90", True))
        backend.send(child.stdin, {"action": "keep"})
        backend.checked(backend.receive(child.stdout))
        self.assertEqual(child.wait(timeout=3), 0)
        self.assertEqual(self.positions(), [100])

    def test_explicit_revert(self):
        child, command = self.start()
        backend.send(child.stdin, command)
        backend.checked(backend.receive(child.stdout))
        backend.send(child.stdin, {"action": "revert"})
        backend.checked(backend.receive(child.stdout))
        self.assertEqual(child.wait(timeout=3), 0)
        self.assertEqual(self.positions(), [100, 0])

    def test_settings_crash_pipe_eof_reverts(self):
        child, command = self.start()
        backend.send(child.stdin, command)
        backend.checked(backend.receive(child.stdout))
        child.stdin.close()
        self.assertEqual(child.wait(timeout=3), 0)
        self.assertEqual(self.positions(), [100, 0])

    def test_monotonic_timeout_reverts_without_parent_command(self):
        child, command = self.start()
        backend.send(child.stdin, command)
        backend.checked(backend.receive(child.stdout))
        self.assertEqual(child.wait(timeout=3), 0)
        self.assertEqual(self.positions(), [100, 0])

    def test_partial_apply_failure_rolls_back(self):
        child, command = self.start("partial-fail")
        backend.send(child.stdin, command)
        result = backend.receive(child.stdout)
        self.assertEqual(result["result"], "error")
        self.assertIn("previous settings restored", result["error"])
        self.assertEqual(child.wait(timeout=3), 0)
        self.assertEqual(self.positions(), [100, 0])

    def test_hotplug_during_test_rejects_before_any_apply(self):
        child, command = self.start("add-during-test")
        backend.send(child.stdin, command)
        result = backend.receive(child.stdout)
        self.assertEqual(result["result"], "error")
        self.assertIn("Displays changed during test", result["error"])
        self.assertEqual(child.wait(timeout=3), 0)
        self.assertEqual(self.positions(), [])

    def test_partial_apply_and_failed_rollback_never_report_safe_exit(self):
        child, command = self.start("partial-rollback-fail")
        backend.send(child.stdin, command)
        result = backend.receive(child.stdout)
        self.assertEqual(result["result"], "error")
        self.assertIn("rollback incomplete", result["error"])
        self.assertEqual(child.wait(timeout=3), 2)
        self.assertEqual(self.positions(), [100])

    def test_rollback_retries_current_serial_after_cancel(self):
        child, command = self.start("cancel-rollback-once")
        backend.send(child.stdin, command)
        backend.checked(backend.receive(child.stdout))
        backend.send(child.stdin, {"action": "revert"})
        backend.checked(backend.receive(child.stdout))
        self.assertEqual(child.wait(timeout=3), 0)
        self.assertEqual(self.positions(), [100, 0])

    def test_generated_profile_parses_and_applies_in_real_kanshi(self):
        if not shutil.which("kanshi"):
            self.skipTest("kanshi not installed")
        child, _ = self.start()
        child.stdin.close()
        child.wait(timeout=3)
        queried = subprocess.run([self.helper, "--query"], env=self.env, capture_output=True, check=True, timeout=3)
        outputs = json.loads(queried.stdout)
        outputs[0].update(position={"x": 100, "y": 40}, scale=1.25, transform="90", adaptive_sync=True)
        confirmed = Path(self.runtime.name) / "confirmed.kanshi"
        confirmed.write_text(profile(outputs))
        daemon = subprocess.Popen(["kanshi", "-c", str(confirmed)], env=self.env, stderr=subprocess.PIPE)
        self.addCleanup(self.cleanup_process, daemon)
        self.assertEqual(backend.receive(self.server.stdout, 5)["x"], 100)
        self.assertIsNone(daemon.poll())
        self.assertEqual(self.positions(), [100])

    def test_failed_rollback_is_nonzero_not_success(self):
        child, command = self.start("rollback-fail")
        backend.send(child.stdin, command)
        backend.checked(backend.receive(child.stdout))
        backend.send(child.stdin, {"action": "revert"})
        result = backend.receive(child.stdout)
        self.assertEqual(result["result"], "error")
        self.assertIn("Rollback incomplete", result["error"])
        self.assertEqual(child.wait(timeout=3), 2)
        self.assertEqual(self.positions(), [100])

    def test_test_rejection_serial_cancel_and_vrr_never_apply(self):
        for behavior in ("reject-test", "cancel", "reject-vrr"):
            with self.subTest(behavior=behavior):
                child, command = self.start(behavior)
                backend.send(child.stdin, command)
                self.assertEqual(backend.receive(child.stdout)["result"], "error")
                self.assertEqual(child.wait(timeout=3), 0)
                self.assertEqual(self.positions(), [])
                self.cleanup_process(self.server)

    def test_stale_snapshot_and_unadvertised_modes_rejected(self):
        for mutation in ("expected", "outputs"):
            with self.subTest(mutation=mutation):
                child, command = self.start()
                command[mutation][0]["width"] = 1234
                backend.send(child.stdin, command)
                self.assertEqual(backend.receive(child.stdout)["result"], "error")
                self.assertEqual(child.wait(timeout=3), 0)
                self.assertEqual(self.positions(), [])
                self.cleanup_process(self.server)

    def managed_worker(self, real_kanshi=False):
        child, command = self.start()
        child.stdin.close()
        child.wait(timeout=3)
        executable = Path(self.runtime.name) / "kanshi"
        executable.write_text(
            "#!/usr/bin/env python3\nimport json, os, signal, sys, subprocess\n"
            "from pathlib import Path\n"
            "child=None\n"
            "def stop(*args):\n"
            " if child is not None: child.terminate(); child.wait(timeout=3)\n"
            " print(json.dumps({'event':'stopped'}),flush=True); sys.exit(0)\n"
            "signal.signal(signal.SIGTERM,stop)\n"
            "if os.environ.get('INTIDE_TEST_REAL_KANSHI'):\n"
            " child=subprocess.Popen([os.environ['INTIDE_TEST_REAL_KANSHI'],*sys.argv[1:]])\n"
            "print(json.dumps({'event':'started','pid':os.getpid(),'profile':Path(sys.argv[2]).read_text()}),flush=True)\n"
            "while True: signal.pause()\n")
        executable.chmod(0o700)
        env = {**self.env, "PYTHONPATH": str(ROOT), "INTIDE_DISPLAY_HELPER": self.helper, "INTIDE_HELPER": helper(),
               "XDG_CONFIG_HOME": str(Path(self.runtime.name) / "config"),
               "PATH": self.runtime.name + os.pathsep + os.environ["PATH"]}
        import sys
        if real_kanshi:
            actual_kanshi = shutil.which("kanshi")
            if not actual_kanshi:
                self.skipTest("kanshi not installed")
            env["INTIDE_TEST_REAL_KANSHI"] = actual_kanshi
            initial = json.loads(subprocess.check_output([self.helper, "--query"], env=self.env, timeout=3))
            config = Path(env["XDG_CONFIG_HOME"]) / "intide/labwc/outputs.kanshi"
            config.parent.mkdir(parents=True)
            config.write_text("# Last confirmed layout\n" + profile(initial))
        self.worker_env = env
        self.preview_command = command
        controller = subprocess.Popen([helper(), "run-kanshi"],
                                      env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        self.addCleanup(self.cleanup_process, controller)
        self.assertEqual(backend.receive(controller.stdout, 5)["event"], "started")
        if real_kanshi:
            self.assertEqual(backend.receive(self.server.stdout)["x"], 0)
        worker = subprocess.Popen([helper(), "display-worker"], env=env,
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        self.addCleanup(self.cleanup_process, worker)
        backend.send(worker.stdin, command)
        backend.checked(backend.receive(worker.stdout))
        self.assertEqual(backend.receive(controller.stdout)["event"], "stopped")
        self.assertEqual(backend.receive(self.server.stdout)["x"], 100)
        return worker, controller, Path(env["XDG_CONFIG_HOME"]) / "intide/labwc/outputs.kanshi"

    def test_worker_keep_persists_then_resumes_owned_kanshi(self):
        worker, controller, config = self.managed_worker()
        backend.send(worker.stdin, {"action": "persist"})
        backend.checked(backend.receive(worker.stdout))
        backend.send(worker.stdin, {"action": "keep"})
        backend.checked(backend.receive(worker.stdout))
        self.assertEqual(backend.receive(controller.stdout)["event"], "started")
        self.assertEqual(worker.wait(timeout=3), 0)
        self.assertIn("position 100,40", config.read_text())
        self.assertFalse(config.with_suffix(".preview-backup").exists())
        self.assertEqual(self.positions(), [100])

    def test_settings_eof_rolls_back_file_and_hardware_then_resumes(self):
        worker, controller, config = self.managed_worker()
        original = config.read_bytes()
        backend.send(worker.stdin, {"action": "persist"})
        backend.checked(backend.receive(worker.stdout))
        worker.stdin.close()
        self.assertEqual(backend.receive(self.server.stdout)["x"], 0)
        self.assertEqual(backend.receive(controller.stdout)["event"], "started")
        self.assertEqual(worker.wait(timeout=3), 0)
        self.assertEqual(config.read_bytes(), original)
        self.assertFalse(config.with_suffix(".preview-backup").exists())

    def test_worker_sigkill_native_rolls_back_without_daemon_race(self):
        worker, controller, config = self.managed_worker()
        backend.send(worker.stdin, {"action": "persist"})
        backend.checked(backend.receive(worker.stdout))
        worker.kill()
        worker.wait(timeout=3)
        self.assertEqual(backend.receive(self.server.stdout)["x"], 0)
        # No explicit safe resume: controller intentionally leaves kanshi stopped.
        import select
        self.assertFalse(select.select([controller.stdout], [], [], 0.2)[0])
        self.assertTrue(config.with_suffix(".preview-backup").exists())
        self.assertEqual(self.positions(), [100, 0])

    def crashed_persistence(self):
        worker, controller, config = self.managed_worker(real_kanshi=True)
        confirmed = config.read_bytes()
        backend.send(worker.stdin, {"action": "persist"})
        backend.checked(backend.receive(worker.stdout))
        self.assertNotEqual(config.read_bytes(), confirmed)
        worker.kill()
        worker.wait(timeout=3)
        self.assertEqual(backend.receive(self.server.stdout)["x"], 0)
        # Wait for native exit/lock release, not merely its first rollback event.
        import fcntl, hashlib
        token = hashlib.sha256(self.worker_env["WAYLAND_DISPLAY"].encode()).hexdigest()[:16]
        lock = Path(self.worker_env["XDG_RUNTIME_DIR"]) / f"intide-displays-{token}.sock.lock"
        with open(lock, "a") as f:
            fcntl.flock(f, fcntl.LOCK_EX)
        self.assertEqual(config.with_suffix(".preview-backup").read_bytes(), confirmed)
        return controller, config, confirmed

    def recovery_worker(self, fail_recovery=False):
        if fail_recovery:
            # A read-only profile directory makes restoring the journal fail.
            directory = Path(self.worker_env["XDG_CONFIG_HOME"]) / "intide/labwc"
            directory.chmod(0o555)
            self.addCleanup(directory.chmod, 0o755)
        child = subprocess.Popen([helper(), "display-worker"], env=self.worker_env, stdin=subprocess.PIPE,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
        self.addCleanup(self.cleanup_process, child)
        return child

    def recovered_preview(self, eof=False):
        controller, config, confirmed = self.crashed_persistence()
        child = self.recovery_worker()
        import copy
        command = copy.deepcopy(self.preview_command)
        command["outputs"][0]["x"] = 200
        backend.send(child.stdin, command)
        backend.checked(backend.receive(child.stdout))
        self.assertEqual(backend.receive(self.server.stdout)["x"], 200)
        self.assertEqual(config.read_bytes(), confirmed)
        self.assertFalse(config.with_suffix(".preview-backup").exists())
        if eof:
            child.stdin.close()
        else:
            backend.send(child.stdin, {"action": "revert"})
            backend.checked(backend.receive(child.stdout))
        self.assertEqual(backend.receive(self.server.stdout)["x"], 0)
        resumed = backend.receive(controller.stdout)
        self.assertEqual(resumed["event"], "started")
        self.assertEqual(resumed["profile"].encode(), confirmed)
        # Real kanshi, managed by the controller, applies that confirmed profile.
        self.assertEqual(backend.receive(self.server.stdout)["x"], 0)
        self.assertEqual(child.wait(timeout=3), 0)
        self.assertEqual(config.read_bytes(), confirmed)
        self.assertEqual(self.positions(), [0, 100, 0, 200, 0, 0])

    def test_persist_sigkill_new_preview_revert_resumes_only_confirmed_profile(self):
        self.recovered_preview()

    def test_persist_sigkill_new_preview_eof_resumes_only_confirmed_profile(self):
        self.recovered_preview(eof=True)

    def test_failed_stale_journal_recovery_never_resumes_kanshi(self):
        controller, config, confirmed = self.crashed_persistence()
        unconfirmed = config.read_bytes()
        child = self.recovery_worker(fail_recovery=True)
        result = backend.receive(child.stdout)
        self.assertEqual(result["result"], "error")
        self.assertTrue(result["error"])
        self.assertEqual(child.wait(timeout=3), 0)
        self.assertEqual(config.read_bytes(), unconfirmed)
        self.assertEqual(config.with_suffix(".preview-backup").read_bytes(), confirmed)
        import select
        self.assertFalse(select.select([controller.stdout], [], [], 0.2)[0])
        self.assertEqual(self.positions(), [0, 100, 0])

    def test_compositor_disconnect_reported_not_success(self):
        child, command = self.start()
        backend.send(child.stdin, command)
        backend.checked(backend.receive(child.stdout))
        self.server.terminate()
        self.server.wait(timeout=3)
        child.stdin.close()
        self.assertEqual(child.wait(timeout=3), 2)
        self.assertEqual(backend.receive(child.stdout)["result"], "error")


if __name__ == "__main__":
    unittest.main()
