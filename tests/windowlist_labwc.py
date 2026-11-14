"""Actual pointer checks; requires an explicitly isolated headless labwc.

Run with WLR_BACKENDS=headless, a private XDG_RUNTIME_DIR/WAYLAND_DISPLAY,
GDK_BACKEND=wayland and WFDE_TEST_POINTER pointing to the maintained
packaging/arch-labwc/smoke-pointer.c helper executable. No live input allowed.
"""
import os
from pathlib import Path
import subprocess
import sys
import time
from types import SimpleNamespace
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
assert os.environ.get("WLR_BACKENDS") == "headless", "headless compositor required"
assert os.environ.get("WFDE_TEST_POINTER"), "isolated virtual-pointer helper required"
assert os.environ.get("GDK_BACKEND") == "wayland"

import gi
gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
from gi.repository import Gdk, Gio, GLib, Gtk
from wfde.shell.previews import PreviewManager
from wfde.shell.tasks import Group, TaskButton
from wfde.shell.surface import Edge, KB, layer_window


def wait(seconds):
    end = time.monotonic() + seconds
    context = GLib.MainContext.default()
    while time.monotonic() < end:
        while context.pending():
            context.iteration(False)
        time.sleep(0.002)


pointer = subprocess.Popen([os.environ["WFDE_TEST_POINTER"]], stdin=subprocess.PIPE,
                           stdout=subprocess.PIPE, text=True)


def move(x, y):
    pointer.stdin.write(f"move {x} {y}\n")
    pointer.stdin.flush()
    assert pointer.stdout.readline().strip() == "ok"


def click():
    for command in ("down", "up"):
        pointer.stdin.write(command + "\n")
        pointer.stdin.flush()
        assert pointer.stdout.readline().strip() == "ok"
        wait(.03)


ipc = Mock()
ipc.supports.return_value = False
tracker = Mock(ipc=ipc, windows={})
root = Gtk.Window()
root.add_css_class("wfde-surface")
styles = []
for name in ("shell.css", "shell-dark.css"):
    provider = Gtk.CssProvider()
    provider.load_from_path(str(Path(__file__).resolve().parents[1] / "data" / name))
    Gtk.StyleContext.add_provider_for_display(root.get_display(), provider,
                                              Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
    styles.append(provider)
root.set_default_size(1280, 40)
root.get_settings().set_property("gtk-enable-animations", False)
monitor = Gdk.Display.get_default().get_monitors().get_item(0)
layer_window(root, anchors=(Edge.BOTTOM, Edge.LEFT, Edge.RIGHT), monitor=monitor,
             namespace="wfde-hover-test", keyboard=KB.NONE, exclusive="auto")
box = Gtk.Box()
box.show_labels = False
box.tracker = tracker
box.taskbar = SimpleNamespace(monitor=monitor, connector=monitor.get_connector())
box.preview_data = lambda b: {"ids": [w.id for w in b.group.windows]}
root.set_child(box)
buttons = []
with patch("wfde.shell.previews.Wayfire.get", return_value=ipc):
    manager = PreviewManager()
PreviewManager._instance = manager
with patch("wfde.shell.tasks.icon_for", return_value=Gio.ThemedIcon.new("application-x-executable")):
    for i in range(3):
        group = Group(str(i), None, f"App {i}")
        if i < 2:
            w = SimpleNamespace(id=f"epoch:{i}", title=f"Test {i}", activated=False,
                                minimized=(i == 0), focus_ts=0)
            tracker.windows[w.id] = w
            group.windows = [w]
        button = TaskButton(box, group)
        button.set_size_request(80, 40)
        box.append(button)
        buttons.append(button)


def popup_position():
    surface = manager.popup.popover.get_surface()
    # GdkPopup positions are relative to its taskbar parent (y=680).
    return surface.get_position_x(), 680 + surface.get_position_y(), surface.get_width(), surface.get_height()


def tight_geometry(name):
    popup = manager.popup
    scroll, content = popup.scroll, popup.box
    natural_width = content.measure(Gtk.Orientation.HORIZONTAL, -1).natural
    natural_height = content.measure(Gtk.Orientation.VERTICAL, scroll.get_width()).natural
    x, y, width, height = popup_position()
    assert scroll.get_width() == min(340, natural_width), (name, width, natural_width)
    assert scroll.get_height() == natural_height, (name, height, natural_height)
    assert 0 <= width - scroll.get_width() <= 64, (name, width, scroll.get_width())
    assert 0 <= height - scroll.get_height() <= 64, (name, height, scroll.get_height())
    print(name, "surface", (width, height), "scroller", (scroll.get_width(), scroll.get_height()),
          "content natural", (natural_width, natural_height))
    return width, height


try:
    root.present()
    move(1100, 300)
    wait(.4)
    prior_focus = root.get_focus()
    move(40, 700)
    wait(.15)
    assert not manager.sent, "initial delay missing"
    wait(.25)
    assert manager.sent and manager.button is buttons[0]
    assert root.get_focus() is prior_focus, "hover stole keyboard focus"
    pop = manager.popup.popover
    assert not pop.get_autohide()
    x, y, width, height = popup_position()
    assert height < 624 and y >= 0, (x, y, width, height)
    initial_size = tight_geometry("single short")
    assert width < 300, (width, height)
    # Cross neighbour en route to popup, then dwell in popup beyond leave grace.
    move(120, 700)
    wait(.06)
    move(x + min(width - 20, 120), y + height // 2)
    wait(.55)
    assert manager.sent and manager.button is buttons[0], "crossing neighbour retargeted/dismissed"
    # A real taskbar click cycles/toggles; it must not toggle the list itself.
    move(40, 700)
    wait(.05)
    with patch("wfde.shell.tasks.WindowTracker.get", return_value=tracker):
        click()
    assert manager.sent and manager.button is buttons[0]
    tracker.toggle.assert_called_once_with(tracker.windows["epoch:0"])
    # Dwell over another app retargets at 200ms.
    move(120, 700)
    wait(.1)
    assert manager.button is buttons[0]
    wait(.18)
    assert manager.button is buttons[1]
    # Empty pinned icon dismisses after dwell, not while crossing.
    move(200, 700)
    wait(.1)
    assert manager.sent
    wait(.18)
    assert not manager.sent
    move(40, 700)
    wait(.4)
    assert manager.sent
    # Actual popup row click activates exact opaque id (including minimized).
    x, y, width, height = popup_position()
    move(x + 40, y + height // 2)
    wait(.1)
    click()
    tracker.activate.assert_called_once_with(tracker.windows["epoch:0"])
    assert not manager.sent
    move(1100, 300)
    wait(.45)
    move(40, 700)
    wait(.4)
    assert manager.sent
    move(1100, 300)
    wait(.2)
    assert manager.sent, "leave grace too short"
    wait(.3)
    assert not manager.sent
    # Live metadata, close, stale handles and >64 rows on a real popup surface.
    move(40, 700)
    wait(.4)
    assert manager.sent
    original = tracker.windows["epoch:0"]
    original.title = "Updated full title " * 30
    original.activated = True
    original.minimized = False
    manager.reconcile()
    wait(.2)
    long_size = tight_geometry("single long")
    assert long_size[0] > initial_size[0]
    assert manager.popup.rows[original.id][2].get_layout().is_ellipsized()
    for i in range(2, 102):
        w = SimpleNamespace(id=f"epoch:{i}", title=f"Many {i}", activated=False,
                            minimized=True, focus_ts=0)
        tracker.windows[w.id] = w
        buttons[0].group.windows.append(w)
    manager.reconcile()
    wait(.25)
    assert len(manager.popup.rows) == 101
    assert manager.popup.rows[original.id][1].get_tooltip_text() == original.title
    x, y, width, height = popup_position()
    assert height <= 720 and y >= 0 and y + height <= 720, (x, y, width, height)
    ok, bounds = manager.popup.scroll.compute_bounds(manager.popup.popover)
    assert ok and y + bounds.origin.y + bounds.size.height <= 680, (y, bounds)
    adjustment = manager.popup.scroll.get_vadjustment()
    assert adjustment.get_upper() > adjustment.get_page_size(), "many rows did not scroll"
    adjustment.set_value(adjustment.get_upper() - adjustment.get_page_size())
    wait(.1)
    assert adjustment.get_value() > 0
    print("101 rows", "surface", (width, height), "scroller",
          (manager.popup.scroll.get_width(), manager.popup.scroll.get_height()),
          "scroll range", (adjustment.get_upper(), adjustment.get_page_size()))
    buttons[0].group.windows = [original]
    manager.reconcile()
    wait(.2)
    assert len(manager.popup.rows) == 1
    assert tight_geometry("many to one long") == long_size
    assert adjustment.get_value() == 0
    original.title = "Hi"
    original.activated = False
    manager.reconcile()
    wait(.2)
    short_size = tight_geometry("many to one short")
    assert short_size[0] < initial_size[0]
    assert short_size[1] == initial_size[1]
    close_button = manager.popup.rows[original.id][3]
    ok, bounds = close_button.compute_bounds(manager.popup.popover)
    assert ok
    x, y, width, height = popup_position()
    move(int(x + bounds.origin.x + bounds.size.width / 2),
         int(y + bounds.origin.y + bounds.size.height / 2))
    wait(.05)
    click()
    tracker.close.assert_called_once_with(original)
    del tracker.windows[original.id]
    buttons[0].group.windows.clear()
    manager.reconcile()
    assert not manager.sent
    # Reopen, then tear down parent: no timer can resurrect after unmap.
    buttons[0].group.windows = [original]
    tracker.windows[original.id] = original
    move(1100, 300)
    wait(.45)
    move(40, 700)
    wait(.4)
    assert manager.sent
    root.set_visible(False)
    wait(.6)
    assert not manager.sent and manager.button is None
    print("PASS headless labwc real pointer: delay, neighbour bridge, popup hover, retarget, empty dwell, running click, exact row activation/close, live metadata, 101-row bounded scroll, leave grace, unmap")
finally:
    manager.shutdown()
    root.destroy()
    pointer.stdin.close()
    pointer.wait(timeout=3)
