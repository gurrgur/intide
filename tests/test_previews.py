import unittest
from types import SimpleNamespace
from unittest.mock import Mock, patch

from wfde.shell.previews import PreviewManager, PreviewTransport


class PreviewTests(unittest.TestCase):
    def setUp(self):
        self.transport = Mock()
        self.timer = Mock()
        self.timer.timeout_add.return_value = 10
        self.manager = PreviewManager(self.transport, self.timer)
        self.button = Mock()
        self.button.group.windows = [SimpleNamespace(id=1), SimpleNamespace(id=2)]
        self.button.tasklist.tracker.windows = {}
        self.button.tasklist.preview_data.return_value = dict(output="HEADLESS-1", ids=[1, 2],
            anchor=dict(x=10, y=680, width=40, height=40))
        self.flyouts = SimpleNamespace(current=None)
        self.flyout = patch.dict("sys.modules", {"wfde.shell.surface": SimpleNamespace(FlyoutManager=self.flyouts)})
        self.flyout.start()
        self.addCleanup(self.flyout.stop)

    def test_delayed_hover_and_bridge(self):
        self.manager.enter(self.button)
        self.timer.timeout_add.assert_called_with(300, self.manager._show)
        self.transport.send.assert_not_called()
        self.manager._show()
        self.manager.leave(self.button)
        calls = [c.args[0] for c in self.transport.send.call_args_list]
        self.assertEqual([c["action"] for c in calls], ["show", "leave"])
        self.assertEqual(calls[0]["anchor"]["y"], 680)
        self.assertLess(calls[0]["generation"], calls[1]["generation"])

    def test_leave_before_delay(self):
        self.manager.enter(self.button)
        self.manager.leave(self.button)
        self.timer.source_remove.assert_called_with(10)
        self.transport.send.assert_not_called()
        self.assertIsNone(self.manager.button)

    def test_replacement_stale_leave_and_removal(self):
        self.manager.enter(self.button)
        self.manager._show()
        other = Mock()
        other.group.windows = [1, 2]
        other.tasklist.preview_data.return_value = dict(self.manager.data, ids=[3],
            anchor=dict(x=60, y=680, width=40, height=40))
        self.manager.enter(other)
        self.manager.leave(self.button)  # GTK may deliver the old leave after the new enter
        self.manager._switch()
        self.assertIs(self.manager.button, other)
        self.manager.cancel(other)
        self.assertIsNone(self.manager.button)
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "hide")

    def test_running_to_empty_dismisses_without_stale_reconciliation(self):
        for count in (1, 2):
            with self.subTest(windows=count):
                self.button.group.windows = list(range(count))
                self.manager.enter(self.button)
                self.manager._show()
                old_generation = self.manager.generation
                empty = Mock()
                empty.group.windows = []
                self.manager.leave(self.button)
                self.manager.enter(empty)
                self.assertEqual(self.transport.send.call_args.args[0]["action"], "leave")
                self.manager._switch()
                self.assertEqual(self.transport.send.call_args.args[0]["action"], "dismiss")
                self.assertIs(self.manager.hovered, empty)
                self.assertIsNone(self.manager.button)
                self.assertIsNone(self.manager.data)
                self.assertEqual(self.manager.source, 0)
                self.transport.send.reset_mock()
                self.manager.reconcile()
                self.manager.leave(self.button)  # stale leave cannot clear actual hover
                self.manager._missed(old_generation)
                self.assertIs(self.manager.hovered, empty)
                self.transport.send.assert_not_called()
                self.manager.cancel()
                self.assertEqual(self.transport.send.call_args.args[0]["action"], "hide")

    def test_empty_hover_clears_first_hover_timer(self):
        self.manager.enter(self.button)
        empty = Mock()
        empty.group.windows = []
        self.manager.enter(empty)
        self.timer.source_remove.assert_called_with(10)
        self.assertEqual(self.manager.source, 0)
        self.assertIsNone(self.manager.button)
        self.transport.send.assert_not_called()

    def test_return_from_empty_reuses_tail_or_restores_first_hover_delay(self):
        self.manager.enter(self.button)
        self.manager._show()
        empty = Mock()
        empty.group.windows = []
        self.manager.enter(empty)
        self.manager._switch()
        dismissed = self.manager.generation
        self.manager.enter(self.button)
        self.manager._switch()
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "retarget")
        self.manager._missed(dismissed)  # late dismiss response cannot abandon retarget
        self.assertTrue(self.manager.sent)
        self.manager._missed(self.manager.generation)  # tail already finished
        self.assertFalse(self.manager.sent)
        self.timer.timeout_add.assert_called_with(300, self.manager._show)
        self.manager.enter(empty)
        self.assertEqual(self.manager.source, 0)
        self.manager._missed(self.manager.generation)
        self.assertIsNone(self.manager.button)
        self.manager.enter(self.button)
        self.timer.timeout_add.assert_called_with(300, self.manager._show)

    def test_single_window_hover(self):
        self.button.group.windows = [SimpleNamespace(id=1)]
        self.button.tasklist.preview_data.return_value["ids"] = [1]
        self.manager.enter(self.button)
        self.manager._show()
        self.assertEqual(self.transport.send.call_args.args[0]["ids"], [1])

    def test_click_is_immediate_and_always_uses_native_toggle(self):
        self.manager.enter(self.button)
        self.manager.toggle(self.button)
        self.timer.source_remove.assert_called_once_with(10)
        self.assertEqual(self.manager.source, 0)
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "toggle")
        self.manager.toggle(self.button)
        self.assertEqual([c.args[0]["action"] for c in self.transport.send.call_args_list],
                         ["toggle", "toggle"])
        # Native outside-click/escape/leave can dismiss without any client state event.
        self.manager.leave(self.button)
        self.manager.toggle(self.button)
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "toggle")

    def test_hover_shown_click_does_not_hide_before_toggle(self):
        self.manager.enter(self.button)
        self.manager._show()
        self.manager.toggle(self.button)
        self.assertEqual([c.args[0]["action"] for c in self.transport.send.call_args_list],
                         ["show", "toggle"])

    def test_limits_and_missing_anchor(self):
        for count in [0, 65]:
            self.button.group.windows = list(range(count))
            self.manager.enter(self.button)
            self.assertIsNone(self.manager.button)
        self.button.group.windows = [1, 2]
        self.manager.enter(self.button)
        self.button.tasklist.preview_data.return_value = None
        self.manager._show()
        self.transport.send.assert_not_called()

    def test_unmapped_shutdown_and_flyout(self):
        self.manager.enter(self.button)
        self.button.get_mapped.return_value = False
        self.manager._show()
        self.transport.send.assert_not_called()
        with patch.object(self.flyouts, "current", object()):
            self.manager.enter(self.button)
        self.assertIsNone(self.manager.button)
        self.manager.shutdown()
        self.transport.close.assert_called_once()

    def test_anchor_and_group_reconciliation_retargets(self):
        self.manager.enter(self.button)
        self.manager._show()
        self.manager.reconcile()
        self.assertIs(self.manager.button, self.button)
        self.button.tasklist.preview_data.return_value = dict(output="HEADLESS-2", ids=[1, 3],
            anchor=dict(x=0, y=680, width=40, height=40))
        self.manager.reconcile()
        self.assertIs(self.manager.button, self.button)
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "retarget")
        self.assertEqual(self.manager.data["output"], "HEADLESS-2")

    def test_removal_keeps_native_cards_but_reorder_retargets(self):
        self.manager.enter(self.button)
        self.manager._show()
        data = self.button.tasklist.preview_data.return_value.copy()
        data["ids"] = [2]
        self.button.tasklist.preview_data.return_value = data
        self.manager.reconcile()
        self.assertIs(self.manager.button, self.button)
        self.assertEqual(self.manager.data["ids"], [2])
        self.assertEqual(self.transport.send.call_count, 1)
        data = dict(data, ids=[2, 1])
        self.button.tasklist.preview_data.return_value = data
        self.manager.reconcile()
        self.assertIs(self.manager.button, self.button)
        self.assertEqual(self.manager.data["ids"], [2, 1])

    def test_moved_window_still_mapped_updates_group(self):
        self.manager.enter(self.button)
        self.manager._show()
        self.button.tasklist.tracker.windows = {1: object(), 2: object()}
        self.button.tasklist.preview_data.return_value = dict(self.manager.data, ids=[2])
        self.manager.reconcile()
        self.assertIs(self.manager.button, self.button)
        self.assertEqual(self.transport.send.call_args.args[0]["ids"], [2])

    def test_appearance_metadata_and_change_retargets(self):
        data = dict(self.button.tasklist.preview_data.return_value, dark=False, animations=False)
        self.button.tasklist.preview_data.return_value = data
        self.manager.enter(self.button)
        self.manager._show()
        sent = self.transport.send.call_args.args[0]
        self.assertIs(sent["dark"], False)
        self.assertIs(sent["animations"], False)
        self.button.tasklist.preview_data.return_value = dict(data, dark=True)
        self.manager.reconcile()
        self.assertIs(self.manager.button, self.button)
        self.assertTrue(self.transport.send.call_args.args[0]["dark"])

    def test_task_popover_blocks_hover_on_other_monitor(self):
        popover = Mock()
        PreviewManager.popovers.add(popover)
        try:
            self.manager.enter(self.button)
            self.assertIsNone(self.manager.button)
        finally:
            PreviewManager.popovers.discard(popover)

    def test_transport_backlog_is_bounded_and_fails_closed(self):
        import threading
        from collections import deque
        worker = object.__new__(PreviewTransport)
        worker.condition = threading.Condition()
        worker.pending = deque([{}] * 8)
        worker.stopped = False
        worker.send(dict(action="show", generation=9))
        self.assertEqual(list(worker.pending), [dict(action="hide", generation=9)])
        worker.close()
        worker.send(dict(action="show", generation=10))
        self.assertFalse(worker.pending)

    def test_scrubbing_uses_latest_immediate_state_and_toggle(self):
        self.manager.enter(self.button)
        self.manager._show()
        buttons = []
        for i in (3, 4):
            button = Mock()
            button.group.windows = [i]
            button.tasklist.preview_data.return_value = dict(self.manager.data, ids=[i],
                anchor=dict(x=i * 40, y=680, width=40, height=40))
            buttons.append(button)
            previous = self.manager.button
            self.manager.leave(previous)
            self.manager.enter(button)
            self.manager.leave(previous)  # stale GTK leave must not dismiss new owner
            self.manager._switch()
            self.manager.reconcile()
        self.assertEqual([c.args for c in self.timer.timeout_add.call_args_list],
                         [(300, self.manager._show), (200, self.manager._switch), (200, self.manager._switch)])
        self.assertEqual([c.args[0]["action"] for c in self.transport.send.call_args_list],
                         ["show", "leave", "retarget", "leave", "retarget"])
        self.assertEqual(self.manager.data["ids"], [4])
        self.manager.toggle(buttons[-1])
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "toggle")
        self.manager.cancel()
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "hide")

    def test_passing_over_a_button_keeps_the_open_preview(self):
        self.manager.enter(self.button)
        self.manager._show()
        neighbour = Mock()
        neighbour.group.windows = [3]
        neighbour.tasklist.preview_data.return_value = dict(self.manager.data, ids=[3])
        self.manager.leave(self.button)
        self.manager.enter(neighbour)       # on the way up to the cards
        self.timer.timeout_add.assert_called_with(PreviewManager.SWITCH_DELAY, self.manager._switch)
        self.manager.leave(neighbour)       # ... and off it again before the delay
        self.timer.source_remove.assert_called_with(10)
        self.assertIs(self.manager.button, self.button)
        self.assertEqual([c.args[0]["action"] for c in self.transport.send.call_args_list], ["show", "leave"])
        self.assertEqual(self.manager.data["ids"], [1, 2])

    def test_staying_on_another_button_switches_after_the_delay(self):
        self.manager.enter(self.button)
        self.manager._show()
        other = Mock()
        other.group.windows = [3]
        other.tasklist.preview_data.return_value = dict(self.manager.data, ids=[3])
        self.manager.leave(self.button)
        self.manager.enter(other)
        self.assertIs(self.manager.button, self.button)   # not yet
        self.manager._switch()
        self.assertIs(self.manager.button, other)
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "retarget")
        self.assertEqual(self.manager.data["ids"], [3])
        # Cancelling the pending button cancels the switch.
        third = Mock()
        third.group.windows = [4]
        self.manager.enter(third)
        self.manager.cancel(third)
        self.assertEqual(self.manager.source, 0)
        self.assertIsNone(self.manager.pending)

    def test_native_miss_restores_delay_only_for_latest_hover(self):
        self.manager.enter(self.button)
        self.manager._show()
        self.manager._show()
        generation = self.manager.generation
        self.manager._missed(generation - 1)
        self.assertTrue(self.manager.sent)
        self.manager._missed(generation)
        self.assertFalse(self.manager.sent)
        self.timer.timeout_add.assert_called_with(300, self.manager._show)
        self.manager._show()
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "show")
        self.manager.cancel()
        self.manager._missed(generation)
        self.assertIsNone(self.manager.button)

    def test_missed_reconciliation_after_leave_does_not_resurrect(self):
        self.manager.enter(self.button)
        self.manager._show()
        self.manager.leave(self.button)
        self.timer.timeout_add.reset_mock()
        self.button.tasklist.preview_data.return_value = dict(self.manager.data,
            anchor=dict(x=60, y=680, width=40, height=40))
        self.manager.reconcile()
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "retarget")
        self.manager._missed(self.manager.generation)
        self.assertFalse(self.manager.sent)
        self.assertEqual(self.manager.source, 0)
        self.timer.timeout_add.assert_not_called()
        self.manager.reconcile()
        self.manager.enter(self.button)
        self.timer.timeout_add.assert_called_once_with(300, self.manager._show)

    def test_toggle_without_hover_does_not_schedule_missed_show(self):
        self.manager.toggle(self.button)
        self.manager._missed(self.manager.generation)
        self.timer.timeout_add.assert_not_called()
        self.assertFalse(self.manager.sent)

    def test_stale_leave_does_not_clear_new_button_hover(self):
        self.manager.enter(self.button)
        other = Mock()
        other.group.windows = [3]
        self.manager.enter(other)
        self.manager.leave(self.button)
        self.assertIs(self.manager.hovered, other)

    def test_initial_scrub_replaces_delay_and_invalid_update_cancels(self):
        self.manager.enter(self.button)
        other = Mock()
        other.group.windows = [3]
        other.tasklist.preview_data.return_value = dict(output="HEADLESS-1", ids=[3],
            anchor=dict(x=60, y=680, width=40, height=40))
        self.manager.enter(other)
        self.timer.source_remove.assert_called_with(10)
        self.transport.send.assert_not_called()
        self.manager._show()
        self.assertEqual(self.manager.data["ids"], [3])
        other.tasklist.preview_data.return_value = None
        self.manager.reconcile()
        self.assertIsNone(self.manager.button)
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "hide")

    def test_transport_coalesces_only_consecutive_hover_states(self):
        import threading
        from collections import deque
        worker = object.__new__(PreviewTransport)
        worker.condition = threading.Condition()
        worker.pending = deque()
        worker.stopped = False
        for action, generation in [("show", 1), ("show", 2), ("toggle", 3),
                                   ("retarget", 4), ("retarget", 5)]:
            worker.send(dict(action=action, generation=generation))
        self.assertEqual([d["generation"] for d in worker.pending], [2, 3, 5])

    def test_transport_reports_native_miss_on_main_loop(self):
        import threading
        from collections import deque
        worker = object.__new__(PreviewTransport)
        worker.condition = threading.Condition()
        worker.pending = deque([dict(action="retarget", generation=7)])
        worker.stopped = False
        worker.missed = Mock()
        def reply(*args, **kwargs):
            worker.stopped = True
            return dict(result="ok", visible=False)
        client = Mock()
        client.call.side_effect = reply
        with patch("wfde.shell.previews.Wayfire", return_value=client), \
                patch("wfde.shell.previews.GLib.idle_add") as idle:
            worker._run()
        idle.assert_called_once_with(worker.missed, 7)

    def test_old_plugin_failure_closes_connection(self):
        from wfde.common.ipc import IPCError
        client = Mock()
        # Exercise worker synchronously, without timing-dependent thread assertions.
        worker = object.__new__(PreviewTransport)
        import threading
        from collections import deque
        worker.condition = threading.Condition()
        worker.pending = deque([{"action": "show", "generation": 1}])
        worker.stopped = False
        def fail(*args, **kwargs):
            worker.stopped = True
            raise IPCError("No such method")
        client.call.side_effect = fail
        with patch("wfde.shell.previews.Wayfire", return_value=client) as factory:
            worker._run()
        factory.assert_called_once_with(timeout=0.5)
        client.call.assert_called_once_with("wfde/task-preview", {"action": "show", "generation": 1}, retry=False)
        self.assertGreaterEqual(client.close.call_count, 1)


class Clock:
    def __init__(self):
        self.now = 0
        self.next_id = 0
        self.sources = {}

    def timeout_add(self, delay, callback):
        self.next_id += 1
        self.sources[self.next_id] = (self.now + delay, callback)
        return self.next_id

    def source_remove(self, source):
        self.sources.pop(source, None)

    def advance(self, elapsed):
        end = self.now + elapsed
        while self.sources:
            source = min(self.sources, key=lambda s: self.sources[s][0])
            at, callback = self.sources[source]
            if at > end:
                break
            self.sources.pop(source)
            self.now = at
            callback()
        self.now = end


class WindowListHoverTests(unittest.TestCase):
    def setUp(self):
        from wfde.shell.windowlist import WindowList
        self.timer = Clock()
        ipc = Mock()
        ipc.supports.return_value = False
        self.ipc = ipc
        with patch("wfde.shell.previews.Wayfire.get", return_value=ipc), \
                patch("wfde.shell.previews.Gio.Application.get_default", return_value=None), \
                patch("wfde.shell.previews.PreviewTransport") as transport:
            self.manager = PreviewManager(timer=self.timer)
            transport.assert_not_called()
        self.popup = WindowList(self.manager)
        self.popup.show = Mock(side_effect=lambda b: self.popup._stop_leave())
        self.popup.update = Mock()
        self.manager.popup = self.popup
        self.button = self.button_with(["epoch:1"])
        flyout = patch.dict("sys.modules", {"wfde.shell.surface": SimpleNamespace(
            FlyoutManager=SimpleNamespace(current=None))})
        flyout.start()
        self.addCleanup(flyout.stop)
        self.addCleanup(self.manager.shutdown)

    def button_with(self, ids):
        b = Mock()
        b.group.windows = [SimpleNamespace(id=i) for i in ids]
        b.tasklist.preview_data.return_value = {"ids": ids}
        return b

    def open(self):
        self.manager.enter(self.button)
        self.timer.advance(299)
        self.popup.show.assert_not_called()
        self.timer.advance(1)
        self.assertTrue(self.manager.sent)

    def test_initial_delay_grace_bridge_and_popup_hover(self):
        self.open()
        self.manager.leave(self.button)
        self.timer.advance(399)
        self.assertTrue(self.manager.sent)
        self.popup.enter()
        self.timer.advance(1000)
        self.assertTrue(self.manager.sent)
        self.popup.leave()
        self.timer.advance(400)
        self.assertFalse(self.manager.sent)
        self.assertIsNone(self.manager.button)

    def test_crossing_neighbour_keeps_owner_and_popup_cancels_dwell(self):
        self.open()
        other = self.button_with(["epoch:2"])
        self.manager.leave(self.button)
        self.manager.enter(other)
        self.timer.advance(100)
        self.manager.leave(other)
        self.popup.enter()
        self.timer.advance(1000)
        self.assertIs(self.manager.button, self.button)
        self.manager.enter(other)
        self.timer.advance(199)
        self.assertIs(self.manager.button, self.button)
        self.timer.advance(1)
        self.assertIs(self.manager.button, other)

    def test_empty_dwell_dismisses_and_next_hover_delays(self):
        self.open()
        empty = self.button_with([])
        self.manager.leave(self.button)
        self.manager.enter(empty)
        self.timer.advance(199)
        self.assertTrue(self.manager.sent)
        self.timer.advance(1)
        self.assertFalse(self.manager.sent)
        self.assertIsNone(self.manager.button)
        self.popup.show.reset_mock()
        self.manager.enter(self.button)
        self.timer.advance(299)
        self.popup.show.assert_not_called()
        self.timer.advance(1)
        self.popup.show.assert_called_once_with(self.button)

    def test_text_list_has_no_native_cap_and_always_reconciles_metadata(self):
        self.button = self.button_with([f"epoch:{i}" for i in range(100)])
        self.open()
        self.manager.reconcile()
        self.popup.update.assert_called_once()
        self.button.group.windows.clear()
        self.manager.reconcile()
        self.assertFalse(self.manager.sent)

    def test_disconnect_and_popup_unmap_cancel_without_resurrection(self):
        self.open()
        disconnected = next(c.args[1] for c in self.ipc.connect.call_args_list
                            if c.args[0] == "disconnected")
        disconnected()
        self.timer.advance(1000)
        self.assertFalse(self.manager.sent)
        self.popup.show.reset_mock()
        self.open()
        pop = Mock()
        self.popup.popover = pop
        self.popup._unmapped(pop)
        self.timer.advance(1000)
        self.assertFalse(self.manager.sent)
        self.assertIsNone(self.manager.hovered)
        self.assertEqual(self.timer.sources, {})

    def test_cancellation_clears_both_timers_without_resurrection(self):
        self.open()
        self.manager.leave(self.button)
        self.manager.enter(self.button_with(["epoch:2"]))
        self.manager.cancel()
        self.assertEqual(self.timer.sources, {})
        self.timer.advance(2000)
        self.assertIsNone(self.manager.button)
        self.assertFalse(self.manager.sent)


if __name__ == "__main__":
    unittest.main()
