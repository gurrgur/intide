#!/usr/bin/env python3
"""Policy-only: python3 plugin/config-backend/test-backend.py --build-dir build
Headless integration (explicit capability entry): add --runtime.
The runtime test configures a private backend against staged build/stock modules;
never installs, launches a session, or reads/writes a live user profile.
"""
import argparse
import configparser
import fcntl
import json
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
BUNDLED = {"wfde", "snapping", "kinetic", "edge-clamp", "overview", "alttab", "menu-focus", "windeco"}


class IPC:
    def __init__(self, path):
        self.socket = socket.socket(socket.AF_UNIX)
        self.socket.settimeout(2)
        self.socket.connect(str(path))

    def call(self, method, data=None):
        payload = json.dumps({"method": method, "data": data or {}}).encode()
        self.socket.sendall(struct.pack("<I", len(payload)) + payload)

        def receive(size):
            data = b""
            while len(data) < size:
                part = self.socket.recv(size - len(data))
                if not part:
                    raise RuntimeError("IPC closed")
                data += part
            return data

        return json.loads(receive(struct.unpack("<I", receive(4))[0]))

    def value(self, option):
        reply = self.call("wayfire/get-config-option", {"option": option})
        assert reply["result"] == "ok", reply
        return reply["value"]


def wait_for(check, process, timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        assert process.poll() is None, "Compositor exited before condition was met"
        result = check()
        if result:
            return result
        time.sleep(0.05)
    raise AssertionError("Timed out waiting for private compositor")


def generator_test():
    with tempfile.TemporaryDirectory(prefix="wfde-policy-") as temporary:
        source = Path(temporary) / "profile.ini"
        header = Path(temporary) / "policy.hpp"
        command = [sys.executable, str(ROOT / "plugin/config-backend/generate-policy.py"),
                   str(source), str(header)]
        for plugins in ("", "wfde ipc ipc-rules wfde", "wfde ipc ipc-rules /tmp/plugin", "cube"):
            source.write_text("[core]\nplugins = " + plugins + "\n")
            result = subprocess.run(command, capture_output=True)
            assert result.returncode != 0 and not header.exists(), plugins
        source.write_text("[core]\nplugins = wfde ipc ipc-rules\n")
        subprocess.run(command, check=True)
        assert '"wfde ipc ipc-rules"' in header.read_text()


def runtime_test(build):
    cfg = configparser.ConfigParser(interpolation=None)
    cfg.read(ROOT / "data/wayfire.ini")
    canonical = cfg["core"]["plugins"].split()
    stock = Path(subprocess.check_output(["pkg-config", "--variable=plugindir", "wayfire"], text=True).strip())
    with tempfile.TemporaryDirectory(prefix="wfde-backend-") as temporary:
        temp = Path(temporary)
        modules = temp / "modules"
        modules.mkdir()
        for name in canonical:
            source = (build / "plugin" if name in BUNDLED else stock) / f"lib{name}.so"
            if not source.is_file():
                raise RuntimeError(f"Runtime capability missing: {source}; build all bundled modules first")
            (modules / source.name).symlink_to(source)

        # Compile the real backend with private fixed paths, not an environment bypass.
        private_build = temp / "build"
        subprocess.run(["meson", "setup", str(private_build), str(ROOT),
                        f"-Dwayfire_plugindir={modules}",
                        f"-Dwayfire_metadatadir={ROOT / 'plugin/metadata'}"], check=True)
        subprocess.run(["meson", "compile", "-C", str(private_build), "wfde-config-backend"], check=True)
        backend = private_build / "plugin/libwfde-config-backend.so"
        runtime = temp / "runtime"
        runtime.mkdir(mode=0o700)
        home = temp / "home"
        home.mkdir()
        shadow = temp / "shadow"
        shadow.mkdir()
        (shadow / "libwfde.so").write_text("not a module")
        xdg_shadow = home / "share/wayfire/plugins"
        xdg_shadow.mkdir(parents=True)
        (xdg_shadow / "libwfde.so").write_text("not a module")
        (shadow / "core.xml").write_text('<wayfire><plugin name="core"><option name="plugins" type="string"><default>cube</default></option></plugin></wayfire>')
        env = dict(os.environ, HOME=str(home), XDG_CONFIG_HOME=str(home / "config"),
                   XDG_DATA_HOME=str(home / "share"), XDG_RUNTIME_DIR=str(runtime),
                   WAYFIRE_PLUGIN_PATH=str(shadow), WAYFIRE_PLUGIN_XML_PATH=str(shadow),
                   WAYFIRE_CONFIG_FILE=str(temp / "wrong-profile.ini"), WFDE_DATA_DIR=str(shadow),
                   WLR_BACKENDS="headless", WLR_HEADLESS_OUTPUTS="1", WLR_RENDERER="gles2",
                   WLR_RENDERER_ALLOW_SOFTWARE="1")
        for key in ("WAYLAND_DISPLAY", "WAYFIRE_SOCKET", "DISPLAY"):
            env.pop(key, None)
        profile = temp / "wayfire.ini"

        def profile_text(width):
            return ("[core]\nplugins = cube\nxwayland = false\nvwidth = " + str(width)
                    + "\n[autostart]\nautostart_wf_shell = false\n"
                    "[workarounds]\nauto_reload_config = false\nconfig_reload_delay = 10\n")

        profile.write_text(profile_text(3))
        command = ["wayfire", "-B", str(backend), "-c", str(profile)]
        log_path = temp / "wayfire.log"
        def assert_startup_failure(reason):
            process = subprocess.Popen(command, env=env, stdout=subprocess.PIPE,
                                       stderr=subprocess.STDOUT, text=True)
            try:
                output, _ = process.communicate(timeout=10)
            except subprocess.TimeoutExpired:
                socket_path = next(runtime.glob("wayfire-*.socket"), None)
                fallback = None
                if socket_path:
                    client = IPC(socket_path)
                    try:
                        fallback = client.value("core/vwidth")
                    finally:
                        client.socket.close()
                process.terminate()
                output, _ = process.communicate(timeout=10)
                raise AssertionError(f"{reason}: booted despite failed initial load; "
                                     f"default core/vwidth={fallback}\n{output}")
            assert process.returncode != 0, output
            assert f"Cannot load initial WFDE config profile: {profile}" in output, output
            assert not list(runtime.glob("wayfire-*.socket")), output

        # Parent exists: failure must be the initial read, not directory watching.
        profile.unlink()
        assert profile.parent.is_dir()
        assert_startup_failure("missing profile")
        profile.write_text(profile_text(3))
        profile.chmod(0)
        try:
            if os.geteuid() != 0:
                assert_startup_failure("unreadable profile")
            else:
                print("Unreadable-profile check skipped: root bypasses mode bits")
        finally:
            profile.chmod(0o600)
        with profile.open() as locked:
            fcntl.flock(locked, fcntl.LOCK_EX | fcntl.LOCK_NB)
            assert_startup_failure("locked profile")

        ipc = None
        with log_path.open("w+") as log:
            process = subprocess.Popen(command, env=env, stdout=log, stderr=subprocess.STDOUT)
            try:
                socket_path = wait_for(lambda: next(runtime.glob("wayfire-*.socket"), None), process)
                ipc = IPC(socket_path)
                expected = " ".join(canonical)

                def assert_managed():
                    assert ipc.value("core/plugins") == expected
                    assert ipc.value("workarounds/auto_reload_config") == "true"
                    maps = Path(f"/proc/{process.pid}/maps").read_text()
                    for name in BUNDLED:
                        assert str((build / "plugin" / f"lib{name}.so").resolve()) in maps, name
                    assert "libcube.so" not in maps
                    assert str(shadow) not in maps

                assert_managed()
                for mutation in ("", "ipc ipc-rules cube", expected + " cube"):
                    reply = ipc.call("wayfire/set-config-options", {"core/plugins": mutation})
                    assert reply.get("result") != "ok", reply
                    assert_managed()
                reply = ipc.call("wayfire/set-config-options", {"workarounds/auto_reload_config": "false"})
                assert reply.get("result") != "ok", reply
                reply = ipc.call("wayfire/set-config-options", {"core/vheight": "2"})
                assert reply.get("result") == "ok", reply
                assert ipc.value("core/vheight") == "2"
                assert ipc.call("wayfire/reload-config-metadata")["result"] == "ok"
                assert_managed()
                reply = ipc.call("wayfire/set-config-options", {"core/plugins": "cube"})
                assert reply.get("result") != "ok", reply
                profile.write_text(profile_text(4))
                wait_for(lambda: ipc.value("core/vwidth") == "4", process)
                assert_managed()
                replacement = temp / "replacement.ini"
                replacement.write_text(profile_text(5))
                replacement.replace(profile)
                wait_for(lambda: ipc.value("core/vwidth") == "5", process)
                assert_managed()
                # A failed ordinary reload must retain values, not reset to defaults.
                profile.unlink()
                ipc.call("wayfire/reload-config-metadata")
                assert ipc.value("core/vwidth") == "5"
                assert_managed()
                profile.write_text(profile_text(6))
                wait_for(lambda: ipc.value("core/vwidth") == "6", process)
                reload_error = f"Cannot reload WFDE config profile: {profile}"
                failures = log_path.read_text().count(reload_error)
                with profile.open() as locked:
                    fcntl.flock(locked, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    profile.write_text(profile_text(7))
                    wait_for(lambda: log_path.read_text().count(reload_error) > failures, process)
                    assert ipc.value("core/vwidth") == "6"
                    assert_managed()
                profile.write_text(profile_text(7))
                wait_for(lambda: ipc.value("core/vwidth") == "7", process)
                assert ipc.call("wayfire/reload-plugins")["result"] == "ok"
                assert_managed()
            except BaseException:
                log.flush()
                print(log_path.read_text())
                raise
            finally:
                if ipc:
                    ipc.socket.close()
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)

        # Even if XDG has a same-named copy, a missing fixed module fails closed.
        (modules / "libwfde.so").unlink()
        result = subprocess.run(command, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=10)
        assert result.returncode != 0, result.stdout
        assert "Missing managed Wayfire module:" in result.stdout, result.stdout
        missing_backend = command.copy()
        missing_backend[2] = str(temp / "missing-config-backend.so")
        result = subprocess.run(missing_backend, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=10)
        assert result.returncode != 0, result.stdout
        print("Headless managed backend: initial read failures, last-good reload state, IPC, metadata, live/atomic reload, module provenance and fail-closed startup passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build")
    parser.add_argument("--runtime", action="store_true", help="require headless Wayfire and all canonical modules")
    args = parser.parse_args()
    build = args.build_dir.resolve()
    generator_test()
    subprocess.run([str(build / "plugin/managed-config-policy-test")], check=True)
    if args.runtime:
        runtime_test(build)


if __name__ == "__main__":
    main()
