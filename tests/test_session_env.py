import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from wfde.common import session_env as E

ROOT = Path(__file__).resolve().parents[1]


class SessionEnvTest(unittest.TestCase):
    def test_parse(self):
        text = """
# comment
WLR_RENDERER=vulkan
export MOZ_ENABLE_WAYLAND = 1
PATH=$HOME/bin:${PATH}
GREETING="hello $USER"
LITERAL='$NOT_EXPANDED'
LATER=$WLR_RENDERER-x
EMPTY=
"""
        variables, warnings = E.parse(text, {"HOME": "/h", "PATH": "/usr/bin", "USER": "u"})
        self.assertEqual(variables, [
            ("WLR_RENDERER", "vulkan"), ("MOZ_ENABLE_WAYLAND", "1"), ("PATH", "/h/bin:/usr/bin"),
            ("GREETING", "hello u"), ("LITERAL", "$NOT_EXPANDED"), ("LATER", "vulkan-x"), ("EMPTY", "")])
        self.assertEqual(warnings, [])

    def test_refuses_session_variables_and_bad_lines(self):
        text = "WAYLAND_DISPLAY=x\nWAYFIRE_PLUGIN_PATH=/tmp\nDBUS_SESSION_BUS_ADDRESS=x\n1BAD=x\nno equals\nOK=1\n"
        variables, warnings = E.parse(text, {})
        self.assertEqual(variables, [("OK", "1")])
        self.assertEqual(len(warnings), 5)
        self.assertIn("line 1: WAYLAND_DISPLAY is managed", warnings[0])
        self.assertIn("line 4: expected NAME=VALUE", warnings[3])

    def test_qt_widget_style_is_managed(self):
        variables, warnings = E.parse("QT_STYLE_OVERRIDE=breeze\nUNION_STYLE_NAME=breeze\n"
                                      "QT_QUICK_CONTROLS_STYLE=Basic\nQT_QPA_PLATFORM=wayland", {})
        self.assertEqual(variables, [("QT_QPA_PLATFORM", "wayland")])
        self.assertEqual(len(warnings), 3)

    def test_session_selects_union_only_when_installed(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp = Path(directory)
            (tmp / "backend").touch()
            launcher = (ROOT / "bin/wfde-session").read_text()
            for token, value in {"wfde_config_backend": "backend", "qt6_plugindir": "plugins",
                                 "union_styledir": "styles", "datadir": "data", "libexecdir": "libexec"}.items():
                launcher = launcher.replace(f"@{token}@", str(tmp / value))
            (tmp / "wfde-session").write_text(launcher)
            commands = {
                "python3": f'#!/bin/sh\nif [ "$2" = wfde.common.session_env ]; then exec "{sys.executable}" "$@"; fi\n'
                           f'if [ "$1" = "{tmp}/libexec/wfde-session-lifetime.py" ]; then '
                           'printf "<%s> <%s> <%s>\\n" "$QT_STYLE_OVERRIDE" "$UNION_STYLE_NAME" "$QT_QUICK_CONTROLS_STYLE"; fi\n',
                "systemctl": "#!/bin/sh\nexit 0\n",
            }
            for name, script in commands.items():
                (tmp / name).write_text(script)
                (tmp / name).chmod(0o755)
            (tmp / "wfde").mkdir()
            (tmp / "data/labwc").mkdir(parents=True)
            for name in ("rc.xml", "autostart"):
                (tmp / "data/labwc" / name).touch()
            (tmp / "wfde/environment").write_text("QT_STYLE_OVERRIDE=fusion\nUNION_STYLE_NAME=breeze\n"
                                                   "QT_QUICK_CONTROLS_STYLE=Basic\n")
            env = {"PATH": f"{tmp}:/usr/bin:/bin", "PYTHONPATH": str(ROOT), "DBUS_SESSION_BUS_ADDRESS": "unused",
                   "XDG_CONFIG_HOME": str(tmp), "QT_STYLE_OVERRIDE": "windows", "UNION_STYLE_NAME": "other",
                   "QT_QUICK_CONTROLS_STYLE": "Basic"}

            def run():
                return subprocess.run(["sh", str(tmp / "wfde-session")], env=env, capture_output=True,
                                      text=True, check=True).stdout.strip()

            self.assertEqual(run(), "<> <> <>")
            for path in ("plugins/styles/UnionWidgetsStyle.so", "styles/breeze/contents/css/style.css",
                         "styles/wfde-win11/contents/css/style.css"):
                file = tmp / path
                file.parent.mkdir(parents=True, exist_ok=True)
                file.touch()
            self.assertEqual(run(), "<union> <wfde-win11> <org.kde.union>")
            (tmp / "plugins/styles/libwfde-union.so").touch()
            self.assertEqual(run(), "<wfde-union> <wfde-win11> <org.kde.union>")

    def test_refuses_labwc_session_policy(self):
        names = ["WFDE_COMPOSITOR", "WFDE_LABWC_CONFIG", "LABWC_PID", "LABWC_CONFIG_DIR", "XDG_SESSION_ID"]
        variables, warnings = E.parse("\n".join(f"{name}=override" for name in names), {})
        self.assertEqual(variables, [])
        self.assertEqual(len(warnings), len(names))

    def test_shell_round_trip_never_executes(self):
        with tempfile.TemporaryDirectory() as directory:
            marker = Path(directory) / "executed"
            env_file = Path(directory) / "environment"
            env_file.write_text(
                f"A='it''s'\nB=$(touch {marker})\nC=`touch {marker}`; touch {marker}\n"
                f"D=\"double \\\"quoted\\\"\"\nE=tab\there\n")
            script = (f'out=$({sys.executable} -m wfde.common.session_env "$1") && eval "$out"; '
                      'printf "%s\\n" "$A" "$B" "$C" "$D" "$E" "$WFDE_SESSION_VARS"')
            result = subprocess.run(["sh", "-c", script, "sh", str(env_file)], cwd=ROOT, capture_output=True,
                                    text=True, check=True, env={**os.environ, "PYTHONPATH": str(ROOT)})
            self.assertFalse(marker.exists(), "values must never be executed")
            lines = result.stdout.splitlines()
            self.assertEqual(lines[1], f"$(touch {marker})")
            self.assertEqual(lines[2], f"`touch {marker}`; touch {marker}")
            self.assertEqual(lines[4], "tab\there")
            self.assertEqual(lines[5], "A B C D E")

    def test_missing_file_exports_nothing(self):
        result = subprocess.run([sys.executable, "-m", "wfde.common.session_env", "/nonexistent/environment"],
                                cwd=ROOT, capture_output=True, text=True, check=True)
        self.assertEqual(result.stdout.strip(), "export WFDE_SESSION_VARS=''")
        self.assertEqual(result.stderr, "")

    def test_session_start_imports_each_variable_once(self):
        # systemctl import-environment fails outright on a repeated name, which left
        # the session without a shell when the user's environment file set QT_QPA_PLATFORM.
        with tempfile.TemporaryDirectory() as directory:
            bin_dir = Path(directory)
            log = bin_dir / "log"
            fake = ('#!/bin/sh\n'
                    'printf "%s\\n" "$*" >> "$LOG"\n'
                    '[ "$2" = import-environment ] || exit 0\n'
                    'shift 2\n'
                    '[ "$(printf "%s\\n" "$@" | sort | uniq -d)" = "" ]\n')
            for name, body in (("systemctl", fake), ("dbus-update-activation-environment", "#!/bin/sh\n")):
                (bin_dir / name).write_text(body)
                (bin_dir / name).chmod(0o755)
            env = {"PATH": f"{bin_dir}:/usr/bin:/bin", "LOG": str(log),
                   "QT_QPA_PLATFORM": "wayland", "WFDE_SESSION_VARS": "QT_QPA_PLATFORM WLR_RENDERER"}
            result = subprocess.run(["sh", str(ROOT / "session/wfde-session-start")], env=env,
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            calls = log.read_text().splitlines()
            imported = next(c for c in calls if c.startswith("--user import-environment")).split()[2:]
            self.assertEqual(imported.count("QT_QPA_PLATFORM"), 1)
            self.assertIn("WLR_RENDERER", imported)
            self.assertIn("QT_STYLE_OVERRIDE", imported)
            self.assertIn("UNION_STYLE_NAME", imported)
            self.assertIn("QT_QUICK_CONTROLS_STYLE", imported)
            self.assertEqual(calls[-1], "--user start wfde-session.target")


if __name__ == "__main__":
    unittest.main()
