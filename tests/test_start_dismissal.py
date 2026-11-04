"""Run GTK4 checks separately from the GTK3 lock tests; never use the live desktop.

Start gtk4-broadwayd on an unused display, then run with
WFDE_GTK4_BROADWAY_DISPLAY=:89 python -m unittest discover -s tests
(see test_lock_input.py for the separate GTK3 display).
"""
import os
from pathlib import Path
import subprocess
import sys
import unittest


class StartDismissalTest(unittest.TestCase):
    @unittest.skipUnless(os.environ.get("WFDE_GTK4_BROADWAY_DISPLAY"),
                         "requires isolated GTK4 Broadway display")
    def test_gtk4_dismissal(self):
        subprocess.run([sys.executable, str(Path(__file__).with_name("start_dismissal_gtk4.py"))],
                       check=True, env={**os.environ, "GDK_BACKEND": "broadway",
                                        "BROADWAY_DISPLAY": os.environ["WFDE_GTK4_BROADWAY_DISPLAY"]})
