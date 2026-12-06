"""Outline-only apps page; temporary INI and fake IPC only. Run with a GTK display available."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
from gi.repository import Adw, Gtk  # noqa: E402

from wfde.common.ini import WayfireIni  # noqa: E402
from wfde.settings.pages import outline  # noqa: E402

OWN = 900


class FakeWayfire:
    """Stands in for both Wayfire.get() (requests) and a per-pick Wayfire()."""
    views = []
    calls = []
    instances = []

    def __init__(self):
        self.handlers = {}
        self.watched = None
        self.closed = False
        FakeWayfire.instances.append(self)

    @classmethod
    def get(cls):
        return cls._shared

    def list_views(self):
        return FakeWayfire.views

    def try_call(self, method, data=None, default=None):
        FakeWayfire.calls.append((method, data))
        return {"result": "ok"}

    def call(self, method, data=None, *, retry=True):
        FakeWayfire.calls.append((method, data))
        self.token = data["token"]
        return {"result": "ok"}

    def connect(self, signal, cb):
        self.handlers[signal] = cb

    def watch(self, events=None):
        self.watched = events

    def unwatch(self):
        self.watched = None

    def close(self):
        self.closed = True

    def emit_event(self, msg):
        self.handlers["event"](self, "wfde-pick#", msg)


def rows(widget, cls=Adw.ActionRow):
    out = []
    child = widget.get_first_child()
    while child:
        if isinstance(child, cls):
            out.append(child)
        out += rows(child, cls)
        child = child.get_next_sibling()
    return out


def buttons(widget):
    return rows(widget, Gtk.Button)


class OutlineAppsTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.path = Path(directory.name) / "wayfire.ini"
        self.path.write_text('# keep\n[windeco]\noutline_views = app_id is "code" | title contains "x|y"\n')
        # The Wayfire page: never the session's labwc config
        env = patch.dict(os.environ, WFDE_WAYFIRE_CONFIG=str(self.path), WFDE_COMPOSITOR="wayfire",
                         WFDE_LABWC_CONFIG=str(Path(directory.name) / "labwc"))
        env.start()
        self.addCleanup(env.stop)
        FakeWayfire._shared = FakeWayfire()
        FakeWayfire.instances.clear()
        FakeWayfire.calls.clear()
        FakeWayfire.views = [
            {"id": 1, "role": "toplevel", "app-id": "google-chrome", "title": "New Tab", "pid": 10},
            {"id": 2, "role": "toplevel", "app-id": "code", "title": "editor", "pid": 11},
            {"id": 3, "role": "background", "app-id": "panel", "title": "", "pid": 12},
            {"id": OWN, "role": "toplevel", "app-id": "org.wfde.Settings", "title": "Settings", "pid": os.getpid()},
        ]
        p = patch.object(outline, "Wayfire", FakeWayfire)
        p.start()
        self.addCleanup(p.stop)
        p = patch.object(outline.W, "toast", lambda widget, text: self.toasts.append(text))
        p.start()
        self.addCleanup(p.stop)
        self.toasts = []
        self.page = outline.build()

    def option(self):
        return WayfireIni().get("windeco", "outline_views")

    def listed(self):
        group = rows(self.page, Adw.PreferencesGroup)[0]
        return [r.get_subtitle() for r in rows(group)]

    def test_lists_apps_and_keeps_custom_rules(self):
        self.assertEqual(self.listed(), ["code", 'title contains "x|y"'])

    def test_open_windows_exclude_listed_settings_and_non_toplevels(self):
        expander = rows(self.page, Adw.ExpanderRow)[0]
        # The expander's own header is an ActionRow too.
        subtitles = [r.get_subtitle() for r in rows(expander) if r.get_subtitle() != expander.get_subtitle()]
        self.assertEqual(subtitles, ["google-chrome · New Tab"])
        add = [b for b in buttons(expander) if b.get_icon_name() == "list-add-symbolic"]
        add[0].emit("clicked")
        self.assertEqual(self.option(), 'app_id is "code" | title contains "x|y" | app_id is "google-chrome"')
        self.assertIn("google-chrome", self.listed())
        self.assertIn("# keep", self.path.read_text())

    def test_remove_keeps_other_terms(self):
        group = rows(self.page, Adw.PreferencesGroup)[0]
        trash = [b for b in buttons(group) if b.get_icon_name() == "user-trash-symbolic"]
        trash[0].emit("clicked")
        self.assertEqual(self.option(), 'title contains "x|y"')
        trash = [b for b in buttons(rows(self.page, Adw.PreferencesGroup)[0])
                 if b.get_icon_name() == "user-trash-symbolic"]
        trash[0].emit("clicked")
        self.assertEqual(self.option(), "none")
        self.assertEqual(self.listed(), ["Add one below"])

    def test_entry_adds_once(self):
        entry = rows(self.page, Adw.EntryRow)[0]
        for _ in range(2):
            entry.set_text("  obsidian ")
            entry.emit("apply")
        self.assertEqual(self.option().count("obsidian"), 1)
        self.assertEqual(entry.get_text(), "")

    def test_pick_minimizes_adds_and_restores(self):
        pick = next(b for b in buttons(self.page) if b.get_label() == "Pick")
        pick.emit("clicked")
        picker = FakeWayfire.instances[-1]
        self.assertEqual(picker.watched, ["wfde-pick#"])
        self.assertIn(("wfde/minimize", {"id": OWN, "state": True}), FakeWayfire.calls)
        self.assertFalse(pick.get_sensitive())
        picker.emit_event({"token": picker.token + 1, "cancelled": False, "app-id": "wrong"})
        self.assertNotIn("wrong", self.option())
        picker.emit_event({"token": picker.token, "cancelled": False, "app-id": "google-chrome"})
        self.assertIn('app_id is "google-chrome"', self.option())
        self.assertIn(("wfde/activate", {"id": OWN}), FakeWayfire.calls)
        self.assertTrue(picker.closed and picker.watched is None and pick.get_sensitive())

    def test_pick_cancel_changes_nothing(self):
        before = self.option()
        pick = next(b for b in buttons(self.page) if b.get_label() == "Pick")
        pick.emit("clicked")
        picker = FakeWayfire.instances[-1]
        picker.emit_event({"token": picker.token, "cancelled": True})
        self.assertEqual(self.option(), before)
        self.assertIn(("wfde/activate", {"id": OWN}), FakeWayfire.calls)


if __name__ == "__main__":
    Adw.init()
    unittest.main()
