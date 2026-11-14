"""Session lifecycle checks using temporary profiles and fake external commands."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parent.parent


class LabwcSessionTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        self.fakebin = self.directory / "bin"
        self.fakebin.mkdir()
        self.launcher = self.directory / "wfde-session"
        self.launcher.write_text((ROOT / "bin/wfde-session").read_text().replace(
            "@datadir@", str(ROOT / "data")).replace("@libexecdir@", str(ROOT / "session")))
        self.launcher.chmod(0o700)
        self.env = dict(os.environ, PATH=str(self.fakebin) + ":" + os.environ["PATH"],
                        HOME=str(self.directory), XDG_CONFIG_HOME=str(self.directory / "config"),
                        DBUS_SESSION_BUS_ADDRESS="test-no-real-bus", PYTHONPATH=str(ROOT),
                        RECORD=str(self.directory / "record.json"),
                        LOG=str(self.directory / "commands.log"),
                        WAYFIRE_SOCKET="stale", WFDE_WAYFIRE_CONFIG="/untrusted",
                        WAYFIRE_CONFIG_FILE="/untrusted", WAYFIRE_DEFAULT_CONFIG_BACKEND="custom",
                        WAYFIRE_PLUGIN_PATH="/untrusted", WAYFIRE_PLUGIN_XML_PATH="/untrusted",
                        WFDE_LABWC_CONFIG="/untrusted", WFDE_COMPOSITOR="wayfire", LABWC_PID="123",
                        SESSION_MANAGER="stale")
        self.script("labwc", f"#!{sys.executable}\nimport json, os, sys\n"
                    "with open(os.environ['RECORD'], 'w') as f:\n"
                    " json.dump({'args': sys.argv[1:], 'env': dict(os.environ)}, f)\n"
                    "sys.exit(int(os.environ.get('COMPOSITOR_STATUS', '0')))\n")
        self.script("python3", '#!/bin/sh\n'
                    'if [ "$2" = wfde.common.display_backend ]; then\n'
                    ' printf "displays %s\\n" "$3" >> "$LOG"\n'
                    ' exit 0\nfi\n'
                    'if [ "$2" = wfde.common.theme ]; then\n'
                    ' printf "theme %s\\n" "$3" >> "$LOG"\n'
                    ' exit 0\nfi\n'
                    'if [ "$2" = wfde.common.session_styles ]; then\n'
                    ' printf "styles %s\\n" "$3" >> "$LOG"\n'
                    ' exit 0\nfi\n'
                    f'exec {shlex.quote(sys.executable)} "$@"\n')
        self.script("systemctl", '#!/bin/sh\nprintf "systemctl %s\\n" "$*" >> "$LOG"\n')
        self.script("dbus-update-activation-environment", '#!/bin/sh\nprintf "dbus %s\\n" "$*" >> "$LOG"\n')

    def script(self, name, text):
        path = self.fakebin / name
        path.write_text(text)
        path.chmod(0o700)
        return path

    def launch(self, *args):
        return subprocess.run(["sh", str(self.launcher), *args], env=self.env,
                              capture_output=True, text=True)

    def record(self):
        return json.loads(Path(self.env["RECORD"]).read_text())

    def test_launch_seeds_separate_profile_and_preserves_wayfire(self):
        base = Path(self.env["XDG_CONFIG_HOME"]) / "wfde"
        base.mkdir(parents=True)
        wayfire = base / "wayfire.ini"
        original = "[core]\nplugins = custom move\n[output:DP-1]\nscale = 1.5\n"
        wayfire.write_text(original)
        (base / "environment").write_text("CUSTOM_VALUE=hello\nPATH=$HOME/bin:$PATH\n")
        result = self.launch("--debug")
        self.assertEqual(result.returncode, 0, result.stderr)
        record = self.record()
        config = base / "labwc"
        self.assertEqual(record["args"], ["-C", str(config), "--debug"])
        self.assertEqual(record["env"]["WFDE_COMPOSITOR"], "labwc")
        self.assertEqual(record["env"]["WFDE_LABWC_CONFIG"], str(config))
        self.assertEqual(record["env"]["LABWC_UPDATE_ACTIVATION_ENV"], "0")
        self.assertEqual(record["env"]["CUSTOM_VALUE"], "hello")
        self.assertEqual(record["env"]["PATH"], str(self.fakebin) + ":" + self.env["PATH"])
        self.assertEqual(record["env"]["XDG_CURRENT_DESKTOP"], "wfde")
        self.assertEqual(record["env"]["GNOME_DESKTOP_SESSION_ID"], "this-is-deprecated")
        for name in ("SESSION_MANAGER", "WAYFIRE_SOCKET", "WFDE_WAYFIRE_CONFIG", "LABWC_PID",
                     "WAYFIRE_CONFIG_FILE", "WAYFIRE_DEFAULT_CONFIG_BACKEND", "WAYFIRE_PLUGIN_PATH",
                     "WAYFIRE_PLUGIN_XML_PATH"):
            self.assertNotIn(name, record["env"])
        self.assertEqual(wayfire.read_text(), original)
        self.assertEqual((config / "rc.xml").read_bytes(), (ROOT / "data/labwc/rc.xml").read_bytes())
        self.assertTrue((config / "autostart").is_file())
        self.assertEqual((config.stat().st_mode & 0o777), 0o700)
        self.assertEqual(((config / "rc.xml").stat().st_mode & 0o777), 0o600)
        log = Path(self.env["LOG"]).read_text()
        self.assertIn("displays init", log)
        self.assertLess(log.index("displays init"), log.index("theme init-labwc"))
        self.assertIn("theme init-labwc", log)
        self.assertLess(log.index("theme init-labwc"), log.index("styles enable"))
        self.assertIn("styles enable", log)
        self.assertIn("styles disable", log)
        self.assertIn("stop wfde-session.target wfde-shell.service wfde-polkit-agent.service", log)
        self.assertIn("LABWC_PID LABWC_SOCKET WFDE_COMPOSITOR WFDE_LABWC_CONFIG", log)
        self.assertNotIn("start wfde-session.target", log)

    def test_theme_and_switcher_defaults(self):
        config = ET.parse(ROOT / "data/labwc/rc.xml").getroot()
        self.assertEqual(config.findtext("theme/name"), "WFDE")
        self.assertEqual(config.findtext("theme/titlebar/layout"), "icon:iconify,max,close")
        self.assertEqual(config.findtext("theme/font[@place='ActiveWindow']/size"), "9")
        switcher = config.find("windowSwitcher")
        self.assertEqual(switcher.get("preview"), "no")
        self.assertEqual(switcher.find("osd").get("style"), "thumbnail")

    def test_existing_labwc_config_is_not_overwritten_and_status_is_preserved(self):
        config = Path(self.env["XDG_CONFIG_HOME"]) / "wfde/labwc"
        config.mkdir(parents=True)
        for name in ("rc.xml", "autostart"):
            (config / name).write_text("custom content\n")
        self.env["COMPOSITOR_STATUS"] = "7"
        self.assertEqual(self.launch().returncode, 7)
        for name in ("rc.xml", "autostart"):
            self.assertEqual((config / name).read_text(), "custom content\n")
        self.assertIn("styles disable", Path(self.env["LOG"]).read_text())

    def test_dbus_reexec_loads_environment_once(self):
        self.env.pop("DBUS_SESSION_BUS_ADDRESS")
        self.env["XDG_RUNTIME_DIR"] = str(self.directory)  # no bus socket: re-exec
        base = Path(self.env["XDG_CONFIG_HOME"]) / "wfde"
        base.mkdir(parents=True)
        (base / "environment").write_text("PATH=$HOME/bin:$PATH\n")
        self.script("dbus-run-session", '#!/bin/sh\nshift\n'
                    'export DBUS_SESSION_BUS_ADDRESS=test-reexec\nexec "$@"\n')
        result = self.launch("--verbose")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.record()["env"]["PATH"], str(self.fakebin) + ":" + self.env["PATH"])
        self.assertEqual(self.record()["env"]["DBUS_SESSION_BUS_ADDRESS"], "test-reexec")

    def test_profile_creation_failure_does_not_start_compositor_or_services(self):
        config = Path(self.env["XDG_CONFIG_HOME"])
        config.write_text("not a directory")
        self.assertNotEqual(self.launch().returncode, 0)
        self.assertFalse(Path(self.env["RECORD"]).exists())
        self.assertFalse(Path(self.env["LOG"]).exists())

    def test_relative_config_home_uses_home(self):
        self.env["XDG_CONFIG_HOME"] = "relative"
        self.assertEqual(self.launch().returncode, 0)
        self.assertEqual(self.record()["args"], ["-C", str(self.directory / ".config/wfde/labwc")])

    def test_info_never_creates_profiles_or_stops_services(self):
        self.assertIn("managed by WFDE", self.launch("--help").stdout)
        self.assertFalse(Path(self.env["RECORD"]).exists())
        self.assertEqual(self.launch("--version").returncode, 0)
        self.assertEqual(self.record()["args"], ["--version"])
        self.assertFalse(Path(self.env["XDG_CONFIG_HOME"]).exists())
        self.assertFalse(Path(self.env["LOG"]).exists())

    def test_reject_configuration_and_startup_overrides_before_side_effects(self):
        for args in (("-c", "custom"), ("--config=custom",), ("-Ccustom",),
                     ("--config-dir", "custom"), ("--startup=custom",), ("-s", "custom"),
                     ("--session", "custom"), ("--merge-config",), ("--reconfigure",),
                     ("--exit",), ("--", "-c", "custom"), ("-B", "custom")):
            with self.subTest(args=args):
                result = self.launch(*args)
                self.assertEqual(result.returncode, 2)
                self.assertIn("managed by WFDE", result.stderr)
        self.assertFalse(Path(self.env["RECORD"]).exists())
        self.assertFalse(Path(self.env["XDG_CONFIG_HOME"]).exists())
        self.assertFalse(Path(self.env["LOG"]).exists())

    def test_autostart_publishes_environment_before_starting_services(self):
        starter = ROOT / "session/wfde-session-start"
        self.env.update(WAYLAND_DISPLAY="wayland-test", LABWC_PID="456", WFDE_COMPOSITOR="labwc")
        subprocess.run(["sh", str(starter)], env=self.env, check=True, capture_output=True)
        lines = Path(self.env["LOG"]).read_text().splitlines()
        publish = next(i for i, line in enumerate(lines) if line.startswith("systemctl --user import-environment"))
        start = lines.index("systemctl --user start wfde-session.target")
        self.assertLess(publish, start)
        self.assertIn("LABWC_PID LABWC_SOCKET WFDE_COMPOSITOR WFDE_LABWC_CONFIG", lines[publish])
        self.assertIn("systemctl --user stop wfde-shell.service wfde-polkit-agent.service wfde-kanshi.service", lines)
        autostart = (ROOT / "data/labwc/autostart").read_text()
        self.assertIn("exec @libexecdir@/wfde-session-start", autostart)

    def test_default_bindings_use_existing_shell_actions_and_native_window_actions(self):
        config = ET.parse(ROOT / "data/labwc/rc.xml").getroot()
        bindings = config.findall("keyboard/keybind")
        self.assertEqual(len({binding.attrib["key"] for binding in bindings}), len(bindings))
        ctl = (ROOT / "bin/wfde-ctl").read_text()
        for action in config.findall("keyboard/keybind/action[@name='Execute']"):
            command = shlex.split(action.attrib["command"])
            self.assertEqual(command[0], "wfde-ctl")
            self.assertIn(command[1], ctl)
        for name in ("NextWindow", "PreviousWindow", "Close", "Maximize", "UnMaximize",
                     "SnapToEdge", "ToggleShowDesktop", "GoToDesktop", "PerformanceInspector"):
            self.assertIsNotNone(config.find(f"keyboard/keybind/action[@name='{name}']"))
        inspector = config.find("keyboard/keybind[@key='C-S-i']/action")
        self.assertIsNotNone(inspector)
        self.assertEqual(inspector.attrib["name"], "PerformanceInspector")


if __name__ == "__main__":
    unittest.main()
