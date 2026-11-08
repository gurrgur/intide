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
        self.manager.enter(other)
        self.manager.leave(self.button)
        self.assertIs(self.manager.button, other)
        self.manager.cancel(other)
        self.assertIsNone(self.manager.button)
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "hide")

    def test_limits_singletons_and_missing_anchor(self):
        for count in [0, 1, 65]:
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

    def test_anchor_and_group_reconciliation(self):
        self.manager.enter(self.button)
        self.manager._show()
        self.manager.reconcile()
        self.assertIs(self.manager.button, self.button)
        self.button.tasklist.preview_data.return_value = dict(output="HEADLESS-2", ids=[1, 3],
            anchor=dict(x=0, y=680, width=40, height=40))
        self.manager.reconcile()
        self.assertIsNone(self.manager.button)
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "hide")

    def test_removal_keeps_native_cards_but_reorder_cancels(self):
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
        self.assertIsNone(self.manager.button)

    def test_moved_window_still_mapped_cancels_group(self):
        self.manager.enter(self.button)
        self.manager._show()
        self.button.tasklist.tracker.windows = {1: object(), 2: object()}
        self.button.tasklist.preview_data.return_value = dict(self.manager.data, ids=[2])
        self.manager.reconcile()
        self.assertIsNone(self.manager.button)
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "hide")

    def test_appearance_metadata_and_change_cancellation(self):
        data = dict(self.button.tasklist.preview_data.return_value, dark=False, animations=False)
        self.button.tasklist.preview_data.return_value = data
        self.manager.enter(self.button)
        self.manager._show()
        sent = self.transport.send.call_args.args[0]
        self.assertIs(sent["dark"], False)
        self.assertIs(sent["animations"], False)
        self.button.tasklist.preview_data.return_value = dict(data, dark=True)
        self.manager.reconcile()
        self.assertIsNone(self.manager.button)
        self.assertEqual(self.transport.send.call_args.args[0]["action"], "hide")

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


if __name__ == "__main__":
    unittest.main()
