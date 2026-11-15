"""Backend contract checks; no live compositor needed."""
import os
import json
import shlex
import shutil
import subprocess
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from gi.repository import GLib
from wfde.common.ipc import Labwc, IPCError


HELPER = '''#!/usr/bin/env python3
import json, sys
print(json.dumps({"event":"view-mapped", "view":{"id":"epoch-1"}}), flush=True)
print('{"ready":true}', flush=True)
for line in sys.stdin:
    r=json.loads(line)
    if r['data'].get('id') == 'dead':
        print(json.dumps({'seq':r['seq'],'error':'stale or unknown window ID'}),flush=True)
    elif r['method']=='window-rules/list-views':
        print(json.dumps({'seq':r['seq'],'result':[{'id':'epoch-1','output-names':['A','B']}]}),flush=True)
    else:
        print(json.dumps({'seq':r['seq'],'result':True}),flush=True)
'''


class BackendTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        helper = Path(self.tmp.name) / 'helper'
        helper.write_text(HELPER)
        helper.chmod(0o700)
        self.env = patch.dict(os.environ, {'WFDE_LABWC_HELPER': str(helper),
                                          'WAYLAND_DISPLAY': 'test'})
        self.env.start()
        self.backend = Labwc(timeout=1)

    def tearDown(self):
        self.backend.close()
        self.env.stop()
        self.tmp.cleanup()

    def test_snapshot_then_watch_and_actions(self):
        events = []
        self.backend.connect('event', lambda obj, name, data: events.append((name, data)))
        views = self.backend.call('window-rules/list-views')
        self.assertEqual(views[0]['output-names'], ['A', 'B'])
        self.assertTrue(self.backend.ready)
        self.backend.watch()
        context = GLib.MainContext.default()
        while context.pending():
            context.iteration(False)
        self.assertEqual(events[0][0], 'view-mapped')
        self.assertTrue(self.backend.call('wfde/activate', {'id': 'epoch-1'}))
        with self.assertRaisesRegex(IPCError, 'stale'):
            self.backend.call('wfde/activate', {'id': 'dead'})

    def test_disconnect_stops_detached_event_batch(self):
        delivered = []
        def event(obj, name, data):
            delivered.append(data['view']['id'])
            obj.close()
        self.backend.connect('event', event)
        self.backend.connect('disconnected', lambda obj: delivered.append('disconnected'))
        self.backend.watch()
        self.backend._pending.append({'event': 'view-mapped', 'view': {'id': 'stale'}})
        context = GLib.MainContext.default()
        while context.pending():
            context.iteration(False)
        self.assertEqual(delivered, ['epoch-1', 'disconnected'])
        self.assertFalse(self.backend._watching)

    def test_failed_request_stops_detached_event_batch(self):
        delivered = []
        def event(obj, name, data):
            delivered.append(data['view']['id'])
            obj._process.kill()
            obj._process.wait()
            with self.assertRaises(IPCError):
                obj.call('wfde/activate', {'id': 'epoch-1'})
        self.backend.connect('event', event)
        self.backend.connect('disconnected', lambda obj: delivered.append('disconnected'))
        self.backend.watch()
        self.backend._pending.append({'event': 'view-mapped', 'view': {'id': 'stale'}})
        context = GLib.MainContext.default()
        while context.pending():
            context.iteration(False)
        self.assertEqual(delivered, ['epoch-1', 'disconnected'])

    def test_request_only_and_unwatched_events_are_dropped(self):
        helper = Path(os.environ['WFDE_LABWC_HELPER'])
        helper.write_text(HELPER.replace("    r=json.loads(line)", '''    r=json.loads(line)
    for i in range(1000):
        print(json.dumps({'event':'view-mapped','view':{'id':str(i)}}), flush=True)'''))
        for _ in range(3):
            self.backend.call('window-rules/list-views')
            self.assertEqual(self.backend._pending, [])
        self.backend.watch()
        self.backend.unwatch()
        for _ in range(3):
            self.backend.call('window-rules/list-views')
            self.assertEqual(self.backend._pending, [])
        self.assertEqual(self.backend._idle, 0)

    def test_watch_snapshot_is_ordering_barrier(self):
        self.backend._start()
        self.backend._known_views = {'closed': {'id': 'closed'}}
        self.backend._watching = True
        self.backend._sync_seq = 42
        messages = [
            {'event': 'view-mapped', 'view': {'id': 'obsolete'}},
            {'seq': 42, 'result': [{'id': 'existing', 'title': 'initial'}]},
            {'event': 'view-title-changed', 'view': {'id': 'existing', 'title': 'new'}},
        ]
        body = b''.join(json.dumps(msg).encode() + b'\n' for msg in messages)
        with patch('wfde.common.ipc.os.read', return_value=body):
            self.backend._read_lines()
        self.assertEqual([msg['event'] for msg in self.backend._pending],
                         ['view-unmapped', 'view-mapped', 'view-title-changed'])
        self.assertEqual([msg['view']['id'] for msg in self.backend._pending],
                         ['closed', 'existing', 'existing'])
        self.assertEqual(self.backend._pending[-1]['view']['title'], 'new')

    def test_unwatch_stops_detached_batch(self):
        delivered = []
        def event(obj, name, data):
            delivered.append(data['view']['id'])
            obj.unwatch()
        self.backend.connect('event', event)
        self.backend.watch()
        self.backend._pending.append({'event': 'view-mapped', 'view': {'id': 'stale'}})
        context = GLib.MainContext.default()
        while context.pending():
            context.iteration(False)
        self.assertEqual(delivered, ['epoch-1'])

    def test_unsupported_is_explicit(self):
        for name in ('task-preview', 'configure-outputs', 'pick-view', 'trigger', 'inhibit-idle', 'set-minimize-hints'):
            with self.assertRaisesRegex(IPCError, 'does not support'):
                self.backend.call('wfde/' + name)
        self.assertFalse(self.backend.supports('workspace-membership'))
        self.assertFalse(self.backend.supports('task-preview'))
        self.assertTrue(self.backend.supports('show-desktop'))
        self.assertIsNone(self.backend._process)

    def test_death_disconnects_once_and_never_restarts(self):
        disconnected = []
        self.backend.connect('disconnected', lambda obj: disconnected.append(True))
        self.backend.call('window-rules/list-views')
        process = self.backend._process
        process.kill()
        process.wait()
        self.assertFalse(self.backend.available)
        self.assertFalse(self.backend.ready)
        with self.assertRaisesRegex(IPCError, 'disconnected'):
            self.backend.call('wfde/activate', {'id': 'epoch-1'})
        self.backend.close()
        self.assertEqual(disconnected, [True])
        self.assertIs(self.backend._process, process)

    def advertise(self, supported=True, enabled=True):
        helper = Path(os.environ['WFDE_LABWC_HELPER'])
        event = json.dumps({'event': 'capabilities-changed', 'overview': supported,
                            'overview-enabled': enabled})
        helper.write_text(HELPER.replace("print('{\"ready\":true}', flush=True)",
                          f"print({event!r}, flush=True)\nprint('{{\"ready\":true}}', flush=True)"))

    def test_negotiation_absent_disabled_and_enabled(self):
        self.assertFalse(self.backend.supports('overview'))
        self.assertFalse(self.backend.supports('taskview'))
        self.backend.close()
        self.advertise(enabled=False)
        self.backend.reconnect()
        self.assertTrue(self.backend.supports('overview'))
        self.assertFalse(self.backend.supports('taskview'))
        self.backend.close()
        self.advertise()
        self.backend.reconnect()
        self.assertTrue(self.backend.supports('taskview'))
        self.assertFalse(self.backend.supports('workspace-membership'))
        self.assertFalse(self.backend.supports('trigger'))
        self.assertTrue(self.backend.call('wfde/overview-toggle', {'output-name': 'A'}))

    def test_capabilities_updates_bypass_filtered_window_watch(self):
        self.advertise()
        self.backend.watch(['view-mapped'])
        changes = []
        self.backend.connect('capabilities-changed', lambda *_: changes.append(True))
        msg = b'{"event":"capabilities-changed","overview":false,"overview-enabled":false}\n'
        self.backend._sync_seq = 42
        with patch('wfde.common.ipc.os.read', return_value=msg):
            self.backend._read_lines()
        self.assertEqual(changes, [True])
        self.assertFalse(self.backend.supports('overview'))
        self.assertFalse(self.backend.supports('taskview'))

    def test_restart_clears_capabilities_reconciles_views_no_replay(self):
        self.advertise()
        self.backend.watch()
        self.assertTrue(self.backend.supports('taskview'))
        old_process = self.backend._process
        old_process.kill()
        old_process.wait()
        self.assertFalse(self.backend.available)
        self.assertFalse(self.backend.supports('overview'))
        self.advertise(supported=False, enabled=True)
        self.backend.reconnect()
        self.assertIsNot(self.backend._process, old_process)
        self.assertTrue(self.backend._watching)
        self.assertFalse(self.backend.supports('taskview'))
        self.assertEqual(self.backend._known_views.keys(), {'epoch-1'})

    def test_toggle_error_is_propagated_without_retry(self):
        self.advertise()
        with self.assertRaisesRegex(IPCError, 'stale'):
            self.backend.call('wfde/overview-toggle', {'id': 'dead'})
        self.assertEqual(self.backend._seq, 1)

    def test_window_tracker_recovers_snapshot_and_outputs_after_restart(self):
        from wfde.shell.windows import WindowTracker
        views = [{'id': 'old-1', 'type': 'toplevel', 'role': 'toplevel'},
                 {'id': 'old-2', 'type': 'toplevel', 'role': 'toplevel'}]
        helper = Path(os.environ['WFDE_LABWC_HELPER'])
        helper.write_text(HELPER.replace("[{'id':'epoch-1','output-names':['A','B']}]", repr(views)))
        context = GLib.MainContext.default()
        with patch('wfde.shell.windows.Wayfire.get', return_value=self.backend), \
                patch.object(self.backend, '_outputs', return_value=[{'name': 'A'}]):
            tracker = WindowTracker()
            while context.pending():
                context.iteration(False)
            self.assertEqual(set(tracker.windows), {'old-1', 'old-2'})
            self.backend._process.kill()
            self.backend._process.wait()
            self.assertFalse(self.backend.available)
            self.assertFalse(tracker.windows)
            helper.write_text(helper.read_text().replace('old-', 'new-'))
            self.backend.reconnect()
            while context.pending():
                context.iteration(False)
            self.assertEqual(set(tracker.windows), {'new-1', 'new-2'})
            self.assertEqual(set(tracker.outputs), {'A'})

    def test_failed_resubscribe_keeps_watch_intent_until_healthy_restart(self):
        from wfde.shell.windows import WindowTracker
        views = [{'id': 'before', 'type': 'toplevel', 'role': 'toplevel'}]
        helper = Path(os.environ['WFDE_LABWC_HELPER'])
        healthy = HELPER.replace("[{'id':'epoch-1','output-names':['A','B']}]", repr(views))
        helper.write_text(healthy)
        context = GLib.MainContext.default()
        with patch('wfde.shell.windows.Wayfire.get', return_value=self.backend), \
                patch.object(self.backend, '_outputs', return_value=[{'name': 'A'}]):
            tracker = WindowTracker()
            while context.pending():
                context.iteration(False)
            self.assertEqual(set(tracker.windows), {'before'})
            self.backend._process.kill()
            self.backend._process.wait()
            self.assertFalse(self.backend.available)
            # Handshake succeeds, but the first resubscription snapshot loses its
            # connection. The next healthy helper must still receive a watch.
            helper.write_text(healthy.replace("    r=json.loads(line)",
                "    r=json.loads(line)\n    if r['method']=='window-rules/list-views': sys.exit(1)"))
            with self.assertRaises(IPCError):
                self.backend.reconnect()
            self.assertTrue(self.backend._resume_watch)
            self.assertFalse(tracker.windows)
            helper.write_text(healthy.replace('before', 'after'))
            self.backend.reconnect()
            while context.pending():
                context.iteration(False)
            self.assertTrue(self.backend._watching)
            self.assertEqual(set(tracker.windows), {'after'})
            self.assertEqual(set(tracker.outputs), {'A'})

    def test_failed_reconnect_does_not_emit_repeated_disconnects(self):
        with patch.dict(os.environ, WFDE_LABWC_HELPER='/nonexistent-wfde-helper'):
            disconnected = []
            self.backend.connect('disconnected', lambda *_: disconnected.append(True))
            for _ in range(3):
                with self.assertRaises(IPCError):
                    self.backend.reconnect()
            self.assertEqual(disconnected, [True])

    def test_overview_monitor_shares_timer_backs_off_and_forgets_dead_widgets(self):
        from wfde.common.overview import _Monitor
        from unittest.mock import Mock
        import gc
        class Widget:
            pass
        widget, other = Widget(), Widget()
        monitor = _Monitor(self.backend)
        notifications = []
        def changed(target, supported, enabled):
            notifications.append((supported, enabled))
        with patch('gi.repository.GLib.timeout_add_seconds', return_value=123) as timer, \
                patch.object(self.backend, 'reconnect', side_effect=IPCError('missing')) as reconnect:
            monitor.add(widget, changed, False)
            monitor.add(other, changed, False)
            self.assertEqual(timer.call_count, 1)
            for expected in (4, 8, 16, 30, 30):
                monitor.poll()
                self.assertEqual(monitor.delay, expected)
            self.assertEqual(reconnect.call_count, 5)
            del widget, other
            gc.collect()
            monitor.poll()
            self.assertFalse(monitor.observers)
            self.assertEqual(reconnect.call_count, 5)
            self.assertEqual(notifications, [(False, False), (False, False)])

    def test_timeout_does_not_replay(self):
        helper = Path(os.environ['WFDE_LABWC_HELPER'])
        helper.write_text('#!/usr/bin/env python3\nimport sys\nsys.stdin.read()\n')
        self.backend._timeout = 0.05
        with self.assertRaisesRegex(IPCError, 'timed out'):
            self.backend.call('window-rules/list-views')
        self.assertFalse(self.backend.available)


class NativeCallbackTests(unittest.TestCase):
    def test_atomic_batches_and_nul_frame_recovery(self):
        root = Path(__file__).resolve().parents[1]
        if not all(shutil.which(tool) for tool in ('cc', 'wayland-scanner', 'pkg-config')):
            self.skipTest('native compiler tools unavailable')
        flags = subprocess.run(['pkg-config', '--cflags', '--libs', 'wayland-client', 'json-c'],
                               capture_output=True, text=True)
        if flags.returncode:
            self.skipTest('native development dependencies unavailable')
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            xml = root / 'native/protocols/wlr-foreign-toplevel-management-unstable-v1.xml'
            for mode, output in [('client-header', 'foreign-toplevel.h'), ('private-code', 'foreign-toplevel.c')]:
                subprocess.run(['wayland-scanner', mode, str(xml), str(tmp / output)], check=True)
            xml = root / 'native/protocols/wfde-overview-v1.xml'
            for mode, output in [('client-header', 'overview-control.h'), ('private-code', 'overview-control.c')]:
                subprocess.run(['wayland-scanner', mode, str(xml), str(tmp / output)], check=True)
            executable = tmp / 'test-native'
            subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-I' + str(tmp),
                            str(root / 'tests/test_labwc_native.c'), str(tmp / 'foreign-toplevel.c'), str(tmp / 'overview-control.c'),
                            *shlex.split(flags.stdout), '-o', str(executable)], check=True)
            result = subprocess.run([str(executable)], capture_output=True, text=True, check=True)
            messages = [json.loads(line) for line in result.stdout.splitlines()]
            replies = {msg['seq']: msg for msg in messages if 'seq' in msg}
            self.assertEqual(replies[901]['error'], 'overview inhibited')
            self.assertIs(replies[902]['result'], True)
            self.assertEqual(replies[903]['error'], 'overview unavailable')
            self.assertEqual(replies[904]['error'], 'unknown overview output')
            self.assertEqual(messages[-2]['error'], 'NUL in JSON request')
            self.assertEqual(messages[-1]['seq'], 77)
            self.assertEqual(len(messages[-1]['result']), 1)


if __name__ == '__main__':
    unittest.main()
