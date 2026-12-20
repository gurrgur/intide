"""Labwc displays for Settings: enumeration and the preview transaction.

The transaction itself (kanshi pause lease, native watchdog, profile
persistence and rollback) runs in ``intide-helper display-worker``, started
detached from Settings; the session runs ``intide-helper run-kanshi``.
"""
import json
import os
from pathlib import Path
import select
import shutil
import socket
import subprocess
import time

from intide.common.ipc import IPCError


def helper_path():
    # Installed libexec is not normally in PATH; source tests supply an exact path.
    override = os.environ.get("INTIDE_DISPLAY_HELPER")
    if override:
        return override
    try:
        from intide.common._native_paths import DISPLAY_HELPER
        return DISPLAY_HELPER
    except ImportError:
        found = shutil.which("intide-display-helper")
        if found:
            return found
    for root in ("/usr/libexec/intide", "/usr/local/libexec/intide", "/usr/lib/intide"):
        path = Path(root) / "intide-display-helper"
        if path.is_file():
            return str(path)
    raise IPCError("Native display helper is missing. Install the updated Intide build.")


def receive(stream, timeout=12):
    """Unbuffered pipe/socket protocol: bounded wait, strict JSON, bounded size."""
    end = time.monotonic() + timeout
    data = bytearray()
    fd = stream if isinstance(stream, int) else stream.fileno()
    while len(data) < 262144:
        remaining = end - time.monotonic()
        if remaining <= 0 or not select.select([fd], [], [], max(0, remaining))[0]:
            raise IPCError("Display watchdog timed out; previous settings will be restored")
        part = os.read(fd, 1)
        if not part:
            raise IPCError("Display watchdog disconnected; inspect displays before retrying")
        if part == b"\n":
            try:
                return json.loads(data, parse_constant=lambda value: (_ for _ in ()).throw(ValueError(value)))
            except (ValueError, UnicodeError) as error:
                raise IPCError("Invalid display watchdog reply") from error
        data.extend(part)
    raise IPCError("Display watchdog reply too large")


def send(stream, value):
    data = (json.dumps(value, allow_nan=False, separators=(",", ":")) + "\n").encode()
    if isinstance(stream, socket.socket):
        stream.sendall(data)
    else:
        stream.write(data)
        stream.flush()


def checked(reply):
    if not isinstance(reply, dict) or reply.get("result") != "ok":
        raise IPCError(reply.get("error", "Invalid display-control reply") if isinstance(reply, dict) else "Invalid display-control reply")
    return reply


def query():
    try:
        result = subprocess.run([helper_path(), "--query"], capture_output=True, timeout=7, check=True)
        value = json.loads(result.stdout)
        if not isinstance(value, list):
            raise ValueError("Expected output list")
        return value
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        raise IPCError(f"Could not enumerate displays: {error}") from error


def worker_command():
    override = os.environ.get("INTIDE_HELPER")
    if override:
        return [override, "display-worker"]
    from intide.common.labwc_config import helper_path as intide_helper
    return [intide_helper(), "display-worker"]


class LabwcPreview:
    """UI-side adapter to independently running worker/native watchdog."""
    def __init__(self, outputs, expected):
        self.outputs = outputs
        self.expected = expected
        self.process = subprocess.Popen(worker_command(),
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        bufsize=0, start_new_session=True)

    def call(self, action):
        from intide.settings.pages.display import output_request, Output
        command = {"action": action}
        if action == "apply":
            command.update(outputs=[output_request(o) for o in self.outputs], expected=self.expected)
        send(self.process.stdin, command)
        result = checked(receive(self.process.stdout, 22))
        if action == "apply":
            actual = {o["name"]: Output(o) for o in result["outputs"]}
            for output in self.outputs:
                output.restore(actual[output.name].snapshot())

    def persist(self):
        self.call("persist")

    def revert(self):
        self.call("revert")

    def close(self):
        if self.process.stdin:
            self.process.stdin.close()
        # Do not block GTK or kill the independent rollback owner.
