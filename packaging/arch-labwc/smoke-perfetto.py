#!/usr/bin/env python3
"""Real private headless labwc → traced → Perfetto → Trace Processor proof.

Only verified local tool paths; no service manager, display, input or network.
Artifacts retained. Native SDK-linked build is for authorized private/local use.
"""
import argparse
import csv
import io
import os
from pathlib import Path
import queue
import runpy
import signal
import subprocess
import threading
import time

HERE = Path(__file__).resolve().parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--labwc', required=True, type=Path)
    parser.add_argument('--tools', required=True, type=Path)
    parser.add_argument('--artifacts', required=True, type=Path)
    parser.add_argument('--adapter-test', type=Path, help='production-linked lifecycle test binary for native SDK epoch probe')
    args = parser.parse_args()
    out = args.artifacts.resolve()
    out.mkdir(mode=0o700)  # Deliberately refuse reuse/overwrite.
    os.umask(0o077)
    runtime = out / 'runtime'; runtime.mkdir(mode=0o700)
    private = runtime / 'wfde-perfetto'; private.mkdir(mode=0o700)
    config = out / 'config'; config.mkdir()
    home = out / 'home'; home.mkdir()
    (config / 'rc.xml').write_text('<labwc_config><core><windowAnimations>yes</windowAnimations></core>'
                                  '<theme><name>__private_trace_fixture__</name></theme></labwc_config>')
    for name in ('autostart', 'shutdown', 'environment'):
        (config / name).write_text('')
    protocol_dir = Path(subprocess.check_output(['pkgconf', '--variable=pkgdatadir', 'wayland-protocols'], text=True).strip())
    protocols = [('xdg-shell', protocol_dir / 'stable/xdg-shell/xdg-shell.xml'),
                 ('presentation', protocol_dir / 'stable/presentation-time/presentation-time.xml')]
    for name, protocol in protocols:
        for mode, filename in [('client-header', f'{name}-client-protocol.h'), ('private-code', f'{name}-protocol.c')]:
            subprocess.run(['wayland-scanner', mode, str(protocol), str(out / filename)], check=True)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                    '-I' + str(out), str(HERE / 'smoke-perfetto-client.c'),
                    str(out / 'xdg-shell-protocol.c'), str(out / 'presentation-protocol.c'),
                    '-lwayland-client', '-o', str(out / 'client')], check=True)
    env = dict(PATH='/usr/bin:/bin', HOME=str(home), XDG_RUNTIME_DIR=str(runtime),
               XDG_CONFIG_HOME=str(config), XDG_CONFIG_DIRS=str(config),
               XDG_DATA_HOME=str(home / 'data'), XDG_CACHE_HOME=str(home / 'cache'),
               GSETTINGS_BACKEND='memory', WLR_BACKENDS='headless', WLR_HEADLESS_OUTPUTS='2',
               WLR_RENDERER='pixman', WLR_XWAYLAND='/bin/false', LIBSEAT_BACKEND='noop',
               WAYLAND_DISPLAY='wayland-0', PERFETTO_CONSUMER_SOCK_NAME=str(private / 'consumer'))
    # No producer override: exercise production default and late daemon startup.
    processes = []
    logs = []
    threads = []

    def start(command, name, stdin=None, output_queue=None):
        log = (out / (name + '.log')).open('w'); logs.append(log)
        if output_queue is None:
            process = subprocess.Popen([str(x) for x in command], env=env, stdin=stdin,
                                       stdout=log, stderr=subprocess.STDOUT)
        else:
            process = subprocess.Popen([str(x) for x in command], env=env, stdin=stdin,
                                       stdout=subprocess.PIPE, stderr=log, text=True, bufsize=1)
            def drain():
                for line in process.stdout:
                    log.write(line); log.flush(); output_queue.put(line.strip())
            thread = threading.Thread(target=drain, daemon=True); thread.start(); threads.append(thread)
        processes.append(process)
        return process

    def wait_until(predicate, message, seconds=15):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if predicate():
                return
            time.sleep(0.05)
        raise AssertionError(message)

    def client(number):
        ready = queue.Queue()
        process = start([out / 'client', f'org.wfde.trace.client{number}'], f'client{number}',
                        stdin=subprocess.PIPE, output_queue=ready)
        assert ready.get(timeout=10) == 'READY'
        process.stdin.write('c'); process.stdin.flush()
        return process

    def sql(trace, query, filename):
        command = [args.tools / 'trace_processor_shell', 'query', '--quiet', '--format', 'csv', trace, query]
        result = subprocess.run([str(x) for x in command], env=env, text=True, capture_output=True, check=True)
        (out / filename).write_text(result.stdout)
        return list(csv.DictReader(io.StringIO(result.stdout)))

    def validate(trace, number):
        tracks = sql(trace, 'SELECT id,parent_id,name FROM track ORDER BY id', f'tracks{number}.csv')
        by_id = {t['id']: t for t in tracks}
        clients = [t for t in tracks if t['name'].startswith('client #')]
        surfaces = [t for t in tracks if t['name'].startswith('surface #')]
        assert len(clients) >= 2 and len(surfaces) >= 4, tracks
        assert all(by_id[t['parent_id']]['name'].startswith('client #') for t in surfaces), tracks
        assert sum(t['name'].startswith('labwc #') for t in tracks) == 1
        assert sum(t['name'].startswith('compositor #') for t in tracks) == 1
        assert any(t['name'].startswith('output #') for t in tracks)
        assert all(t['name'].startswith(('compositor #', 'labwc #', 'client #', 'surface #', 'output #')) for t in tracks), tracks
        assert len(tracks) <= (10 if number == 1 else 16), 'operation-per-row explosion'
        os_tracks = sql(trace, 'SELECT (SELECT count(*) FROM thread_track) AS threads, (SELECT count(*) FROM process_track) AS processes', f'os-tracks{number}.csv')[0]
        assert int(os_tracks['threads']) == 0 and int(os_tracks['processes']) == 0, os_tracks
        rows = sql(trace, '''SELECT s.name,count(*) AS n FROM slice s GROUP BY s.name''', f'events{number}.csv')
        names = {r['name'] for r in rows}
        for name in ('commit_received', 'commit_deferred', 'commit_applied', 'callback_done_dispatch',
                     'producer_readiness_not_applicable_shm', 'render_sample_attempt', 'output_build_cpu',
                     'render_submit_cpu', 'output_commit_result', 'output_present_observed', 'dispatch_output_frame_cpu',
                     'presentation_feedback_presented_dispatch'):
            assert name in names, (name, names)
        if number == 2:
            for name in ('presentation_feedback_discarded_dispatch', 'callback_cancel', 'view_create', 'view_destroy',
                         'xdg_configure_sent', 'xdg_ack_configure_request', 'xdg_ack_configure_received_valid',
                         'animation_tick_state', 'snapshot_capture_cpu', 'snapshot_source_sample_attempt'):
                assert name in names, (name, names)
            history = sql(trace, "SELECT count(*) AS n FROM slice WHERE name='animation_tick_state' AND extract_arg(arg_set_id,'debug.source_entity_id')>0 AND extract_arg(arg_set_id,'debug.source_surface_id')>0", 'animation-history.csv')[0]
            assert int(history['n']) > 0, history
        metadata = sql(trace, '''SELECT count(DISTINCT extract_arg(arg_set_id,'debug.client_id')) AS clients,
          count(DISTINCT extract_arg(arg_set_id,'debug.pid')) AS pids,
          count(DISTINCT extract_arg(arg_set_id,'debug.app_id')) AS apps,
          count(DISTINCT extract_arg(arg_set_id,'debug.role')) AS roles,
          max(extract_arg(arg_set_id,'debug.view_reported_pid')) AS view_pid,
          max(extract_arg(arg_set_id,'debug.observer_loss')) AS losses FROM slice''', f'metadata{number}.csv')[0]
        assert int(metadata['clients']) >= 3 and int(metadata['pids']) >= 3 and int(metadata['apps']) >= 3, metadata
        assert int(metadata['losses']) == 0 and int(metadata['roles']) >= 3 and int(metadata['view_pid']) > 0, metadata
        callback_metadata = sql(trace, "SELECT count(*) AS bad FROM slice s WHERE s.name IN ('callback_request','callback_done_dispatch','callback_cancel') AND EXISTS (SELECT 1 FROM slice m WHERE m.track_id=s.track_id AND extract_arg(m.arg_set_id,'debug.app_id')!='') AND (coalesce(extract_arg(s.arg_set_id,'debug.app_id'),'')='' OR coalesce(extract_arg(s.arg_set_id,'debug.role'),'')='' OR coalesce(extract_arg(s.arg_set_id,'debug.view_reported_pid'),0)=0)", f'callback-metadata{number}.csv')[0]
        assert int(callback_metadata['bad']) == 0, callback_metadata
        sample_ids = sql(trace, "SELECT count(*) AS bad FROM slice WHERE name IN ('render_sample_attempt','snapshot_source_sample_attempt','rounded_source_sample_attempt') AND (coalesce(extract_arg(arg_set_id,'debug.buffer_id'),0)=0 OR coalesce(extract_arg(arg_set_id,'debug.operation_id'),0)=0 OR (extract_arg(arg_set_id,'debug.value')=0 AND coalesce(extract_arg(arg_set_id,'debug.render_pass_id'),0)=0))", f'sample-ids{number}.csv')[0]
        assert int(sample_ids['bad']) == 0, sample_ids
        clocks = sql(trace, "SELECT count(*) AS n FROM slice WHERE name='output_present_observed' AND extract_arg(arg_set_id,'debug.source_clock_id')=1 AND extract_arg(arg_set_id,'debug.source_timestamp_ns')>0", f'presentation-clocks{number}.csv')[0]
        assert int(clocks['n']) > 0, clocks
        flows = sql(trace, '''SELECT a.name AS source,b.name AS destination,count(*) AS n
          FROM flow f JOIN slice a ON a.id=f.slice_out JOIN slice b ON b.id=f.slice_in GROUP BY a.name,b.name''', f'flows{number}.csv')
        assert flows and all(f['source'] == 'render_sample_source_observation' and
                             f['destination'] in ('render_sample_attempt', 'snapshot_source_sample_attempt', 'rounded_source_sample_attempt') for f in flows), flows
        sql(trace, 'SELECT name,severity,value FROM stats WHERE value != 0', f'stats-all{number}.csv')
        losses = sql(trace, "SELECT name,severity,value FROM stats WHERE value != 0 AND (severity IN ('error','data_loss') OR name GLOB 'traced_buf_*overwrit*' OR name GLOB 'traced_buf_*discard*')", f'losses{number}.csv')
        assert not losses, losses
        # Global service counters include rejected late chunks from prior sessions.
        # Preserve/report them: zero session-buffer loss does not prove losslessness.
        service = sql(trace, "SELECT name,value FROM stats WHERE name IN ('traced_chunks_discarded','traced_patches_discarded','traced_invalid_packets')", f'service-stats{number}.csv')
        if any(int(row['value']) for row in service):
            print(f'NOTE capture{number}: cumulative service rejections {service}; session/cause unattributed')
        return {t['name'] for t in clients + surfaces}

    try:
        compositor = start([args.labwc.resolve(), '-C', config], 'labwc')
        wait_until(lambda: (runtime / 'wayland-0').exists() or compositor.poll() is not None, 'compositor socket missing')
        assert compositor.poll() is None
        clients = [client(1), client(2)]  # Existing clients before daemon/capture.
        daemon_env = env.copy()
        daemon_env['PERFETTO_PRODUCER_SOCK_NAME'] = str(private / 'producer')
        log = (out / 'traced.log').open('w'); logs.append(log)
        daemon = subprocess.Popen([str(args.tools / 'traced')], env=daemon_env, stdout=log, stderr=subprocess.STDOUT)
        processes.append(daemon)
        helper = runpy.run_path(str(HERE.parent.parent / 'bin/wfde-perfetto'))
        query_raw = b''
        def registered():
            nonlocal query_raw
            result = subprocess.run([str(args.tools / 'perfetto'), '--query-raw'], env=env, capture_output=True, timeout=2)
            if result.returncode == 0 and helper['registered'](result.stdout):
                query_raw = result.stdout
                return True
            return False
        wait_until(registered, 'late-start daemon has no native labwc category', 20)
        (out / 'query-raw.pb').write_bytes(query_raw)
        capture_config = out / 'capture.pbtxt'
        capture_config.write_text('''buffers { size_kb: 16384 fill_policy: RING_BUFFER }
 duration_ms: 1800
 data_sources { config { name: "track_event" track_event_config {
 disabled_categories: "*" enabled_categories: "labwc" } } }
 incremental_state_config { clear_period_ms: 250 }
''')
        recorded = []
        for number in (1, 2):
            trace = out / f'capture{number}.pftrace'
            recorder = start([args.tools / 'perfetto', '--txt', '-c', capture_config,
                              '--no-clobber', '-o', trace], f'perfetto{number}')
            if number == 2:
                time.sleep(0.6)
                for process in clients:
                    process.stdin.write('q'); process.stdin.flush()
                    assert process.wait(timeout=5) == 0
                clients = [client(3), client(4)]
            assert recorder.wait(timeout=10) == 0
            recorded.append(validate(trace, number))
        assert recorded[0] & recorded[1], 'persistent entity identities changed across captures'
        assert compositor.poll() is None
        if args.adapter_test:
            # Separate SDK transport proof, not a fabricated compositor/GPU readiness event.
            for process in clients:
                process.stdin.write('q'); process.stdin.flush(); assert process.wait(timeout=5) == 0
            compositor.send_signal(signal.SIGTERM)
            result = compositor.wait(timeout=5); assert result == 0, f'compositor shutdown exit={result}'
            replies = queue.Queue()
            probe = start([args.adapter_test.resolve(), '--capture-probe'], 'sdk-probe',
                          stdin=subprocess.PIPE, output_queue=replies)
            assert replies.get(timeout=5) == 'READY'
            def reply(command):
                probe.stdin.write(command); probe.stdin.flush()
                return replies.get(timeout=5)
            def active_after(previous):
                active, epoch = map(int, reply('g').split())
                return active and epoch > previous
            probe_config = out / 'sdk-probe.pbtxt'
            probe_config.write_text(capture_config.read_text().replace('duration_ms: 1800', 'duration_ms: 10000'))
            origins = []
            for number in (1, 2):
                trace = out / f'sdk-probe{number}.pftrace'
                recorder = start([args.tools / 'perfetto', '--txt', '-c', probe_config,
                                  '--no-clobber', '-o', trace], f'sdk-probe-perfetto{number}')
                wait_until(lambda: active_after(origins[-1] if origins else 0), 'SDK probe instance not enabled')
                if number == 2:
                    assert int(reply('l')) == origins[0]  # Late completion retains OLD SDK epoch.
                origins.append(int(reply('b' if number == 1 else 'n')))
                recorder.send_signal(signal.SIGINT); assert recorder.wait(timeout=10) == 0
                wait_until(lambda: reply('g').split()[0] == '0', 'SDK probe instance not disabled')
                events = sql(trace, "SELECT name,extract_arg(arg_set_id,'debug.capture_generation') AS epoch,extract_arg(arg_set_id,'debug.capture_instance_id') AS instance FROM slice WHERE name GLOB 'probe_*'", f'sdk-probe-events{number}.csv')
                expected = 'probe_initial' if number == 1 else 'probe_current_completion'
                assert len(events) == 1 and events[0]['name'] == expected and int(events[0]['epoch']) == origins[-1], events
                if number == 1:
                    first_instance = events[0]['instance']
                else:
                    assert events[0]['instance'] == first_instance, 'SDK index reuse was not exercised'
            # Two real overlapping SDK instances: union snapshot, A-only old origin,
            # then B stops and A must continue accepting new bound observations.
            overlap_a = out / 'sdk-overlap-a.pftrace'
            recorder_a = start([args.tools / 'perfetto', '--txt', '-c', probe_config,
                                '--no-clobber', '-o', overlap_a], 'sdk-overlap-a')
            wait_until(lambda: active_after(origins[-1]), 'overlap A missing')
            epoch_a = int(reply('b'))
            overlap_b = out / 'sdk-overlap-b.pftrace'
            recorder_b = start([args.tools / 'perfetto', '--txt', '-c', probe_config,
                                '--no-clobber', '-o', overlap_b], 'sdk-overlap-b')
            wait_until(lambda: active_after(epoch_a), 'overlap B missing')
            epoch_b = int(reply('n')); assert epoch_b > epoch_a
            assert int(reply('l')) == epoch_a
            recorder_b.send_signal(signal.SIGINT); assert recorder_b.wait(timeout=10) == 0
            wait_until(lambda: reply('g') == f'1 {epoch_a}', 'surviving SDK instance lost')
            assert int(reply('n')) == epoch_a
            recorder_a.send_signal(signal.SIGINT); assert recorder_a.wait(timeout=10) == 0
            rows_a = sql(overlap_a, "SELECT name,count(*) AS n FROM slice WHERE name GLOB 'probe_*' GROUP BY name", 'sdk-overlap-a.csv')
            rows_b = sql(overlap_b, "SELECT name,count(*) AS n FROM slice WHERE name GLOB 'probe_*' GROUP BY name", 'sdk-overlap-b.csv')
            assert {r['name']: int(r['n']) for r in rows_a} == {'probe_initial': 1, 'probe_current_completion': 2, 'probe_late_completion': 1}, rows_a
            assert {r['name']: int(r['n']) for r in rows_b} == {'probe_current_completion': 1}, rows_b
            probe.stdin.write('q'); probe.stdin.flush(); assert probe.wait(timeout=5) == 0
            print('PASS: native SDK origin/index reuse, ancestor republish, overlapping captures and survivor')
        print(f'PASS: native repeated capture, late daemon, hierarchy, metadata, sample flows, churn, no reported per-buffer loss: {out}')
    finally:
        for process in reversed(processes):
            if process.poll() is None:
                process.send_signal(signal.SIGTERM)
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill(); process.wait()
        for thread in threads:
            thread.join(timeout=2)
        for log in logs:
            log.close()


if __name__ == '__main__':
    main()
