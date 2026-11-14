"""Labwc displays: native preview watchdog and WFDE-owned kanshi profiles.

No global kanshi configuration/process is touched. The session runs ``init`` then
``run-kanshi``. Only this controller may configure outputs alongside Settings.
The native child owns rollback even if Settings or this Python worker dies.
"""
import fcntl
import hashlib
import json
import math
import os
from pathlib import Path
import re
import select
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time

from wfde.common.ipc import IPCError

TRANSFORMS = ("normal", "90", "180", "270", "flipped", "flipped-90", "flipped-180", "flipped-270")


def config_path():
    return Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config")) / "wfde/labwc/outputs.kanshi"


def runtime_path():
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    wayland = os.environ.get("WAYLAND_DISPLAY")
    if not runtime or not wayland:
        raise IPCError("Display control requires a Wayland session")
    token = hashlib.sha256(wayland.encode()).hexdigest()[:16]
    return Path(runtime) / f"wfde-displays-{token}.sock"


def helper_path():
    # Installed libexec is not normally in PATH; source tests supply an exact path.
    override = os.environ.get("WFDE_DISPLAY_HELPER")
    if override:
        return override
    try:
        from wfde.common._native_paths import DISPLAY_HELPER
        return DISPLAY_HELPER
    except ImportError:
        found = shutil.which("wfde-display-helper")
        if found:
            return found
    for root in ("/usr/libexec/wfde", "/usr/local/libexec/wfde", "/usr/lib/wfde"):
        path = Path(root) / "wfde-display-helper"
        if path.is_file():
            return str(path)
    raise IPCError("Native display helper is missing. Install the updated WFDE build.")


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


def request(output):
    """Convert native enumeration to exact protocol request (Hz -> mHz)."""
    mode = next((m for m in output["modes"] if m.get("current")), None)
    if output["enabled"] and mode is None:
        raise IPCError("Enabled display has no advertised current mode")
    mode = mode or next(iter(output["modes"]), {"width": 0, "height": 0, "refresh": 0})
    return dict(name=output["name"], enabled=output["enabled"], width=mode["width"], height=mode["height"],
                refresh=round(mode["refresh"] * 1000), x=output["position"]["x"], y=output["position"]["y"],
                scale=output["scale"], transform=TRANSFORMS.index(output["transform"]), vrr=output["adaptive_sync"])


def profile(outputs):
    """Connector-only exact topology. No glob, shell, include or EDID interpolation."""
    names = [o["name"] for o in outputs]
    if not names or len(set(names)) != len(names) or not all(re.fullmatch(r"[A-Za-z0-9-]+", n) for n in names):
        raise IPCError("Unsafe or duplicate output identifiers; profile was not saved")
    key = hashlib.sha256("\0".join(sorted(names)).encode()).hexdigest()[:24]
    lines = [f"profile wfde-{key} {{"]
    for o in sorted(outputs, key=lambda o: o["name"]):
        r = request(o)
        line = f'    output "{r["name"]}" '
        if not r["enabled"]:
            lines.append(line + "disable")
            continue
        if not math.isfinite(r["scale"]) or not 0.25 <= r["scale"] <= 8 or r["width"] <= 0 or r["height"] <= 0 or r["refresh"] <= 0:
            raise IPCError("Invalid output values; profile was not saved")
        line += (f'enable mode {r["width"]}x{r["height"]}@{r["refresh"] / 1000:.3f}Hz '
                 f'position {r["x"]},{r["y"]} scale {r["scale"]:.8f} transform {TRANSFORMS[r["transform"]]}')
        if o.get("vrr_available"):
            line += " adaptive_sync " + ("on" if r["vrr"] else "off")
        lines.append(line)
    return key, "\n".join(lines + ["}", ""])


def atomic_write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, temporary = tempfile.mkstemp(prefix=".outputs-", dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as file:
            file.write(data)
            file.flush()
            os.fsync(file.fileno())
        os.replace(temporary, path)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)


def persist(outputs):
    """Replace only this topology; retain standalone/dock profiles and other text."""
    path = config_path()
    original = path.read_bytes()  # Refuse unreadable/missing config, never overwrite blindly.
    text = original.decode("utf-8")
    key, body = profile(outputs)
    start, end = f"# wfde-profile {key}\n", f"# wfde-end {key}\n"
    block = start + body + end
    if text.count(start) != text.count(end) or text.count(start) > 1:
        raise IPCError("Malformed WFDE display profile markers")
    if start in text:
        before, rest = text.split(start, 1)
        _, after = rest.split(end, 1)
        text = before + block + after
    else:
        text += ("\n" if text and not text.endswith("\n") else "") + block
    atomic_write(path, text.encode())
    return original


def journal_path():
    return config_path().with_suffix(".preview-backup")


def init(recover=False):
    path = config_path()
    path.parent.mkdir(parents=True, exist_ok=True)
    # Interrupted persistence is never promoted on next login.
    journal = journal_path()
    if recover and journal.exists():
        atomic_write(path, journal.read_bytes())
        journal.unlink()
    try:
        with path.open("x") as file:
            file.write("# WFDE confirmed output profiles. No profile means compositor defaults.\n")
    except FileExistsError:
        pass


def run_kanshi():
    """Session-owned supervisor. Stop+wait exact child; no global process signals.

    Lost pause lease stays paused: resuming before native crash rollback finishes
    would race hardware. A new successful preview or session restart recovers it.
    """
    address = runtime_path()
    server = socket.socket(socket.AF_UNIX)
    child = None
    clients = []
    owner = None
    stopping = False

    def stop_signal(*_):
        nonlocal stopping
        stopping = True

    def start():
        return subprocess.Popen(["kanshi", "-c", str(config_path())])

    def stop():
        nonlocal child
        if child is not None:
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait(timeout=3)
            child = None

    # Binding fails closed if another session/controller owns this endpoint.
    # Serialize startup/recovery against any surviving native preview worker.
    startup_lock = open(str(address) + ".lock", "a")
    fcntl.flock(startup_lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    try:
        server.bind(str(address))
    except OSError:
        probe = socket.socket(socket.AF_UNIX)
        try:
            probe.connect(str(address))
        except ConnectionRefusedError:
            address.unlink()
            server.bind(str(address))
        else:
            raise IPCError("WFDE display controller is already running")
        finally:
            probe.close()
    init(recover=True)
    os.chmod(address, 0o600)
    server.listen(4)
    signal.signal(signal.SIGTERM, stop_signal)
    signal.signal(signal.SIGINT, stop_signal)
    try:
        child = start()
        startup_lock.close()
        while not stopping:
            readable, _, _ = select.select([server, *clients], [], [], 0.2)
            for client in readable:
                if client is server:
                    connection, _ = server.accept()
                    clients.append(connection)
                    continue
                try:
                    command = receive(client, timeout=1)
                    action = command.get("action")
                    if action == "pause" and owner is None:
                        stop()
                        owner = client
                        send(client, {"result": "ok"})
                    elif action == "resume" and owner is client:
                        child = start()
                        owner = None
                        send(client, {"result": "ok"})
                    else:
                        send(client, {"result": "error", "error": "Another display preview owns persistence"})
                except (OSError, IPCError, ValueError, AttributeError):
                    if owner is client:
                        owner = None  # Leave child stopped until explicit safe recovery.
                    clients.remove(client)
                    client.close()
    finally:
        stop()
        for client in clients:
            client.close()
        server.close()
        address.unlink(missing_ok=True)


def worker():
    """Detached from Settings lifetime; pipe EOF triggers synchronous rollback."""
    controller = socket.socket(socket.AF_UNIX)
    native = None
    original = None
    committed = False
    profiles_safe = False
    safe = False
    lease = False
    lock = None
    try:
        lock = open(str(runtime_path()) + ".lock", "a")
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            raise IPCError("Another display preview is still active or rolling back") from error
        controller.settimeout(5)
        try:
            controller.connect(str(runtime_path()))
        except OSError as error:
            raise IPCError("WFDE display profile controller is unavailable; restart the WFDE session") from error
        send(controller, {"action": "pause"})
        checked(receive(controller, 7))
        lease = True
        # A killed previous worker may have saved an unconfirmed profile. Recover
        # while holding the inherited transaction lock and with kanshi stopped.
        init(recover=True)
        profiles_safe = True
        safe = True  # No output request has been submitted yet.
        native = subprocess.Popen([helper_path(), "--preview"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  bufsize=0, start_new_session=True, pass_fds=(lock.fileno(),))
        baseline = receive(native.stdout, 7)
        if not isinstance(baseline, list):
            checked(baseline)
            raise IPCError("Invalid native output snapshot")
        command = receive(sys.stdin.buffer, 5)
        if command.get("action") != "apply":
            raise IPCError("Expected display preview request")
        # Expected full snapshot comes from page, not silently refreshed here.
        safe = False
        send(native.stdin, command)
        result = checked(receive(native.stdout, 17))
        actual = result["outputs"]
        send(sys.stdout.buffer, result)
        end = time.monotonic() + 18
        while True:
            command = receive(sys.stdin.buffer, max(0, end - time.monotonic()))
            action = command.get("action")
            if action == "persist":
                send(native.stdin, {"action": "check"})
                checked(receive(native.stdout))
                if original is not None or journal_path().exists():
                    raise IPCError("Unfinished display persistence; restart the WFDE session")
                original = config_path().read_bytes()
                atomic_write(journal_path(), original)
                persist(actual)
                send(sys.stdout.buffer, {"result": "ok"})
            elif action in ("keep", "revert", "check"):
                if action == "keep" and original is None:
                    raise IPCError("Display profile has not been saved")
                send(native.stdin, {"action": action})
                result = checked(receive(native.stdout))
                if action in ("keep", "revert"):
                    safe = True
                    committed = action == "keep"
                    if committed:
                        journal_path().unlink(missing_ok=True)
                    if action == "revert" and original is not None:
                        atomic_write(config_path(), original)
                        journal_path().unlink(missing_ok=True)
                        original = None
                    # Resume before acknowledging; profile daemon only sees confirmed state.
                    send(controller, {"action": "resume"})
                    checked(receive(controller, 7))
                    lease = False
                    send(sys.stdout.buffer, result)
                    break
                send(sys.stdout.buffer, result)
            else:
                raise IPCError("Unknown display action")
    except (OSError, IPCError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as error:
        try:
            send(sys.stdout.buffer, {"result": "error", "error": str(error)})
        except (OSError, ValueError):
            pass
    finally:
        if native is not None:
            if not safe:
                try:
                    send(native.stdin, {"action": "revert"})
                    checked(receive(native.stdout, 20))
                    safe = True
                except (OSError, IPCError, ValueError):
                    pass
            native.stdin.close()  # Native EOF watchdog also covers worker SIGKILL.
            try:
                if native.wait(timeout=20) == 0:
                    safe = True
            except subprocess.TimeoutExpired:
                # Never kill a watchdog that may still be restoring outputs.
                pass
        if original is not None and not committed:
            try:
                atomic_write(config_path(), original)
                journal_path().unlink(missing_ok=True)
            except OSError:
                safe = False
        if lease and safe and profiles_safe:
            try:
                send(controller, {"action": "resume"})
                checked(receive(controller, 7))
            except (OSError, IPCError):
                pass
        controller.close()
        if lock:
            lock.close()


class LabwcPreview:
    """UI-side adapter to independently running worker/native watchdog."""
    def __init__(self, outputs, expected):
        self.outputs = outputs
        self.expected = expected
        self.process = subprocess.Popen([sys.executable, "-m", __name__, "worker"],
                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        bufsize=0, start_new_session=True)

    def call(self, action):
        from wfde.settings.pages.display import output_request, Output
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


if __name__ == "__main__":
    commands = {"init": init, "run-kanshi": run_kanshi, "worker": worker}
    if len(sys.argv) != 2 or sys.argv[1] not in commands:
        raise SystemExit("Use init, run-kanshi or worker")
    commands[sys.argv[1]]()
