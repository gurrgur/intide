"""Ubuntu WFDE package contracts; no apt, compositor or Debian tools required."""
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
DEBIAN = ROOT / "packaging/ubuntu/wfde/debian"


def field(text, name):
    match = re.search(rf"^{re.escape(name)}:([^\n]*(?:\n[ \t][^\n]*)*)", text, re.M)
    if match is None:
        raise AssertionError(f"Missing {name} field")
    return match.group(1)


def dependencies(text, name):
    return {entry.strip() for entry in field(text, name).split(",") if entry.strip()}


class UbuntuWfdePackagingTest(unittest.TestCase):
    def test_native_build_does_not_require_legacy_compositor_stack(self):
        control = (DEBIAN / "control").read_text()
        build = dependencies(control, "Build-Depends")
        self.assertTrue({"dh-python", "gsettings-desktop-schemas", "libjson-c-dev", "libwayland-bin",
                         "libwayland-dev", "python3-gi"} <= build)
        # cmake stays: meson finds KF6Config through it.
        obsolete = {"libcairo2-dev", "libglib2.0-dev", "libglm-dev",
                    "libpango1.0-dev", "librsvg2-dev", "libwf-config-dev",
                    "libwf-touch-dev", "libwlroots-0.20-dev", "wayfire-dev",
                    "wayland-protocols"}
        self.assertFalse({entry.split()[0] for entry in build} & obsolete)

    def test_complete_labwc_session_runtime(self):
        control = (DEBIAN / "control").read_text()
        runtime = dependencies(control, "Depends")
        self.assertTrue({"labwc-wfde (>= 0.20.2+wfde-54~wfde26.04.1)", "kanshi",
                         "wlopm", "procps", "python3-gi", "python3-gi-cairo",
                         "swayidle (>= 1.9.1)", "policykit-1-gnome", "qt6-wayland",
                         "${python3:Depends}", "${shlibs:Depends}",
                         "${misc:Depends}"} <= runtime)
        self.assertFalse(any(entry.startswith("wayfire") for entry in runtime))
        self.assertIn("labwc compositor", field(control, "Description"))
        self.assertTrue({"gammastep", "gnome-keyring", "qtwayland5"} <= dependencies(control, "Recommends"))
        # The shell talks MPRIS itself.
        self.assertFalse({"playerctl", "gir1.2-playerctl-2.0"} & dependencies(control, "Recommends"))

    def test_build_runs_registered_headless_checks(self):
        rules = (DEBIAN / "rules").read_text()
        self.assertIn("-Dplugin=false", rules)
        self.assertIn("--with python3", rules)
        self.assertIn("-Dpolkit_agent=/usr/lib/policykit-1-gnome/"
                      "polkit-gnome-authentication-agent-1", rules)
        checks = re.search(r"\tdh_auto_test -- (.*)", rules.replace("\\\n", " "))
        self.assertIsNotNone(checks)
        names = checks.group(1).split()
        self.assertIn("display_native", names)
        self.assertIn("labwc_backend", names)
        self.assertIn("session_lifetime", names)
        meson = (ROOT / "meson.build").read_text()
        for name in names:
            self.assertIn(f"'{name}'", meson)
            self.assertTrue((ROOT / f"tests/test_{name}.py").is_file())
        self.assertNotIn("windowlist", names)  # Requires a GTK Broadway server.


if __name__ == "__main__":
    unittest.main()
