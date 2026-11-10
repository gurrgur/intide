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


if __name__ == "__main__":
    unittest.main()
