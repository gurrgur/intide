"""Run taskbar logo checks on an explicitly supplied isolated GTK4 display."""
import os
from pathlib import Path
import subprocess
import sys
import unittest


class TaskbarLogoTest(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("WFDE_GTK4_BROADWAY_DISPLAY"),
                         "requires isolated GTK4 Broadway display")
    def test_taskbar_logo(self):
        subprocess.run([sys.executable, str(Path(__file__).with_name("taskbar_logo_gtk4.py"))],
                       check=True, env={**os.environ, "GDK_BACKEND": "broadway",
                                        "BROADWAY_DISPLAY": os.environ["WFDE_GTK4_BROADWAY_DISPLAY"]})
