"""Capability consumers without a compositor, display, logind or real signals."""
import os
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import gi
gi.require_version("Gtk", "4.0")
from wfde.shell.windows import Window, WindowTracker, is_task
from wfde.shell.tasks import TaskList, TaskButton
from wfde.shell.taskbar import Taskbar
from wfde.shell.app import Shell
from wfde.shell.idle import Idle
from wfde.services.caffeine import Caffeine
from wfde.services import power


def backend(*capabilities):
    ipc = Mock()
    ipc.supports.side_effect = lambda name: name in capabilities
    return ipc


def window(**values):
    return Window(dict(id="epoch:1", type="toplevel", role="toplevel", **values), 1)


class ShellCapabilitiesTest(unittest.TestCase):
    def tracker(self, ipc):
        with patch("wfde.shell.windows.Wayfire.get", return_value=ipc):
            ipc.available = False
            return WindowTracker()

    def test_output_membership_includes_every_output_and_changes_emit(self):
        ipc = backend("output-membership")
        tracker = self.tracker(ipc)
        view = dict(id="epoch:1", type="toplevel", role="toplevel", mapped=True,
                    **{"output-name": "A", "output-names": ["A", "B"]})
        tracker.windows[view["id"]] = Window(view, 1)
        w = tracker.windows[view["id"]]
        self.assertTrue(tracker.on_output(w, "A"))
        self.assertTrue(tracker.on_output(w, "B"))
        self.assertFalse(tracker.on_output(w, "C"))
        with patch.object(tracker, "_changed") as changed:
            tracker._on_event(ipc, "view-set-output", {"view": dict(view, **{"output-names": ["A"]})})
            changed.assert_called_once()
        self.assertFalse(tracker.on_output(w, "B"))
        tracker.windows["empty"] = window()
        self.assertFalse(tracker.on_output(tracker.windows["empty"], "A"))
        self.assertTrue(is_task(view))
        self.assertFalse(is_task(dict(view, parent="epoch:parent")))

    def test_workspace_filter_is_not_guessed_from_geometry(self):
        tracker = self.tracker(backend())
        w = window(**{"output-name": "A", "geometry": {"x": -500, "width": 10}})
        tracker.outputs = {"A": {"geometry": {"width": 100, "height": 100}}}
        self.assertTrue(tracker.on_current_workspace(w))
        tracker.ipc = backend("workspace-membership", "window-geometry")
        self.assertFalse(tracker.on_current_workspace(w))

    def test_tasks_use_membership_and_keep_unknown_workspace_windows(self):
        tracker = self.tracker(backend("output-membership"))
        tracker.windows = {"epoch:1": window(**{"output-names": ["A", "B"]})}
        tasks = SimpleNamespace(tracker=tracker, taskbar=SimpleNamespace(connector="B"),
                                cfg={"taskbar.buttons_on": "own", "taskbar.current_workspace_only": True})
        self.assertEqual(TaskList._visible_windows(tasks), list(tracker.windows.values()))

    def test_grouping_preserves_pins_and_multiple_windows(self):
        app = Mock()
        app.get_id.return_value = "app.desktop"
        tasks = Mock(cfg={"pinned": ["app.desktop"]})
        tasks.apps.lookup.return_value = app
        tasks.apps.for_app_id.return_value = app
        wins = [window(**{"app-id": "app"}), window(**{"app-id": "app"})]
        tasks._visible_windows.return_value = wins
        groups = TaskList._build_groups(tasks)
        self.assertEqual([g.key for g in groups], ["app.desktop"])
        self.assertEqual(groups[0].windows, wins)

    def test_window_actions_preserve_opaque_ids_and_hints_when_supported(self):
        tracker = self.tracker(backend("minimize-hints"))
        w = window()
        for action, method in (("toggle", "wfde/toggle"), ("activate", "wfde/activate"),
                               ("minimize", "wfde/minimize"), ("close", "window-rules/close-view")):
            getattr(tracker, action)(w)
            tracker.ipc.try_call.assert_called_with(method, {"id": "epoch:1"})
        hints = [{"id": w.id, "x": 0}]
        tracker.set_hints(hints)
        tracker.ipc.try_call.assert_called_with("wfde/set-minimize-hints", {"hints": hints})

    def test_disconnect_clears_stale_windows(self):
        tracker = self.tracker(backend())
        tracker.windows = {"epoch:1": window()}
        tracker.outputs = {"A": {}}
        with patch.object(tracker, "_changed") as changed:
            tracker._on_disconnected()
            changed.assert_called_once()
        self.assertEqual(tracker.windows, {})
        self.assertEqual(tracker.outputs, {})

    def test_unsupported_hints_skip_ipc_but_hover_starts_fallback(self):
        tracker = self.tracker(backend())
        tracker.set_hints([{"id": "epoch:1"}])
        tracker.ipc.try_call.assert_not_called()
        tasklist = Mock(tracker=tracker, _hint_id=0)
        with patch("wfde.shell.tasks.GLib.timeout_add") as timer:
            TaskList.schedule_hints(tasklist)
            timer.assert_not_called()
        with patch("wfde.shell.tasks.PreviewManager.get") as previews:
            button = Mock(tasklist=tasklist)
            TaskButton._preview_enter(button)
            previews.return_value.enter.assert_called_once_with(button)

    def test_taskview_hidden_but_show_desktop_supported(self):
        bar = Mock(cfg={"taskbar": {"task_view": True, "show_desktop": True, "alignment": "left"}})
        with patch("wfde.shell.taskbar.Wayfire.get", return_value=backend("show-desktop")):
            Taskbar._apply_config(bar)
        bar.taskview.set_visible.assert_called_once_with(False)
        bar.show_desktop.set_visible.assert_called_once_with(True)
        ipc = backend("show-desktop")
        with patch("wfde.shell.app.Wayfire.get", return_value=ipc):
            Shell.show_desktop(Mock())
        ipc.try_call.assert_called_once_with("wfde/show-desktop")

    def test_taskview_native_trigger_orders_popup_release_and_exact_output(self):
        from wfde.common.ipc import Labwc
        ipc = Mock(spec=Labwc)
        ipc.supports.return_value = True
        bar = Mock(connector='DP-1')
        steps = []
        ipc.try_call.side_effect = lambda *args: steps.append(('request', args))
        bar.get_display.return_value.sync.side_effect = lambda: steps.append('sync')
        with patch('wfde.shell.taskbar.Wayfire.get', return_value=ipc), \
                patch('wfde.shell.taskbar.FlyoutManager.close_current', side_effect=lambda: steps.append('close')), \
                patch('wfde.shell.previews.PreviewManager._instance', None):
            Taskbar._toggle_overview(bar)
            self.assertEqual(steps, ['close', 'sync', ('request', ('wfde/overview-toggle', {'output-name': 'DP-1'}))])
            ipc.supports.return_value = False
            Taskbar._toggle_overview(bar)
            self.assertEqual(ipc.try_call.call_count, 1)
        ipc = backend('taskview')
        with patch('wfde.shell.taskbar.Wayfire.get', return_value=ipc), \
                patch('wfde.shell.taskbar.FlyoutManager.close_current'), \
                patch('wfde.shell.previews.PreviewManager._instance', None):
            Taskbar._toggle_overview(bar)
        ipc.try_call.assert_called_once_with('wfde/trigger', {'name': 'taskview'})

    def test_taskview_shown_only_with_negotiated_enabled_state(self):
        bar = Mock(cfg={'taskbar': {'task_view': True, 'show_desktop': True, 'alignment': 'left'}})
        with patch('wfde.shell.taskbar.Wayfire.get', return_value=backend('taskview')):
            Taskbar._apply_config(bar)
        bar.taskview.set_visible.assert_called_once_with(True)

    def test_no_focused_output_uses_first_monitor_without_request(self):
        ipc = backend()
        first = SimpleNamespace(connector="A")
        shell = SimpleNamespace(taskbars={"monitorA": first, "monitorB": SimpleNamespace(connector="B")})
        with patch("wfde.shell.app.Wayfire.get", return_value=ipc):
            self.assertIs(Shell.focused_taskbar(shell), first)
        ipc.try_call.assert_not_called()

    def test_caffeine_unsupported_never_acquires_logind(self):
        with patch.dict(os.environ, {"WFDE_COMPOSITOR": "wayfire"}):
            service = Caffeine()
        with patch("wfde.services.caffeine.Wayfire.get", return_value=backend()), \
                patch.object(service, "_acquire_logind") as acquire:
            service.set_enabled(True)
        acquire.assert_not_called()
        self.assertFalse(service.enabled)
        self.assertIn("unsupported", service.error)
        service.close()

    def idle(self):
        return SimpleNamespace(stop=Mock(), cfg={"power": {"screen_off_after": 30}, "commands.lock": "wfde-lock"},
                               power=SimpleNamespace(on_battery=False), _on_exit=Mock(), guard=Mock(),
                               locker="wfde-lock")

    def test_dpms_uses_output_power_not_modesets(self):
        idle = self.idle()
        with patch.dict(os.environ, {"WFDE_COMPOSITOR": "labwc"}), \
                patch("wfde.shell.idle.shutil.which", side_effect=lambda name: "/usr/bin/" + name), \
                patch("wfde.shell.idle.GLib.spawn_async", return_value=(99,)) as spawn, \
                patch("wfde.shell.idle.GLib.child_watch_add"):
            Idle.restart(idle)
        argv = spawn.call_args.args[0]
        self.assertIn("/usr/bin/wlopm --off '*'", argv)
        self.assertIn("/usr/bin/wlopm --on '*'", argv)
        self.assertIn("resume", argv)
        self.assertEqual(argv[:4], ["swayidle", "-C", "/dev/null", "-w"])
        self.assertIn("lock", argv)

    def test_missing_output_power_helper_warns_and_retains_lock(self):
        with patch.dict(os.environ, {"WFDE_COMPOSITOR": "labwc"}), \
                patch("wfde.shell.idle.shutil.which", side_effect=lambda name: name if name == "swayidle" else None), \
                patch("wfde.shell.idle.GLib.spawn_async", return_value=(99,)) as spawn, \
                patch("wfde.shell.idle.GLib.child_watch_add"), patch("builtins.print") as warning:
            Idle.restart(self.idle())
        self.assertIn("no safe output-power helper", warning.call_args.args[0])
        self.assertIn("lock", spawn.call_args.args[0])
        self.assertNotIn("resume", spawn.call_args.args[0])

    def test_shutdown_stops_idle_before_releasing_caffeine(self):
        calls = []
        shell = SimpleNamespace(idle=Mock(), caffeine=Mock())
        shell.idle.stop.side_effect = lambda: calls.append("stop")
        shell.caffeine.close.side_effect = lambda: calls.append("release")
        Shell._shutdown(shell)
        self.assertEqual(calls, ["stop", "release"])

    def test_restart_keeps_all_timers_and_manual_policy(self):
        idle = self.idle()
        idle.cfg["power"].update(lock_after=60, suspend_after=90, suspend_after_battery=45,
                                 lock_on_suspend=True)
        with patch.dict(os.environ, {"WFDE_COMPOSITOR": "labwc"}), \
                patch("wfde.shell.idle.shutil.which", side_effect=lambda n: "/usr/bin/" + n), \
                patch("wfde.shell.idle.GLib.spawn_async", return_value=(99,)) as spawn, \
                patch("wfde.shell.idle.GLib.child_watch_add"):
            Idle.restart(idle)
            self.assertIn("90", spawn.call_args.args[0])
            idle.power.on_battery = True
            Idle.restart(idle)
        argv = spawn.call_args.args[0]
        self.assertIn("45", argv)
        self.assertIn("60", argv)
        self.assertIn("systemctl suspend", argv)
        # The logind delay inhibitor (lock guard) locks before sleep, not swayidle.
        self.assertNotIn("before-sleep", argv)
        idle.cfg["power"]["lock_on_suspend"] = False
        with patch.dict(os.environ, {"WFDE_COMPOSITOR": "wayfire"}), \
                patch("wfde.shell.idle.shutil.which", return_value="/bin/helper"), \
                patch("wfde.shell.idle.GLib.spawn_async", return_value=(99,)) as spawn, \
                patch("wfde.shell.idle.GLib.child_watch_add"):
            Idle.restart(idle)
        self.assertNotIn("before-sleep", spawn.call_args.args[0])
        self.assertNotIn("resume", spawn.call_args.args[0])
        self.assertIn("lock", spawn.call_args.args[0])

    def test_logout_wayfire_retained(self):
        ipc = backend("exit")
        with patch("wfde.common.ipc.Wayfire.get", return_value=ipc):
            power.logout()
        ipc.try_call.assert_called_once_with("wfde/exit")

    def test_logout_rejects_unverified_or_other_session_process(self):
        with patch("wfde.common.ipc.Wayfire.get", return_value=backend()), \
                patch.dict(os.environ, {"LABWC_PID": "22", "XDG_SESSION_ID": "ours"}), \
                patch.object(power.os, "pidfd_open", return_value=5), \
                patch.object(power.os, "close") as close, \
                patch.object(power, "Path") as path, \
                patch.object(power.signal, "pidfd_send_signal") as kill:
            path.return_value.stat.return_value.st_uid = os.getuid()
            path.return_value.__truediv__.return_value.readlink.return_value.name = "labwc (deleted)"
            path.return_value.__truediv__.return_value.read_bytes.return_value = b"XDG_SESSION_ID=other\0"
            with self.assertRaisesRegex(RuntimeError, "this user's labwc session"):
                power.logout()
            kill.assert_not_called()
            close.assert_called_once_with(5)

    def test_logout_signals_only_verified_pidfd(self):
        for executable in ("labwc", "labwc (deleted)", "other (deleted)", "labwc-helper"):
            with self.subTest(executable=executable), \
                    patch("wfde.common.ipc.Wayfire.get", return_value=backend()), \
                    patch.dict(os.environ, {"LABWC_PID": "22", "XDG_SESSION_ID": "ours"}), \
                    patch.object(power.os, "pidfd_open", return_value=5), \
                    patch.object(power.os, "close") as close, patch.object(power, "Path") as path, \
                    patch.object(power.signal, "pidfd_send_signal") as kill:
                path.return_value.stat.return_value.st_uid = os.getuid()
                path.return_value.__truediv__.return_value.readlink.return_value.name = executable
                path.return_value.__truediv__.return_value.read_bytes.return_value = b"XDG_SESSION_ID=ours\0"
                if executable in ("labwc", "labwc (deleted)"):
                    power.logout()
                    kill.assert_called_once_with(5, power.signal.SIGTERM)
                else:
                    with self.assertRaisesRegex(RuntimeError, "this user's labwc session"):
                        power.logout()
                    kill.assert_not_called()
                close.assert_called_once_with(5)


if __name__ == "__main__":
    unittest.main()
