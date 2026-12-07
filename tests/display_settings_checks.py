"""No real IPC, output commands, windows or session config writes."""
import copy
import os
from pathlib import Path
import subprocess
import tempfile
import types
import unittest
from unittest.mock import Mock, patch

import gi
gi.require_version("Gtk", "4.0")
gi.require_version("Adw", "1")
from wfde.settings.pages import display
from wfde.common.ipc import IPCError


def output(name="eDP-1", hdr=False, hdr_available=False):
    return display.Output(dict(name=name, enabled=True, scale=2, position={"x": 30, "y": 50},
                               transform="normal", adaptive_sync=False, hdr=hdr,
                               hdr_available=hdr_available, modes=[
        dict(width=2880, height=1800, refresh=120.0, current=True),
        dict(width=1920, height=1080, refresh=60.000999, current=False)]))


class DisplayTest(unittest.TestCase):
    def setUp(self):
        self.client = Mock()
        self.client.call.return_value = {"result": "ok"}
        patcher = patch.object(display, "Wayfire", return_value=self.client)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.path = Path(self.directory.name) / "wayfire.ini"
        self.original = "# preserved\n[output:eDP-1]\nmode = auto\nscale = 2\n[other]\nkey = value\n"
        self.path.write_text(self.original)
        patcher = patch.dict(os.environ, WFDE_WAYFIRE_CONFIG=str(self.path))
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_resolution_callback_keeps_identity_scale_and_valid_rate(self):
        o = output()
        page = Mock(_busy=False, selected=o, outputs=[o], _res_list=[(2880, 1800), (1920, 1080)])
        display.DisplayPage._on_res(page, Mock(get_selected=lambda: 1), None)
        self.assertEqual((o.name, o.width, o.height, o.refresh, o.scale), ("eDP-1", 1920, 1080, 60.001, 2))
        self.assertEqual((o.x, o.y), (30, 50))
        page.mark_dirty.assert_called_once()
        request = display.output_request(o)
        self.assertEqual(request["refresh"], 60001)
        self.assertEqual(request["scale"], 2)

    def test_resolution_keeps_other_monitor_offsets(self):
        first, second = output(), output("DP-1")
        second.x, second.y = 2000, 300
        saved = second.snapshot()
        page = Mock(_busy=False, selected=first, outputs=[first, second], _res_list=[(1920, 1080)])
        display.DisplayPage._on_res(page, Mock(get_selected=lambda: 0), None)
        self.assertEqual((first.x, first.y), (30, 50))
        self.assertEqual(second.snapshot(), saved)

    def test_vrr_callback_and_busy_guard(self):
        o = output()
        page = Mock(_busy=False, selected=o, outputs=[o])
        display.DisplayPage._set(page, "vrr", True)
        self.assertTrue(o.vrr)
        page.mark_dirty.assert_called_once()
        page._busy = True
        display.DisplayPage._set(page, "vrr", False)
        self.assertTrue(o.vrr)

    def test_hdr_callback_and_support(self):
        o = output(hdr_available=True)
        page = Mock(_busy=False, selected=o, outputs=[o])
        display.DisplayPage._set(page, "hdr", True)
        self.assertTrue(o.hdr)
        self.assertIn(o.hdr, o.snapshot())
        page.mark_dirty.assert_called_once()
        self.assertEqual(display.output_request(o)["hdr"], True)
        # Off again, and a display without HDR reports no support at all.
        display.DisplayPage._set(page, "vrr", False)
        o.hdr = False
        self.assertFalse(display.output_request(o)["hdr"])
        self.assertFalse(output().hdr_available)
        self.assertFalse(output(hdr_available=True).hdr)

    def test_hdr_is_persisted_with_a_10_bit_depth(self):
        o = output(hdr_available=True)
        o.hdr = True
        preview = display.DisplayPreview([o])
        preview.persist()
        text = self.path.read_text()
        self.assertIn("hdr = true", text)
        self.assertIn("depth = 10", text)
        # Turning it back off removes the depth wfde added.
        o.hdr = False
        display.write_outputs([o])
        text = self.path.read_text()
        self.assertIn("hdr = false", text)
        self.assertNotIn("depth", text)

    def test_unsupported_hdr_never_persists(self):
        self.client.call.side_effect = IPCError("HDR (BT2020/PQ) is not supported")
        preview = display.DisplayPreview([output()])
        with self.assertRaisesRegex(IPCError, "HDR .* not supported"):
            preview.call("apply")
        self.assertEqual(self.path.read_text(), self.original)

    def test_preview_does_not_persist_until_keep(self):
        o = output()
        o.width, o.height, o.refresh, o.vrr = 1920, 1080, 60.001, True
        preview = display.DisplayPreview([o])
        preview.call("apply")
        self.assertEqual(self.path.read_text(), self.original)
        method, data = self.client.call.call_args.args
        self.assertEqual(method, "wfde/configure-outputs")
        self.assertEqual(data["outputs"], [dict(name="eDP-1", enabled=True, width=1920, height=1080,
            refresh=60001, x=30, y=50, scale=2.0, transform=0, vrr=True, hdr=False)])
        preview.persist()
        text = self.path.read_text()
        self.assertIn("mode = 1920x1080@60001", text)
        self.assertIn("vrr = true", text)
        self.assertIn("hdr = false", text)
        self.assertNotIn("depth", text)
        self.assertIn("key = value", text)
        preview.call("keep")
        preview.close()
        self.client.close.assert_called_once()

    def test_revert_restores_only_output_keys_and_native_state(self):
        preview = display.DisplayPreview([output()])
        preview.persist()
        self.path.write_text(self.path.read_text().replace("key = value", "key = new"))
        preview.revert()
        self.assertEqual(self.path.read_text(), self.original.replace("key = value", "key = new"))
        self.assertEqual(self.client.call.call_args.args[1], {"action": "revert"})

    def test_old_plugin_actionable_and_fail_closed(self):
        self.client.call.side_effect = IPCError("No such method")
        preview = display.DisplayPreview([output()])
        with self.assertRaisesRegex(IPCError, "updated wfde plugin.*new session"):
            preview.call("apply")
        self.assertEqual(self.path.read_text(), self.original)

    def test_rejected_resolution_and_vrr_never_persist(self):
        for error in ("Mode is not advertised", "VRR is not supported", "Compositor/backend did not apply"):
            self.client.call.side_effect = IPCError(error)
            preview = display.DisplayPreview([output()])
            with self.assertRaisesRegex(IPCError, error):
                preview.call("apply")
            self.assertEqual(self.path.read_text(), self.original)

    def test_invalid_reply_and_timeout_are_not_success(self):
        preview = display.DisplayPreview([output()])
        self.client.call.return_value = None
        with self.assertRaisesRegex(IPCError, "Invalid"):
            preview.call("apply")
        self.client.call.side_effect = TimeoutError("timeout")
        with self.assertRaises(TimeoutError):
            preview.call("apply")

    def test_persistence_checks_hardware_first(self):
        self.client.call.side_effect = IPCError("Display preview expired")
        preview = display.DisplayPreview([output()])
        with self.assertRaisesRegex(IPCError, "expired"):
            preview.persist()
        self.assertEqual(self.path.read_text(), self.original)

    def test_persistence_and_rollback_failures_surface(self):
        preview = display.DisplayPreview([output()])
        with patch.object(display.WayfireIni, "save", side_effect=OSError("disk full")):
            with self.assertRaisesRegex(OSError, "disk full"):
                preview.persist()
            self.client.call.side_effect = IPCError("rollback rejected")
            with self.assertRaisesRegex(IPCError, "disk full.*rollback rejected"):
                preview.revert()

    def test_unreadable_config_is_not_replaced(self):
        preview = display.DisplayPreview([output()])
        with patch("builtins.open", side_effect=PermissionError("denied")):
            with self.assertRaisesRegex(OSError, "denied"):
                preview.persist()
        self.assertEqual(self.path.read_text(), self.original)

    def page(self):
        o = output()
        saved = o.snapshot()
        current = copy.deepcopy(o)
        o.vrr = True
        return Mock(_pending=False, outputs=[o], _saved=[saved]), current

    def test_apply_failure_no_confirmation_or_write(self):
        page, current = self.page()
        self.client.call.side_effect = IPCError("VRR rejected")
        with patch.object(display, "read_outputs", return_value=[current]):
            display.DisplayPage.apply(page)
        page._confirm.assert_not_called()
        page._error.assert_called_once_with("VRR rejected")
        self.assertEqual(self.path.read_text(), self.original)
        self.client.close.assert_called_once()

    def test_apply_success_freezes_controls_and_confirms(self):
        page, current = self.page()
        with patch.object(display, "read_outputs", return_value=[current]):
            display.DisplayPage.apply(page)
        self.assertTrue(page._pending)
        page.set_sensitive.assert_called_once_with(False)
        page._confirm.assert_called_once()
        self.assertEqual(self.path.read_text(), self.original)

    def test_stale_or_disconnected_outputs_rejected_before_apply(self):
        for current in (None, []):
            page, _ = self.page()
            with patch.object(display, "read_outputs", return_value=current):
                display.DisplayPage.apply(page)
            page._error.assert_called_once()
            page._confirm.assert_not_called()
        self.client.call.assert_not_called()

    def test_read_output_command_failure_is_not_empty_success(self):
        with patch.object(display.shutil, "which", return_value="/fake/wlr-randr"), patch.object(
                display.subprocess, "run", side_effect=subprocess.CalledProcessError(1, "wlr-randr")):
            self.assertIsNone(display.read_outputs())

    def test_keep_post_reload_mismatch_reverts_and_reports_failure(self):
        page, _ = self.page()
        page._finish_preview = types.MethodType(display.DisplayPage._finish_preview, page)
        preview = Mock()
        preview.call.side_effect = IPCError("hardware mismatch")
        with patch.object(display.GLib, "timeout_add"):
            page._finish_preview(preview, keep=True)
        preview.revert.assert_called_once()
        preview.close.assert_called_once()
        page.revert.assert_called_once()
        page._error.assert_called_once_with("hardware mismatch")
        self.assertFalse(page._pending)

    def test_native_discovery_includes_capabilities_without_external_command(self):
        self.client.call.return_value = {"result": "ok", "outputs": [dict(
            name="DP-1", enabled=False, vrr_available=False, transform="flipped-90")]}
        with patch.object(display.subprocess, "run") as command:
            outputs = display.read_outputs()
        command.assert_not_called()
        self.client.call.assert_called_once_with("wfde/list-outputs", retry=False)
        self.client.close.assert_called_once()
        self.assertFalse(outputs[0].enabled)
        self.assertFalse(outputs[0].vrr_available)
        self.assertEqual(outputs[0].transform, "flipped-90")

    def test_all_eight_transforms_can_be_requested_and_persisted(self):
        o = output()
        self.assertEqual(len(display.TRANSFORMS), 8)
        for index, (transform, _) in enumerate(display.TRANSFORMS):
            o.transform = transform
            self.assertEqual(display.output_request(o)["transform"], index)
            display.write_outputs([o])
            self.assertIn(f"transform = {transform}", self.path.read_text())

    def test_confirmed_profile_save_failure_does_not_rollback_kept_hardware(self):
        page, _ = self.page()
        preview = Mock()
        preview.save_profile.side_effect = OSError("disk full")
        display.DisplayPage._finish_preview(page, preview, keep=True)
        preview.call.assert_called_once_with("keep")
        preview.revert.assert_not_called()
        preview.close.assert_called_once()
        self.assertEqual(page._saved, [page.outputs[0].snapshot()])
        self.assertIn("settings kept", page._error.call_args.args[0])
        self.assertFalse(page._pending)

    def test_keep_success_updates_baseline(self):
        page, _ = self.page()
        preview = Mock()
        display.DisplayPage._finish_preview(page, preview, keep=True)
        self.assertEqual(page._saved, [page.outputs[0].snapshot()])
        preview.call.assert_called_once_with("keep")
        preview.save_profile.assert_called_once()
        preview.revert.assert_not_called()
        preview.close.assert_called_once()
        page.set_sensitive.assert_called_once_with(True)

    def test_post_reload_rollback_mismatch_is_reported(self):
        page, current = self.page()
        with patch.object(display, "read_outputs", return_value=[current]):
            self.assertFalse(display.DisplayPage._verify_rollback(page))
        page._error.assert_not_called()
        with patch.object(display, "read_outputs", return_value=page.outputs):
            display.DisplayPage._verify_rollback(page)
        page._error.assert_called_once()

    def test_confirmation_defaults_to_revert_and_times_out(self):
        page, _ = self.page()
        preview = Mock()
        with patch.object(display.Adw, "AlertDialog") as alert, patch.object(display.GLib, "timeout_add_seconds") as timer, \
                patch.object(display.GLib, "timeout_add"), patch.object(display.GLib, "source_remove"):
            display.DisplayPage._confirm(page, preview)
            dialog = alert.return_value
            dialog.set_close_response.assert_called_once_with("revert")
            dialog.set_default_response.assert_called_once_with("revert")
            tick = timer.call_args.args[1]
            for _ in range(15):
                tick()
            dialog.close.assert_called_once()
            response = dialog.connect.call_args.args[1]
            response(dialog, "revert")
            page._finish_preview.assert_called_once_with(preview)
            preview.persist.assert_not_called()

    def test_keep_write_failure_reverts_and_shows_error(self):
        page, _ = self.page()
        preview = Mock()
        preview.persist.side_effect = OSError("disk full")
        with patch.object(display.Adw, "AlertDialog") as alert, patch.object(display.GLib, "timeout_add_seconds"), \
                patch.object(display.GLib, "timeout_add"), patch.object(display.GLib, "source_remove"):
            display.DisplayPage._confirm(page, preview)
            dialog = alert.return_value
            dialog.connect.call_args.args[1](dialog, "keep")
            page._finish_preview.assert_called_once_with(preview, error="disk full")


class ScaleSharpnessTest(unittest.TestCase):
    def test_blurry_scales_are_marked_per_mode(self):
        labels = display.scale_labels(1920, 1080)
        self.assertEqual(labels[display.SCALES.index(4 / 3)], "133%")
        self.assertEqual(labels[display.SCALES.index(1.75)], "175% (may look blurry)")
        self.assertFalse(display.scale_is_sharp(1.328125, 1920, 1080), "1/256 step, not a 1/120 step")
        self.assertFalse(display.scale_is_sharp(1.5, 1600, 1000), "666.67 logical pixels high")
        self.assertTrue(display.scale_is_sharp(1.5, 1800, 1200))


if __name__ == "__main__":
    unittest.main()
