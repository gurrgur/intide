"""GTK-only regression; never starts gtklock or authenticates.

Run with an isolated GTK3 Broadway display:
  broadwayd -a 127.0.0.1 -p 0 :87 &
  GDK_BACKEND=broadway BROADWAY_DISPLAY=:87 GTK_IM_MODULE=gtk-im-context-simple \\
    python -m unittest discover -s tests
Stop that Broadway process after testing.
"""
import os
import subprocess
import unittest
from pathlib import Path

# Importing Gdk 3 alongside the GTK4 modules used by other tests breaks gi, so
# bind it only for the isolated Broadway run.
broadway = os.environ.get("GDK_BACKEND") == "broadway"
if broadway:
    import gi

    gi.require_version("Gtk", "3.0")
    gi.require_version("Gdk", "3.0")
    from gi.repository import Gdk, Gtk
else:
    Gdk = Gtk = None

ROOT = Path(__file__).resolve().parents[1]


def layout(name, has_avatar):
    """The layout intide-lock generates (built from the source tree)."""
    assert not has_avatar
    subprocess.run(["cargo", "build", "-q", "-p", "intide-lock"], cwd=ROOT, check=True)
    return subprocess.run([str(ROOT / "target/debug/intide-lock"), "--print-layout", name],
                          capture_output=True, text=True, check=True).stdout


@unittest.skipUnless(broadway, "requires isolated Broadway display; do not use the live desktop")
class LockInputTest(unittest.TestCase):
    def setUp(self):
        builder = Gtk.Builder.new_from_string(layout("Test User", False), -1)
        self.window = Gtk.Window()
        self.addCleanup(self.window.destroy)
        self.window.add(builder.get_object("window-box"))
        self.revealer = builder.get_object("body-revealer")
        self.entry = builder.get_object("input-field")
        self.activations = 0
        self.entry.connect("activate", self.activated)
        # Mirror gtklock's window_idle_key/window_idle_show ordering. Returning
        # False lets GtkWindow deliver the original event to its focused entry.
        self.window.connect("key-press-event", self.wake)
        self.window.show_all()
        self.assertFalse(self.entry.get_mapped())

    def activated(self, entry):
        self.activations += 1

    def wake(self, window, event):
        self.revealer.set_reveal_child(True)
        self.entry.grab_focus_without_selecting()
        return False

    def key(self, keyval, state=0):
        event = Gdk.Event.new(Gdk.EventType.KEY_PRESS)
        event.window = self.window.get_window()
        event.keyval = keyval
        event.state = state
        keymap = Gdk.Keymap.get_for_display(self.window.get_display())
        found, keys = keymap.get_entries_for_keyval(keyval)
        if found:
            event.hardware_keycode = keys[0].keycode
            event.group = keys[0].group
        event.set_device(self.window.get_display().get_default_seat().get_keyboard())
        self.window.event(event)

    def test_first_key_and_subsequent_typing(self):
        self.key(Gdk.KEY_a)
        self.assertTrue(self.entry.get_mapped())
        self.assertEqual(self.entry.get_text(), "a")
        self.key(Gdk.KEY_B, Gdk.ModifierType.SHIFT_MASK)
        self.assertEqual(self.entry.get_text(), "aB")
        self.key(Gdk.KEY_BackSpace)
        self.assertEqual(self.entry.get_text(), "a")
        # Idle conceal/reveal must retain existing content without duplication.
        self.revealer.set_reveal_child(False)
        self.assertFalse(self.entry.get_mapped())
        self.key(Gdk.KEY_c)
        self.assertEqual(self.entry.get_text(), "ac")
        self.assertEqual(self.activations, 0)

    def test_modifier_and_control_keys(self):
        self.key(Gdk.KEY_Shift_L)
        self.assertTrue(self.entry.get_mapped())
        self.assertEqual(self.entry.get_text(), "")
        self.key(Gdk.KEY_Control_L)
        self.key(Gdk.KEY_a, Gdk.ModifierType.CONTROL_MASK)
        self.key(Gdk.KEY_Escape)
        self.key(Gdk.KEY_BackSpace)
        self.assertEqual(self.entry.get_text(), "")
        self.assertEqual(self.activations, 0)
        self.key(Gdk.KEY_Return)
        self.assertEqual(self.activations, 1)

    def test_dead_key_composition(self):
        self.key(Gdk.KEY_dead_acute)
        self.assertTrue(self.entry.get_mapped())
        self.assertEqual(self.entry.get_text(), "")
        self.key(Gdk.KEY_e)
        self.assertEqual(self.entry.get_text(), "é")
