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
        self.assertFalse(Labwc.supports('workspace-membership'))
        self.assertFalse(Labwc.supports('task-preview'))
        self.assertTrue(Labwc.supports('show-desktop'))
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
            executable = tmp / 'test-native'
            subprocess.run(['cc', '-Wall', '-Wextra', '-Werror', '-I' + str(tmp),
                            str(root / 'tests/test_labwc_native.c'), str(tmp / 'foreign-toplevel.c'),
                            *shlex.split(flags.stdout), '-o', str(executable)], check=True)
            result = subprocess.run([str(executable)], capture_output=True, text=True, check=True)
            messages = [json.loads(line) for line in result.stdout.splitlines()]
            self.assertEqual(messages[-2]['error'], 'NUL in JSON request')
            self.assertEqual(messages[-1]['seq'], 77)
            self.assertEqual(len(messages[-1]['result']), 1)


if __name__ == '__main__':
    unittest.main()
