"""No compositor, D-Bus daemon, systemd instance, or installed agent is used."""
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parent.parent


def running(pid):
    try:
        # A terminated orphan can briefly remain a zombie until init reaps it.
        return Path(f"/proc/{pid}/stat").read_text().split(") ", 1)[1].split()[0] != "Z"
    except FileNotFoundError:
        return False


class SessionLifetimeTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        self.bin = self.directory / "bin"
        self.bin.mkdir()
        self.libexec = self.directory / "libexec"
        self.libexec.mkdir()
        shutil.copy(ROOT / "session/wfde-session-lifetime.py", self.libexec)
        self.pids = []
        self.addCleanup(self.cleanup_processes)
        worker = f"#!{sys.executable}\n" + '''import os, pathlib, signal, subprocess, sys, time
name = pathlib.Path(sys.argv[0]).name
root = pathlib.Path(os.environ["TEST_ROOT"])
with (root / (name + ".pids")).open("a") as stream:
    stream.write(str(os.getpid()) + "\\n")
if name == "dex":
    subprocess.Popen([str(root / "bin/dex-child")])
if name == "dex-child":
    signal.signal(signal.SIGTERM, signal.SIG_IGN)
while True:
    time.sleep(0.05)
'''
        for name in ("polkit", "dex", "dex-child", "wfde-shell", "kanshi-controller"):
            self.script(name, worker)
        starter = (ROOT / "session/wfde-session-start").read_text()
        for path in ("/usr/lib/polkit-gnome/polkit-gnome-authentication-agent-1",
                     "/usr/lib/policykit-1-gnome/polkit-gnome-authentication-agent-1",
                     "/usr/libexec/polkit-gnome-authentication-agent-1"):
            starter = starter.replace(path, str(self.bin / "polkit"))
        (self.libexec / "wfde-session-start").write_text(starter)
        self.launcher = self.directory / "wfde-session"
        self.launcher.write_text((ROOT / "bin/wfde-session").read_text().replace(
            "@libexecdir@", str(self.libexec)).replace("@datadir@", str(ROOT / "data")))
        self.script("systemctl", '#!/bin/sh\n[ "$2" != show-environment ]\n')
        self.script("dbus-update-activation-environment", '#!/bin/sh\nexit 0\n')
        self.script("python3", '#!/bin/sh\n'
                    '[ "$2" = wfde.common.session_styles ] && exit 0\n'
                    '[ "$2" = wfde.common.theme ] && exit 0\n'
                    'if [ "$2" = wfde.common.display_backend ]; then\n'
                    ' [ "$3" = run-kanshi ] && exec "$TEST_ROOT/bin/kanshi-controller"\n'
                    ' exit 0\nfi\n'
                    f'exec {sys.executable} "$@"\n')
        self.env = dict(os.environ, TEST_ROOT=str(self.directory),
                        STARTER=str(self.libexec / "wfde-session-start"),
                        PATH=str(self.bin) + ":" + os.environ["PATH"],
                        XDG_CONFIG_HOME=str(self.directory / "config"), HOME=str(self.directory),
                        PYTHONPATH=str(ROOT), DBUS_SESSION_BUS_ADDRESS="persistent-existing-bus")

    def script(self, name, content):
        path = self.bin / name
        path.write_text(content)
        path.chmod(0o700)

    def cleanup_processes(self):
        for path in self.directory.glob("*.pids"):
            self.pids.extend(int(pid) for pid in path.read_text().splitlines())
        for pid in self.pids:
            if running(pid):
                try:
                    os.kill(pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass

    def wait_for(self, predicate):
        deadline = time.monotonic() + 6
        while time.monotonic() < deadline:
            if predicate():
                return
            time.sleep(0.02)
        self.fail("timed out waiting for fake session processes")

    def test_logout_kills_fallback_group_and_stops_respawning_on_existing_bus(self):
        self.script("labwc", f"#!{sys.executable}\n" + '''import os, pathlib, subprocess, time
root = pathlib.Path(os.environ["TEST_ROOT"])
# Match labwc: detached autostart is NOT killed or waited for on logout.
env = dict(os.environ, LABWC_PID=str(os.getpid()), WAYLAND_DISPLAY="wayland-fake")
subprocess.Popen(["sh", os.environ["STARTER"]], env=env, start_new_session=True)
while not (root / "logout").exists():
    time.sleep(0.02)
''')
        # A process outside the fallback group must not be touched.
        unrelated = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(60)"])
        def stop_unrelated():
            if unrelated.poll() is None:
                unrelated.kill()
            unrelated.wait(timeout=3)
        self.addCleanup(stop_unrelated)
        session = subprocess.Popen(["sh", str(self.launcher)], env=self.env,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        def stop_session():
            (self.directory / "logout").touch()
            session.communicate(timeout=6)
        self.addCleanup(stop_session)
        names = ("polkit", "dex", "dex-child", "wfde-shell", "kanshi-controller")
        self.wait_for(lambda: all((self.directory / (name + ".pids")).exists() for name in names))
        shell_pids = self.directory / "wfde-shell.pids"
        os.kill(int(shell_pids.read_text().splitlines()[0]), signal.SIGTERM)
        self.wait_for(lambda: len(shell_pids.read_text().splitlines()) >= 2)
        (self.directory / "logout").touch()
        stdout, stderr = session.communicate(timeout=6)
        self.assertEqual(session.returncode, 0, stderr.decode())
        pids = [int(pid) for name in names
                for pid in (self.directory / (name + ".pids")).read_text().splitlines()]
        self.wait_for(lambda: not any(running(pid) for pid in pids))
        count = shell_pids.read_text()
        # Longer than the fallback loop's restart delay.
        time.sleep(1.1)
        self.assertEqual(shell_pids.read_text(), count)
        self.assertIsNone(unrelated.poll())
        unrelated.terminate()
        unrelated.wait(timeout=3)

    def test_late_autostart_fails_closed_after_compositor_exit(self):
        self.script("labwc", '#!/bin/sh\nprintf "%s" "$LABWC_WFDE_SESSION_SOCKET" > "$TEST_ROOT/socket"\n')
        result = subprocess.run(["sh", str(self.launcher)], env=self.env,
                                capture_output=True, timeout=6)
        self.assertEqual(result.returncode, 0, result.stderr.decode())
        self.env["LABWC_WFDE_SESSION_SOCKET"] = (self.directory / "socket").read_text()
        result = subprocess.run(["sh", str(self.libexec / "wfde-session-start")],
                                env=self.env, capture_output=True, timeout=3)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(list(self.directory.glob("*.pids")))


if __name__ == "__main__":
    unittest.main()
