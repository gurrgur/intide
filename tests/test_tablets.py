"""Tablet discovery from sysfs/udev and the labwc tablet entries through wfde-helper."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET

from wfde.common import tablets
from wfde.common.labwc_config import LabwcConfig
from tests.labwc_support import FakeLabwc, helper

MOVINK = "3/56a/3f0:usb-0000:67:00.4-1"
DP2 = {"name": "DP-2", "make": "Wacom Tech", "model": "Wacom DTH135",
       "description": "Wacom Tech Wacom DTH135 4EH01H1000229 (DP-2)"}
EDP = {"name": "eDP-1", "make": "BOE", "model": "NE135", "description": "BOE NE135 (eDP-1)"}


class DiscoveryTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.sys = Path(temp.name) / "sys"
        self.run = Path(temp.name) / "run"
        (self.run / "udev/data").mkdir(parents=True)

    def event(self, number, name, uniq="", **props):
        node = self.sys / "class/input" / f"event{number}"
        (node / "device").mkdir(parents=True)
        (node / "dev").write_text(f"13:{64 + number}\n")
        (node / "device/name").write_text(name + "\n")
        (node / "device/uniq").write_text(uniq + "\n")
        lines = [f"E:{k}={v}" for k, v in {"ID_INPUT": "1", **props}.items()]
        (self.run / f"udev/data/c13:{64 + number}").write_text("\n".join(["I:1", *lines]) + "\n")

    def test_groups_pen_pad_and_touch_of_one_device(self):
        self.event(14, "Wacom Movink 13 Pen", ID_INPUT_TABLET="1", LIBINPUT_DEVICE_GROUP=MOVINK,
                   ID_SERIAL_SHORT="4EH01H1000229", ID_INPUT_WIDTH_MM="293", ID_INPUT_HEIGHT_MM="165")
        self.event(15, "Wacom Movink 13 Pad", ID_INPUT_TABLET="1", ID_INPUT_TABLET_PAD="1",
                   LIBINPUT_DEVICE_GROUP=MOVINK)
        self.event(16, "Wacom Movink 13 Finger", ID_INPUT_TOUCHSCREEN="1", ID_INPUT_TABLET="1",
                   LIBINPUT_DEVICE_GROUP=MOVINK)
        self.event(3, "ELAN touchscreen", ID_INPUT_TOUCHSCREEN="1", LIBINPUT_DEVICE_GROUP="other")
        self.event(4, "Some keyboard", ID_INPUT_KEYBOARD="1")
        self.event(20, "Intuos S Pen", uniq="XYZ123", ID_INPUT_TABLET="1", LIBINPUT_DEVICE_GROUP="intuos")
        found = tablets.devices(self.sys, self.run)
        self.assertEqual(found, [
            {"name": "Wacom Movink 13 Pen", "touch": "Wacom Movink 13 Finger", "pad": "Wacom Movink 13 Pad",
             "serial": "4EH01H1000229", "width_mm": 293, "height_mm": 165},
            {"name": "Intuos S Pen", "touch": None, "pad": None, "serial": "XYZ123",
             "width_mm": None, "height_mm": None},
        ])
        self.assertIs(tablets.own_display(found[0], [EDP, DP2]), DP2)
        self.assertIsNone(tablets.own_display(found[1], [EDP, DP2]))

    def test_missing_sysfs_is_no_tablets(self):
        self.assertEqual(tablets.devices(self.sys / "nope", self.run), [])

    def test_output_identity(self):
        self.assertEqual(tablets.output_identity(DP2), "Wacom Tech Wacom DTH135 4EH01H1000229")
        self.assertEqual(tablets.output_identity(EDP), "BOE NE135")
        self.assertEqual(tablets.output_identity({"name": "HDMI-A-1"}), "HDMI-A-1")
        self.assertIs(tablets.find_output([EDP, DP2], "dp-2"), DP2)
        self.assertIs(tablets.find_output([EDP, DP2], "wacom tech wacom dth135 4eh01h1000229"), DP2)
        self.assertIsNone(tablets.find_output([EDP, DP2], ""))


class TabletConfigTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.directory = Path(temp.name)
        self.path = self.directory / "rc.xml"
        self.path.write_text('<labwc_config><tablet><map button="Tip" to="Left"/></tablet></labwc_config>')
        labwc = FakeLabwc()
        self.addCleanup(labwc.close)
        env = patch.dict(os.environ, {"WFDE_COMPOSITOR": "labwc", "WFDE_LABWC_CONFIG": str(self.directory),
                                      "WFDE_HELPER": helper(), "LABWC_PID": labwc.pid, "WAYLAND_DISPLAY": ""})
        env.start()
        self.addCleanup(env.stop)

    def test_tablets_and_touch_round_trip(self):
        ini = LabwcConfig()
        self.assertEqual(ini.tablets(), [])
        ini.set_tablets([{"name": "Wacom Movink 13 Pen", "output": "Wacom Tech Wacom DTH135 4EH01H1000229",
                          "rotate": 180, "min_pressure": 0.05}])
        ini.set_touch_output("Wacom Movink 13 Finger", "Wacom Tech Wacom DTH135 4EH01H1000229")
        self.assertTrue(ini.dirty)
        self.assertEqual(ini.touch_outputs(),
                         {"Wacom Movink 13 Finger": "Wacom Tech Wacom DTH135 4EH01H1000229"})
        ini.save()
        root = ET.parse(self.path).getroot()
        device = root.find("tablet/device")
        self.assertEqual(device.get("name"), "Wacom Movink 13 Pen")
        self.assertEqual(device.get("rotate"), "180")
        self.assertEqual(device.get("minPressure"), "0.05")
        self.assertIsNotNone(root.find("tablet/map"))
        self.assertEqual(root.find("touch").get("deviceName"), "Wacom Movink 13 Finger")
        ini = LabwcConfig()
        self.assertEqual(ini.tablets(), [{
            "name": "Wacom Movink 13 Pen", "output": "Wacom Tech Wacom DTH135 4EH01H1000229", "rotate": 180,
            "mouse_emulation": False, "relative": False, "sensitivity": 1.0, "min_pressure": 0.05,
            "max_pressure": 1.0}])
        ini.set_touch_output("Wacom Movink 13 Finger", "")
        ini.set_tablets([])
        ini.save()
        root = ET.parse(self.path).getroot()
        self.assertIsNone(root.find("tablet/device"))
        self.assertIsNone(root.find("touch"))

    def test_invalid_tablet_is_refused_before_saving(self):
        ini = LabwcConfig()
        for bad in ({"name": "Pen", "rotate": 45}, {"name": "Pen", "min_pressure": 0.9, "max_pressure": 0.5},
                    {"name": ""}):
            with self.assertRaises(ValueError):
                ini.set_tablets([bad])
        self.assertFalse(ini.dirty)


class QuirkTest(unittest.TestCase):
    def test_quirk_turns_smoothing_off_for_tablets(self):
        text = (Path(__file__).resolve().parents[1] / "data/libinput/90-wfde-tablet.quirks").read_text()
        self.assertIn("MatchUdevType=tablet", text)
        self.assertIn("AttrTabletSmoothing=0", text)


if __name__ == "__main__":
    unittest.main()
