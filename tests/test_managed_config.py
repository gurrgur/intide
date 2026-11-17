"""Managed profile/launcher checks; all writes and subprocesses use temporary files."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from wfde.common.ini import WayfireIni, set_options
from wfde.common.managed_config import FIRST_OFFERED, OFFERED, migrate

WEB_APPS = 'app_id contains "chrome-" | app_id contains "msedge-" | app_id contains "brave-"'

ROOT = Path(__file__).resolve().parent.parent
TEMPLATE = ROOT / "data/wayfire.ini"


class ManagedConfigTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = Path(directory.name)
        self.profile = self.directory / "wayfire.ini"

    def test_legacy_migration_preserves_hardware_preferences_and_conflicts(self):
        original = ("# mine\n[core]\nplugins = move custom\nvwidth = 7\n"
                    "[input]\nxkb_layout = de\n[output:eDP-1]\nmode = 2880x1800@120000\n"
                    "scale = 2\nhdr = true\n[move]\nactivate = <alt> BTN_LEFT\n"
                    "enable_snap = false\ncustom = retain me\n[snapping]\nenable_snap = true\n"
                    "[unknown]\nvalue = keep\n[workarounds]\nauto_reload_config = false\n"
                    "[core]\nplugins = evil\n[grid]\ntype = crossfade\nslot_l = <alt> KEY_LEFT\n")
        self.profile.write_text(original)
        backup = migrate(self.profile, TEMPLATE)
        self.assertEqual(Path(backup).read_text(), original)
        ini = WayfireIni(self.profile)
        for section, key, expected in (("core", "vwidth", "7"), ("input", "xkb_layout", "de"),
                ("output:eDP-1", "mode", "2880x1800@120000"), ("output:eDP-1", "scale", "2"),
                ("output:eDP-1", "hdr", "true"), ("unknown", "value", "keep"),
                ("snapping", "activate", "<alt> BTN_LEFT"), ("snapping", "enable_snap", "true"),
                ("snapping", "custom", "retain me"), ("workarounds", "auto_reload_config", "true"),
                ("grid", "type", "none"), ("grid", "slot_l", "<alt> KEY_LEFT")):
            self.assertEqual(ini.get(section, key), expected)
        self.assertNotIn("move", ini.sections())
        self.assertIn("# WFDE migrated: enable_snap = false", self.profile.read_text())
        self.assertEqual(ini.get("core", "plugins"), WayfireIni(TEMPLATE).get("core", "plugins"))
        self.assertIn("settings", ini.items("wfde"))
        self.assertIsNone(migrate(self.profile, TEMPLATE))
        self.assertEqual(len(list(self.directory.glob("wayfire.ini.pre-wfde-*"))), 1)

    def test_legacy_migration_respects_commented_snapping_header(self):
        for suffix in (" # preferences", "# preferences [not a section] = keep", "\t# preferences"):
            with self.subTest(suffix=suffix):
                header = "  [snapping]" + suffix
                original = ("[move]\nenable_snap = false\nactivate = <alt> BTN_LEFT\n" +
                            header + "\nenable_snap = true\n[output:DP-1] # hardware\nscale = 1.5\n")
                self.profile.write_text(original)
                backup = migrate(self.profile, TEMPLATE)
                self.assertEqual(Path(backup).read_text(), original)
                ini = WayfireIni(self.profile)
                self.assertEqual(ini.get("snapping", "enable_snap"), "true")
                self.assertEqual(ini.get("snapping", "activate"), "<alt> BTN_LEFT")
                self.assertEqual(ini.get("output:DP-1", "scale"), "1.5")
                self.assertIn(header, ini.lines)
                self.assertIn("enable_snap = true", ini.lines)
                self.assertIn("# WFDE migrated: enable_snap = false", ini.lines)
                self.assertNotIn("move", ini.sections())
                self.assertIsNone(migrate(self.profile, TEMPLATE))

    def test_commented_policy_headers_are_canonical_and_duplicates_ignored(self):
        original = ("[core] # main\nplugins = move custom\nvwidth = 7\n"
                    "[workarounds]# reload\nauto_reload_config = false\n"
                    "[core]\t# duplicate\nplugins = evil\n"
                    "[workarounds] # duplicate\nauto_reload_config = false\n"
                    "[output:eDP-1] # hardware\nmode = 2880x1800@120000\nscale = 2\n")
        self.profile.write_text(original)
        migrate(self.profile, TEMPLATE)
        ini = WayfireIni(self.profile)
        plugins = WayfireIni(TEMPLATE).get("core", "plugins")
        self.assertEqual(ini.get("core", "plugins"), plugins)
        self.assertEqual(ini.get("workarounds", "auto_reload_config"), "true")
        self.assertEqual(ini.lines.count(f"plugins = {plugins}"), 1)
        self.assertEqual(ini.lines.count("auto_reload_config = true"), 1)
        self.assertIn("# WFDE ignored duplicate: plugins = evil", ini.lines)
        self.assertIn("# WFDE ignored duplicate: auto_reload_config = false", ini.lines)
        self.assertEqual(ini.get("core", "vwidth"), "7")
        self.assertEqual(ini.get("output:eDP-1", "mode"), "2880x1800@120000")
        self.assertEqual(ini.get("output:eDP-1", "scale"), "2")
        for header in original.splitlines():
            if header.startswith("["):
                self.assertIn(header, ini.lines)
        self.assertIsNone(migrate(self.profile, TEMPLATE))

    def test_editor_under_commented_headers_preserves_unrelated_lines(self):
        original = ("# mine\n  [input] # keyboard\nxkb_layout = us\nxkb_variant = intl\n"
                    "[command]# shell\nlaunch = sh -c 'echo \\# keep; echo done'\n"
                    "[output:eDP-1]\t# hardware\nmode = 2880x1800@120000\nscale = 2\nhdr = true\n"
                    "[unknown] # preferences\nvalue = keep\n")
        self.profile.write_text(original)
        ini = WayfireIni(self.profile)
        self.assertEqual(ini.sections(), ["input", "command", "output:eDP-1", "unknown"])
        self.assertEqual(ini.get("input", "xkb_layout"), "us")
        self.assertEqual(ini.items("output:eDP-1"),
                         {"mode": "2880x1800@120000", "scale": "2", "hdr": "true"})
        command = "sh -c 'echo \\# keep; echo done'"
        self.assertEqual(ini.get("command", "launch"), command)
        ini.set("input", "xkb_layout", "de")
        ini.remove("input", "xkb_variant")
        ini.set("input", "repeat_rate", 30)
        ini.save()
        expected = original.replace("xkb_layout = us\nxkb_variant = intl\n",
                                    "xkb_layout = de\nrepeat_rate = 30\n")
        self.assertEqual(self.profile.read_text(), expected)
        self.assertEqual(WayfireIni(self.profile).get("command", "launch"), command)

    def test_new_profile_and_missing_defaults_need_no_manual_enabling(self):
        self.assertIsNone(migrate(self.profile, TEMPLATE))
        ini = WayfireIni(self.profile)
        self.assertEqual(ini.get("core", "plugins"), WayfireIni(TEMPLATE).get("core", "plugins"))
        self.assertEqual(ini.get("workarounds", "auto_reload_config"), "true")
        self.assertIsNone(migrate(self.profile, TEMPLATE))

    def test_new_default_outline_apps_join_existing_lists_once(self):
        template = WayfireIni(TEMPLATE).get("windeco", "outline_views")
        self.assertIn('app_id is "Zotero"', template)
        # A profile from before Zotero joined the defaults, with an app of the user's.
        old = 'app_id is "chromium" | app_id is "code" | app_id is "kitty"'
        self.profile.write_text(f"[windeco]\noutline_views = {old}\n")
        migrate(self.profile, TEMPLATE)
        chrome = ('app_id is "google-chrome-beta" | app_id is "google-chrome-unstable" | '
                  'app_id is "Chromium" | app_id is "Google-chrome"')
        self.assertEqual(WayfireIni(self.profile).get("windeco", "outline_views"),
                         f'{old} | {chrome} | app_id is "Zotero" | {WEB_APPS}')
        self.assertIsNone(migrate(self.profile, TEMPLATE))
        # Removed by the user (e.g. in Settings): stays removed.
        set_options({"windeco/outline_views": old}, self.profile)
        self.assertIsNone(migrate(self.profile, TEMPLATE))
        self.assertEqual(WayfireIni(self.profile).get("windeco", "outline_views"), old)

    def test_profiles_that_saw_zotero_get_the_chrome_variants(self):
        offered = list(FIRST_OFFERED) + ["Zotero"]
        old = 'app_id is "chromium" | app_id is "google-chrome"'
        self.profile.write_text(f"[windeco]\n{OFFERED}{json.dumps(offered)}\noutline_views = {old}\n")
        migrate(self.profile, TEMPLATE)
        value = WayfireIni(self.profile).get("windeco", "outline_views")
        for app in ("google-chrome-beta", "google-chrome-unstable", "Chromium", "Google-chrome"):
            self.assertIn(f'app_id is "{app}"', value)
        self.assertNotIn("Zotero", value)

    def test_web_app_rules_join_once_and_stay_removed(self):
        offered = list(FIRST_OFFERED) + ["Zotero", "google-chrome-beta", "google-chrome-unstable",
                                         "Chromium", "Google-chrome"]
        old = 'app_id is "chromium"'
        self.profile.write_text(f"[windeco]\n{OFFERED}{json.dumps(offered)}\noutline_views = {old}\n")
        migrate(self.profile, TEMPLATE)
        self.assertEqual(WayfireIni(self.profile).get("windeco", "outline_views"), f"{old} | {WEB_APPS}")
        self.assertIsNone(migrate(self.profile, TEMPLATE))
        set_options({"windeco/outline_views": old}, self.profile)
        self.assertIsNone(migrate(self.profile, TEMPLATE))
        self.assertEqual(WayfireIni(self.profile).get("windeco", "outline_views"), old)

    def test_new_profile_records_offered_outline_apps(self):
        migrate(self.profile, TEMPLATE)
        template = WayfireIni(TEMPLATE).get("windeco", "outline_views")
        self.assertEqual(WayfireIni(self.profile).get("windeco", "outline_views"), template)
        self.assertIsNone(migrate(self.profile, TEMPLATE))

    def test_nonlegacy_grid_preference_is_not_a_permanent_policy(self):
        self.profile.write_text("[grid]\ntype = crossfade\nslot_l = <alt> KEY_LEFT\n")
        migrate(self.profile, TEMPLATE)
        self.assertEqual(WayfireIni(self.profile).get("grid", "type"), "crossfade")

    def test_failed_reads_do_not_replace_profile(self):
        original = b"[output:DP-1]\nmode = custom\n"
        self.profile.write_bytes(original)
        with self.assertRaises(FileNotFoundError):
            migrate(self.profile, self.directory / "missing-template")
        with patch.object(Path, "read_bytes", side_effect=PermissionError("denied")):
            with self.assertRaises(PermissionError):
                migrate(self.profile, TEMPLATE)
        self.assertEqual(self.profile.read_bytes(), original)
        self.profile.write_bytes(b"\xff")
        with self.assertRaises(UnicodeError):
            migrate(self.profile, TEMPLATE)
        self.assertEqual(self.profile.read_bytes(), b"\xff")

    def test_backup_failure_never_changes_original(self):
        original = "[core]\nplugins = custom\n"
        self.profile.write_text(original)
        with patch("wfde.common.managed_config.tempfile.mkstemp", side_effect=OSError("disk full")):
            with self.assertRaisesRegex(OSError, "disk full"):
                migrate(self.profile, TEMPLATE)
        self.assertEqual(self.profile.read_text(), original)

    def test_symlink_and_concurrent_edit_fail_without_overwriting(self):
        target = self.directory / "target.ini"
        target.write_text("[output:DP-1]\nscale = 2\n")
        self.profile.symlink_to(target)
        with self.assertRaisesRegex(ValueError, "symlinked"):
            migrate(self.profile, TEMPLATE)
        self.assertTrue(self.profile.is_symlink())
        self.assertEqual(target.read_text(), "[output:DP-1]\nscale = 2\n")
        self.profile.unlink()
        original = b"[core]\nplugins = custom\n"
        self.profile.write_bytes(original)
        read_bytes = Path.read_bytes
        reads = 0

        def concurrent_read(path):
            nonlocal reads
            reads += 1
            if path == self.profile and reads == 2:
                path.write_bytes(original + b"# concurrent preference\n")
            return read_bytes(path)

        with patch.object(Path, "read_bytes", concurrent_read):
            with self.assertRaisesRegex(OSError, "changed during migration"):
                migrate(self.profile, TEMPLATE)
        self.assertEqual(self.profile.read_bytes(), original + b"# concurrent preference\n")
        self.assertEqual(next(self.directory.glob("wayfire.ini.pre-wfde-*")).read_bytes(), original)

    def test_supported_editor_rejects_policy_but_preserves_other_values(self):
        migrate(self.profile, TEMPLATE)
        for option in ("core/plugins", "workarounds/auto_reload_config"):
            with self.assertRaisesRegex(ValueError, "WFDE owns"):
                set_options({option: "custom"}, self.profile)
            ini = WayfireIni(self.profile)
            with self.assertRaisesRegex(ValueError, "WFDE owns"):
                ini.remove(*option.split("/"))
        set_options({"input/xkb_layout": "de", "output:eDP-1/scale": "2"}, self.profile)
        self.assertEqual(WayfireIni(self.profile).get("input", "xkb_layout"), "de")
        self.assertEqual(WayfireIni(self.profile).get("output:eDP-1", "scale"), "2")

    def launcher(self):
        launcher = self.directory / "wfde-session"
        backend = self.directory / "libwfde-config-backend.so"
        backend.write_bytes(b"test fixture")
        launcher.write_text((ROOT / "bin/wfde-session").read_text().replace(
            "@datadir@", str(TEMPLATE.parent)).replace(
            "@wfde_config_backend@", str(backend)).replace("@default_renderer@", "vulkan"))
        fakebin = self.directory / "bin"
        fakebin.mkdir()
        fake_wayfire = fakebin / "wayfire"
        fake_wayfire.write_text("#!/usr/bin/env python3\nimport json, os, sys\n"
            "with open(os.environ['RECORD'], 'w') as f:\n"
            " json.dump({'args': sys.argv[1:], 'env': dict(os.environ)}, f)\n")
        fake_wayfire.chmod(0o700)
        systemctl = fakebin / "systemctl"
        systemctl.write_text('#!/bin/sh\nprintf "%s\\n" "$*" >> "$SYSTEMCTL_RECORD"\nexit 0\n')
        systemctl.chmod(0o700)
        env = dict(os.environ, PATH=str(fakebin) + ":" + os.environ["PATH"],
                   XDG_CONFIG_HOME=str(self.directory / "config"), HOME=str(self.directory),
                   DBUS_SESSION_BUS_ADDRESS="test-no-real-bus", PYTHONPATH=str(ROOT),
                   RECORD=str(self.directory / "record.json"),
                   SYSTEMCTL_RECORD=str(self.directory / "systemctl.log"), WFDE_DATA_DIR="/untrusted",
                   WAYFIRE_DEFAULT_CONFIG_BACKEND="custom", WAYFIRE_CONFIG_FILE="/untrusted",
                   WAYFIRE_PLUGIN_PATH="/untrusted", WAYFIRE_PLUGIN_XML_PATH="/untrusted")
        return launcher, env

    def test_launcher_fixed_paths_environment_and_automatic_migration(self):
        launcher, env = self.launcher()
        profile = Path(env["XDG_CONFIG_HOME"]) / "wfde/wayfire.ini"
        profile.parent.mkdir(parents=True)
        profile.write_text("[core]\nplugins = custom move\n[move]\nactivate = <alt> BTN_LEFT\n"
                           "[output:DP-1]\nscale = 1.5\n")
        subprocess.run(["sh", str(launcher), "--debug"], env=env, check=True, capture_output=True)
        record = json.loads(Path(env["RECORD"]).read_text())
        self.assertEqual(record["args"], ["-B", str(self.directory / "libwfde-config-backend.so"), "-c", str(profile), "--debug"])
        self.assertEqual(record["env"]["WFDE_WAYFIRE_CONFIG"], str(profile))
        for name in ("WAYFIRE_DEFAULT_CONFIG_BACKEND", "WAYFIRE_CONFIG_FILE", "WAYFIRE_PLUGIN_PATH", "WAYFIRE_PLUGIN_XML_PATH"):
            self.assertNotIn(name, record["env"])
        self.assertEqual(WayfireIni(profile).get("output:DP-1", "scale"), "1.5")
        self.assertEqual(WayfireIni(profile).get("snapping", "activate"), "<alt> BTN_LEFT")
        self.assertEqual(WayfireIni(profile).get("core", "plugins"), WayfireIni(TEMPLATE).get("core", "plugins"))

    def test_launcher_defaults_to_vulkan(self):
        launcher, env = self.launcher()
        for value in (None, ""):
            if value is None:
                env.pop("WLR_RENDERER", None)
            else:
                env["WLR_RENDERER"] = value
            subprocess.run(["sh", str(launcher)], env=env, check=True, capture_output=True)
            record = json.loads(Path(env["RECORD"]).read_text())
            self.assertEqual(record["env"]["WLR_RENDERER"], "vulkan")

    def test_launcher_preserves_renderer_overrides(self):
        launcher, env = self.launcher()
        env["WLR_RENDERER"] = "pixman"
        subprocess.run(["sh", str(launcher)], env=env, check=True, capture_output=True)
        record = json.loads(Path(env["RECORD"]).read_text())
        self.assertEqual(record["env"]["WLR_RENDERER"], "pixman")
        environment = Path(env["XDG_CONFIG_HOME"]) / "wfde/environment"
        environment.write_text("WLR_RENDERER=gles2\n")
        subprocess.run(["sh", str(launcher)], env=env, check=True, capture_output=True)
        record = json.loads(Path(env["RECORD"]).read_text())
        self.assertEqual(record["env"]["WLR_RENDERER"], "gles2")

    def test_missing_backend_fails_before_migration(self):
        launcher, env = self.launcher()
        (self.directory / "libwfde-config-backend.so").unlink()
        result = subprocess.run(["sh", str(launcher)], env=env, capture_output=True)
        self.assertEqual(result.returncode, 1)
        self.assertIn(b"backend is unavailable", result.stderr)
        self.assertFalse(Path(env["XDG_CONFIG_HOME"]).exists())
        self.assertFalse(Path(env["RECORD"]).exists())
        self.assertFalse(Path(env["SYSTEMCTL_RECORD"]).exists())

    def test_launcher_info_does_not_migrate_or_stop_session(self):
        launcher, env = self.launcher()
        result = subprocess.run(["sh", str(launcher), "--help"], env=env,
                                check=True, capture_output=True)
        self.assertIn(b"managed by WFDE", result.stdout)
        self.assertFalse(Path(env["RECORD"]).exists())
        subprocess.run(["sh", str(launcher), "--version"], env=env, check=True, capture_output=True)
        self.assertEqual(json.loads(Path(env["RECORD"]).read_text())["args"], ["--version"])
        self.assertFalse(Path(env["XDG_CONFIG_HOME"]).exists())
        self.assertFalse(Path(env["SYSTEMCTL_RECORD"]).exists())

    def test_managed_display_safe_commit_and_rollback(self):
        subprocess.run([sys.executable, "tests/managed_display_checks.py", "-v"], cwd=ROOT,
                       check=True, env={**os.environ, "PYTHONPATH": str(ROOT),
                                        "GDK_BACKEND": "broadway", "BROADWAY_DISPLAY": ":9999"})

    def test_launcher_rejects_all_config_backend_override_forms(self):
        launcher, env = self.launcher()
        for args in (["-c", "custom"], ["-ccustom"], ["--config=custom"], ["--config", "custom"],
                     ["-B", "custom"], ["-Bcustom"], ["--config-backend=custom"],
                     ["--config-backend", "custom"], ["-dcustom"], ["--", "-c", "custom"]):
            with self.subTest(args=args):
                result = subprocess.run(["sh", str(launcher), *args], env=env, capture_output=True)
                self.assertEqual(result.returncode, 2)
                self.assertIn(b"managed by WFDE", result.stderr)
        self.assertFalse(Path(env["RECORD"]).exists())
        self.assertFalse(Path(env["XDG_CONFIG_HOME"]).exists())


if __name__ == "__main__":
    unittest.main()
