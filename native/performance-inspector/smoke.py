#!/usr/bin/env python3
"""Isolated compositor + MOCK telemetry; never measures compositor performance.
Usage: python smoke.py HELPER CLEAN15_LABWC THEME_DIRECTORY OUTPUT_DIRECTORY
Requires grim, wlr-randr; launches no host input tools or installed services.
"""
import ctypes as C
import os
from pathlib import Path
import shutil
import socket
import subprocess as S
import sys
import threading
import time

class Packet(C.Structure):
    _fields_ = [(n, C.c_uint32) for n in ('magic','version','type','flags')] + [
        (n, C.c_uint64) for n in ('session','sequence','dropped','timestamp_ns',
        'client_id','surface_id','parent_id','view_id','sample_id',
        'callback_ns','commit_ns','ready_ns')] + [
        (n,C.c_uint32) for n in ('commit_seq','callback_count','ready_kind')] + [
        ('pid',C.c_int32),('app_id',C.c_char*128),('title',C.c_char*128)]
assert C.sizeof(Packet)==384

def main():
    helper,labwc,theme,out=map(Path,sys.argv[1:])
    out.mkdir(parents=True,exist_ok=False)
    runtime=out/'runtime';runtime.mkdir(mode=0o700)
    config=out/'config';config.mkdir()
    data=out/'data';(data/'themes').mkdir(parents=True)
    shutil.copytree(theme,data/'themes'/'WFDE')
    (config/'rc.xml').write_text('<labwc_config><theme><name>WFDE</name></theme><placement><policy>center</policy></placement><windowRules><windowRule identifier="labwc-performance-inspector" serverDecoration="yes"/></windowRules></labwc_config>')
    for name in ('autostart','shutdown','environment'):(config/name).touch()
    env=dict(os.environ)
    for key in ('DISPLAY','WAYLAND_DISPLAY','DBUS_SESSION_BUS_ADDRESS'):env.pop(key,None)
    env.update(XDG_RUNTIME_DIR=str(runtime),XDG_CONFIG_HOME=str(config),XDG_DATA_HOME=str(data),GSETTINGS_BACKEND='memory',WLR_BACKENDS='headless',WLR_HEADLESS_OUTPUTS='1',WLR_RENDERER='pixman',LIBGL_ALWAYS_SOFTWARE='1',LIBSEAT_BACKEND='noop')
    compositor=None;gui=None;stop=threading.Event();errors=[]
    a,b=socket.socketpair(socket.AF_UNIX,socket.SOCK_SEQPACKET)
    try:
        with (out/'compositor.log').open('w') as log:
            compositor=S.Popen([str(labwc),'-d','-C',str(config)],env=env,stdout=log,stderr=S.STDOUT)
        deadline=time.monotonic()+8
        while time.monotonic()<deadline:
            text=(out/'compositor.log').read_text()
            lines=[line.split('WAYLAND_DISPLAY=',1)[1].strip() for line in text.splitlines() if 'WAYLAND_DISPLAY=' in line]
            if lines:env['WAYLAND_DISPLAY']=lines[-1];break
            if compositor.poll() is not None:raise RuntimeError('compositor failed')
            time.sleep(.05)
        else:raise RuntimeError('no isolated Wayland display')
        S.run(['wlr-randr','--output','HEADLESS-1','--custom-mode','1440x1080@60Hz'],env=env,check=True,stdout=(out/'output.log').open('w'))
        gui_env=dict(env,WFDE_INSPECTOR_FD=str(b.fileno()),WAYLAND_DEBUG='client')
        with (out/'gui.log').open('w') as log:
            gui=S.Popen([str(helper),'--smoke-seconds','20'],env=gui_env,pass_fds=(b.fileno(),),stdout=log,stderr=S.STDOUT)
        b.close();a.settimeout(3)
        hello=a.recv(1024)
        assert len(hello)==C.sizeof(Packet) and Packet.from_buffer_copy(hello).type==128
        seq=0
        def send(kind,surface=0,sample=0,value=1,origin=None):
            nonlocal seq
            seq+=1;p=Packet.from_buffer_copy(bytes(origin)) if origin else Packet();p.magic=0x57465049;p.version=1;p.type=kind;p.sequence=seq;p.session=77
            p.timestamp_ns=time.monotonic_ns();p.client_id=surface//10;p.surface_id=surface;p.sample_id=sample;p.flags=1
            p.view_id=surface if surface!=20 else 0;p.pid=1234;p.app_id=b'MOCK telemetry';p.title=b'Mock, "not actual performance"'
            if kind in (5,6):
                if origin is None:p.commit_ns=p.timestamp_ns-3000000;p.callback_ns=p.commit_ns-int(value*1000000)
                if kind==6:p.ready_ns=p.commit_ns+2000000;p.ready_kind=2 if surface==10 else 1
            a.send(bytes(p));return p
        send(1)
        for surface in (10,11,20):send(2,surface)
        def feed():
            try:
                for i in range(1200):
                    if stop.wait(.025):return
                    for surface in (10,11,20):
                        commit=send(5,surface,i+1,(1,1,2,3)[i%4]);send(6,surface,i+1,(1,1,2,3)[i%4],commit)
            except (BrokenPipeError,ConnectionResetError):pass
            except Exception as e:errors.append(str(e))
        thread=threading.Thread(target=feed);thread.start()
        time.sleep(2)
        S.run(['grim',str(out/'inspector.png')],env=env,check=True)
        # Optional pointer helper is isolated to this compositor, never host input.
        pointer=os.environ.get('INSPECTOR_SMOKE_POINTER')
        if pointer:
            with S.Popen([pointer],env=env,stdin=S.PIPE,stdout=S.PIPE,text=True) as ptr:
                def command(s):
                    ptr.stdin.write(s+'\n');ptr.stdin.flush();assert ptr.stdout.readline().strip()=='ok'
                def click(x,y):
                    command(f'move {x} {y}');time.sleep(.15);command('down');time.sleep(.3);command('up');time.sleep(.3)
                # Coordinates scaled by helper's 1280x720 absolute domain.
                def key(code):
                    command(f'key {code} 1');command(f'key {code} 0');time.sleep(.08)
                def number(x,y,codes):
                    click(x,y);command('mod 4');key(30);command('mod 0')
                    for code in codes:key(code)
                    key(28)
                number(185,129,[3,5,2]) # keyboard-edit N to 241
                number(470,129,[7,5]) # keyboard-edit M to 64 samples
                number(370,556,[2]) # duration 1 second
                number(185,556,[11,52,6]) # delay 0.5 seconds
                click(585,145) # Metric dropdown
                S.run(['grim',str(out/'dropdown.png')],env=env,check=True)
                click(370,170) # callback -> ready choice
                S.run(['grim',str(out/'controls.png')],env=env,check=True)
                click(240,571) # Arm all clients
                S.run(['grim',str(out/'armed.png')],env=env,check=True)
                time.sleep(2.2)
                S.run(['grim',str(out/'recorded.png')],env=env,check=True)
                ptr.stdin.close()
        assert gui.wait(timeout=24)==0
        stop.set();thread.join(timeout=2)
        assert not errors,errors
        log=(out/'gui.log').read_text()
        assert 'driver=wayland' in log and 'app_id=labwc-performance-inspector' in log
        assert 'set_app_id("labwc-performance-inspector")' in log
        if pointer:
            assert 'smoke_controls n=241 m=64 metric=1 delay=0.500 duration=1.000' in log,'control edits were not observed; inspect controls screenshots'
            import csv
            capture=[line.split('=',1)[1] for line in log.splitlines() if line.startswith('mock_smoke_capture_path=')][0]
            shutil.copy2(capture,out/'mock-capture.csv')
            rows=list(csv.DictReader((out/'mock-capture.csv').open()))
            assert {r['client_id'] for r in rows if r['kind']=='event'}=={'1','2'}
            assert {r['surface_id'] for r in rows if r['kind']=='event'}=={'10','11','20'}
            assert any(r['client_response_ms'] and r['callback_to_ready_ms'] for r in rows)
            assert any(r['kind']=='capture_end' for r in rows)
            Path(capture).unlink() # own unique mock capture only
        assert 'set_mode(2)' in log,'server-side decoration not negotiated'
        assert log.count('.get_toplevel(')==1,'expected one native toplevel'
        (out/'RESULT.txt').write_text('PASS: clean15 isolated Wayland + default SDLRenderer3; one toplevel, SSD negotiated. MOCK samples only; inspect screenshots for filled plots and controls.\n')
        print(out)
    finally:
        stop.set();a.close();b.close()
        if gui and gui.poll() is None:gui.terminate();gui.wait(timeout=5)
        if compositor and compositor.poll() is None:compositor.terminate();compositor.wait(timeout=5)

if __name__=='__main__':main()
