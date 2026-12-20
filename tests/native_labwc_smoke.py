"""Run ONLY inside an isolated headless labwc, with helper path in environment.

Example:
  XDG_RUNTIME_DIR=$(mktemp -d) WLR_BACKENDS=headless WLR_RENDERER=pixman \
    labwc -C /tmp/empty-config -S 'python /path/tests/native_labwc_smoke.py'

Never connects to or changes an existing desktop session.
"""
import os
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from gi.repository import GLib
from intide.common.ipc import Labwc, IPCError


def main():
    assert os.environ.get('WLR_BACKENDS') == 'headless', 'isolated headless compositor required'
    backend = Labwc(timeout=3)
    views = {}
    events = []
    loop = GLib.MainLoop()
    waiting = [None]
    disconnected = []
    clients = []

    def event(obj, name, msg):
        events.append(name)
        v = msg.get('view')
        if v:
            if name == 'view-unmapped':
                views.pop(v['id'], None)
            else:
                views[v['id']] = v
        if waiting[0] and waiting[0]():
            loop.quit()

    def wait(predicate):
        if predicate():
            return
        waiting[0] = predicate
        timed_out = []
        def timeout():
            timed_out.append(True)
            loop.quit()
            return False
        timer = GLib.timeout_add_seconds(5, timeout)
        loop.run()
        waiting[0] = None
        if not timed_out:
            GLib.source_remove(timer)
        assert not timed_out and predicate(), (events, views)

    def on_disconnect(obj):
        disconnected.append(True)
        if waiting[0] and waiting[0]():
            loop.quit()

    backend.connect('event', event)
    backend.connect('disconnected', on_disconnect)
    try:
        assert backend.call('window-rules/list-views') == []
        backend.watch()
        for i in range(2):
            clients.append(subprocess.Popen(['foot', '--app-id=intide-smoke',
                                             '--title=Intide-smoke-' + str(i),
                                             *(['--fullscreen'] if i == 1 else []),
                                             'sh', '-c', 'read line']))
            wait(lambda: len(views) == i + 1)
        ids = list(views)
        first, second = ids
        wait(lambda: views[second]['fullscreen'])
        other = Labwc(timeout=3)
        try:
            initial = other.call('window-rules/list-views')
            assert len(initial) == 2 and all(v['title'].startswith('Intide-smoke-') for v in initial)
            assert all(v['id'] not in ids for v in initial), 'IDs must be scoped to helper lifetime'
            assert not other._pending, 'request-only startup events must not accumulate'
            initial_seen = set()
            def on_initial(obj, name, msg):
                if name == 'view-mapped':
                    initial_seen.add(msg['view']['id'])
                if waiting[0] and waiting[0]():
                    loop.quit()
            other.connect('event', on_initial)
            other.watch()
            wait(lambda: len(initial_seen) == 2)
            assert initial_seen == {v['id'] for v in initial}
            other.unwatch()
            try:
                other.call('intide/minimize', {'id': first})
            except IPCError as error:
                assert 'stale' in str(error)
            else:
                raise AssertionError('another helper lifetime ID accepted')
        finally:
            other.close()
        assert all(v['output-names'] and v['output-name'] in v['output-names'] for v in views.values())
        assert all(v['parent'] == -1 and 'geometry' not in v and 'workspace' not in v for v in views.values())
        backend.call('intide/minimize', {'id': first})
        wait(lambda: views[first]['minimized'])
        backend.call('intide/show-desktop')
        wait(lambda: all(v['minimized'] for v in views.values()))
        backend.call('intide/show-desktop')
        wait(lambda: not views[second]['minimized'])
        assert views[first]['minimized'], 'must not restore windows minimized before show-desktop'
        backend.call('intide/activate', {'id': first})
        wait(lambda: views[first]['activated'] and not views[first]['minimized'])
        backend.call('intide/toggle', {'id': first})
        wait(lambda: views[first]['minimized'])
        backend.call('window-rules/close-view', {'id': second})
        wait(lambda: second not in views)
        try:
            backend.call('intide/activate', {'id': second})
        except IPCError as error:
            assert 'stale' in str(error)
        else:
            raise AssertionError('closed ID accepted')
        snapshot = backend.call('window-rules/list-views')
        assert [v['id'] for v in snapshot] == [first]
        assert snapshot[0]['id'] == first, 'ID changed during window lifetime'
        assert backend.call('window-rules/list-outputs')[0]['name']
        # GTK gives the child a real xdg_toplevel parent, then closes the parent.
        fixture = '''
import sys, gi
gi.require_version('Gtk', '4.0')
from gi.repository import Gtk, GLib
Gtk.init()
parent = Gtk.Window(title='Intide-parent')
child = Gtk.Window(title='Intide-child')
parent.present()
def show_child():
    child.set_transient_for(parent)
    child.present()
    return False
GLib.timeout_add(200, show_child)
def clear_parent(fd, cond):
    sys.stdin.readline()
    parent.destroy()
    return False
GLib.io_add_watch(sys.stdin, GLib.IO_IN, clear_parent)
GLib.MainLoop().run()
'''
        clients.append(subprocess.Popen([sys.executable, '-c', fixture], stdin=subprocess.PIPE,
                                        env={**os.environ, 'GSK_RENDERER': 'cairo',
                                             'GDK_BACKEND': 'wayland'}))
        wait(lambda: any(v['title'] == 'Intide-child' and v['parent'] != -1 for v in views.values()))
        child = next(v for v in views.values() if v['title'] == 'Intide-child')
        parent_id = child['parent']
        assert views[parent_id]['title'] == 'Intide-parent'
        clients[-1].stdin.write(b'close-parent\n')
        clients[-1].stdin.flush()
        wait(lambda: views[child['id']]['parent'] == -1)
        backend._process.kill()
        wait(lambda: bool(disconnected))
        assert not backend.available and not backend.ready
        print('PASS native headless labwc: snapshot/events, membership, minimize, show-desktop, activate/toggle, close/stale IDs, disconnect', flush=True)
    finally:
        backend.close()
        for client in clients:
            if client.poll() is None:
                client.terminate()
            client.wait(timeout=3)
            if client.stdin:
                client.stdin.close()


if __name__ == '__main__':
    main()
