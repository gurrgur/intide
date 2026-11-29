"""Run with GDK_BACKEND=broadway BROADWAY_DISPLAY=:N python tests/quicksettings_tiles_gtk4.py.

Quick Settings shows only the tiles this machine supports (no Wi-Fi hardware,
no Bluetooth adapter, no power profiles, no night light). The hidden tiles must
not leave holes in the grid: the visible ones reflow from the top left.
"""
import os
from pathlib import Path
import sys
import unittest
from types import SimpleNamespace
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
if os.environ.get("GDK_BACKEND") != "broadway":
    raise SystemExit("requires isolated GTK4 Broadway display")

import gi

gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
from gi.repository import Gtk
from wfde.shell import quicksettings, surface


def cells(grid):
    """(tile cell, column, row) in grid order."""
    out, child = [], grid.get_first_child()
    while child is not None:
        column, row, _, _ = grid.query_child(child)
        out.append((child, column, row))
        child = child.get_next_sibling()
    return out


class QuickSettingsTilesTest(unittest.TestCase):
    def setUp(self):
        self.services = {}
        for name in ("Audio", "Network", "Bluetooth", "Power", "Brightness", "NightLight",
                     "NotificationServer", "Media", "Config"):
            service = Mock()
            service.connect = Mock()
            service.available = False
            self.services[name] = service
            p = patch.object(getattr(quicksettings, name), "get", return_value=service)
            p.start()
            self.addCleanup(p.stop)
        for target, attr in ((surface, "Layer"), (quicksettings.Gio.Settings, "new")):
            p = patch.object(target, attr)
            p.start()
            self.addCleanup(p.stop)
        self.caffeine = SimpleNamespace(enabled=False, error=None, connect=Mock(), set_enabled=Mock())
        self.qs = quicksettings.QuickSettings(None, self.caffeine)
        self.addCleanup(self.qs.destroy)
        self.qs.is_open = True

    def tiles(self, wifi=False, bt=False, profile=None, night=False):
        net = self.services["Network"]
        net.available = wifi
        net.wifi_devices.return_value = [object()] if wifi else []
        net.wifi_enabled = wifi
        net.active_ap.return_value = None
        net.airplane = False
        net.status.return_value = ("network-wireless-signal-good-symbolic", "Wi-Fi", "")
        self.services["Bluetooth"].available = bt
        self.services["Bluetooth"].powered = bt
        self.services["Bluetooth"].devices.return_value = []
        self.services["Power"].profile = profile
        self.services["Power"].has_battery = False
        self.services["Power"].available_profiles = [profile] if profile else []
        self.services["NightLight"].available = night
        self.services["NightLight"].enabled = night
        self.services["NotificationServer"].dnd = False
        self.qs.update_network()
        self.qs.update_bluetooth()
        self.qs.update_toggles()
        self.qs.update_power()

    def visible_order(self):
        return [cell for cell, _, _ in cells(self.qs.tile_grid)]

    def test_unsupported_tiles_leave_no_holes(self):
        # This desktop: Wi-Fi and Bluetooth only, no power profiles or gammastep.
        self.tiles(wifi=True, bt=True)
        tile_cells = cells(self.qs.tile_grid)
        # Wi-Fi, Bluetooth, Airplane, Dark mode, Do not disturb, Caffeine.
        positions = [(col, row) for _, col, row in tile_cells]
        self.assertEqual(positions, [(0, 0), (1, 0), (2, 0), (0, 1), (1, 1), (2, 1)])
        self.assertNotIn(self.qs.t_profile.get_parent(), self.visible_order())
        self.assertNotIn(self.qs.t_night.get_parent(), self.visible_order())

    def test_tiles_reflow_when_services_change(self):
        self.tiles()
        self.assertEqual(len(cells(self.qs.tile_grid)), 4)  # Airplane, Dark mode, Do not disturb, Caffeine

        # A Bluetooth adapter appears: every following tile moves up one cell.
        self.tiles(bt=True, profile="performance", night=True)
        tile_cells = cells(self.qs.tile_grid)
        for i, (cell, col, row) in enumerate(tile_cells):
            self.assertEqual((col, row), (i % 3, i // 3))
        self.assertEqual(len(tile_cells), 7)  # All but Wi-Fi (no adapter requested here)
        self.assertIn(self.qs.t_profile.get_parent(), self.visible_order())
        self.assertIn(self.qs.t_night.get_parent(), self.visible_order())

        # And back again: no stale cells stay behind.
        self.tiles()
        self.assertEqual([(col, row) for _, col, row in cells(self.qs.tile_grid)],
                         [(0, 0), (1, 0), (2, 0), (0, 1)])

    def test_caffeine_is_always_last(self):
        self.tiles(wifi=True)
        order = self.visible_order()
        self.assertIs(order[-1], self.qs.t_caffeine.get_parent())


if __name__ == "__main__":
    unittest.main()
