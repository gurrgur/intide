#!/usr/bin/env python3
"""Keep non-systemd services owned by the compositor's session launcher."""
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys
import tempfile
import time

SOCKET_ENV = "LABWC_WFDE_SESSION_SOCKET"


def register():
    # A stale/missing session socket fails closed: never leave an orphan loop.
    with socket.socket(socket.AF_UNIX) as connection:
        connection.connect(os.environ[SOCKET_ENV])
        connection.sendall(json.dumps(dict(os.environ)).encode() + b"\n")
        if connection.recv(1) != b"1":
            raise RuntimeError("compositor session has ended")


def stop_fallback(process):
    # Do not poll/wait this group leader before both signals: even a zombie
    # reserves its PID, so its process-group ID cannot be reused underneath us.
    os.killpg(process.pid, signal.SIGTERM)
    time.sleep(0.2)
    os.killpg(process.pid, signal.SIGKILL)
    process.wait()


def supervise(command):
    # Retain exited child identities even if a caller ignored SIGCHLD.
    signal.signal(signal.SIGCHLD, signal.SIG_DFL)
    fallback = None
    starter = str(Path(__file__).with_name("wfde-session-start"))
    with tempfile.TemporaryDirectory(prefix="wfde-session-") as directory:
        with socket.socket(socket.AF_UNIX) as server:
            address = directory + "/lifetime"
            server.bind(address)
            server.listen()
            server.settimeout(0.1)
            env = dict(os.environ, **{SOCKET_ENV: address})
            compositor = subprocess.Popen(command, env=env)
            previous = {}
            for signum in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
                previous[signum] = signal.signal(signum, lambda number, frame: compositor.send_signal(number))
            try:
                while compositor.poll() is None:
                    try:
                        connection, _ = server.accept()
                    except socket.timeout:
                        continue
                    with connection:
                        connection.settimeout(1)
                        try:
                            with connection.makefile("rb") as stream:
                                request = stream.readline(1024 * 1024)
                            environment = json.loads(request)
                            if not isinstance(environment, dict) or not all(
                                    isinstance(key, str) and isinstance(value, str)
                                    for key, value in environment.items()):
                                continue
                            if compositor.poll() is None and fallback is None:
                                fallback = subprocess.Popen(["sh", starter, "--fallback"],
                                                            env=environment, start_new_session=True)
                                connection.sendall(b"1")
                        except (OSError, ValueError):
                            # An incomplete autostart request must not stop labwc.
                            continue
                returncode = compositor.wait()
            finally:
                server.close()
                if compositor.poll() is None:
                    compositor.terminate()
                    compositor.wait()
                if fallback is not None:
                    stop_fallback(fallback)
                for signum, handler in previous.items():
                    signal.signal(signum, handler)
    return returncode if returncode >= 0 else 128 - returncode


if __name__ == "__main__":
    if sys.argv[1:] == ["register"]:
        register()
    else:
        sys.exit(supervise(sys.argv[1:]))
