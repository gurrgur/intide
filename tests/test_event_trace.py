"""Exercise the real recorder against libwayland and apply the distributed core hooks."""
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import stat
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PATCH = "0003-add-render-budgets-and-presentation-tracing.patch"


class EventTraceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        archive = ROOT / "packaging/arch-wayfire/wayfire-0.11.0.tar.xz"
        if not archive.exists():
            raise unittest.SkipTest("Download upstream Wayfire tarball with makepkg first")
        for tool in ("c++", "cc", "pkg-config", "patch", "tar", "wayland-scanner"):
            if not shutil.which(tool):
                raise unittest.SkipTest(f"Missing {tool}")
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.directory = Path(cls.temp.name)
        cls.source = cls.directory / "wayfire-0.11.0"
        subprocess.run(["tar", "-xf", str(archive), "-C", str(cls.directory)], check=True)
        for patch in sorted((ROOT / "packaging/patches/wayfire").glob("*.patch")):
            subprocess.run(["patch", "--batch", "-p1", "-i", str(patch)],
                           cwd=cls.source, capture_output=True, check=True)
        flags = shlex.split(subprocess.check_output(
            ["pkg-config", "--cflags", "--libs", "wayfire", "wayland-client", "yyjson"], text=True))
        protocol_dir = Path(subprocess.check_output(
            ["pkg-config", "--variable=pkgdatadir", "wayland-protocols"], text=True).strip())
        protocol = protocol_dir / "stable/presentation-time/presentation-time.xml"
        for mode, name in (("server-header", "presentation-time-server-protocol.h"),
                           ("client-header", "presentation-time-client-protocol.h"),
                           ("private-code", "presentation-time.c")):
            subprocess.run(["wayland-scanner", mode, str(protocol), str(cls.directory / name)], check=True)
        protocol_object = cls.directory / "presentation-time.o"
        subprocess.run(["cc", "-c", str(cls.directory / "presentation-time.c"),
                        "-o", str(protocol_object)], check=True)
        binary = cls.directory / "recorder-test"
        subprocess.run(["c++", "-std=c++17", "-UNDEBUG", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT / "plugin/src"), "-I", str(cls.directory),
                        str(ROOT / "tests/event_trace_fixture.cpp"), str(protocol_object),
                        str(cls.source / "src/core/object.cpp"),
                        str(cls.source / "subprojects/wf-json/src/json.cpp"),
                        *flags, "-o", str(binary)], check=True)
        cls.path = cls.directory / "trace.json"
        subprocess.run([str(binary), str(cls.path)], check=True, timeout=15)
        cls.trace = json.loads(cls.path.read_text())

    def test_real_wayland_callback_commit_and_destruction(self):
        events = self.trace["traceEvents"]
        names = [event["name"] for event in events]
        self.assertEqual(names.count("frame_callback_sent"), 1)  # display.sync excluded
        self.assertEqual(names.count("commit_received"), 4)
        self.assertEqual(names.count("surface_destroyed"), 3)
        observed = [event for event in events if event["name"] == "surface_observed"]
        self.assertEqual(len({event["tid"] for event in observed}), 3)
        self.assertEqual(len({event["pid"] for event in observed}), 2)
        response = [event for event in events if event["name"] == "callback_to_next_commit"]
        self.assertEqual([event["ph"] for event in response], ["B", "E"])
        self.assertLessEqual(response[0]["ts"], response[1]["ts"])
        self.assertEqual(response[0]["tid"], response[1]["tid"])
        commits = [event["args"]["sequence"] for event in events if event["name"] == "commit_received"]
        self.assertEqual(commits, [1, 2, 1, 1])

    def test_native_slices_and_metadata(self):
        events = self.trace["traceEvents"]
        composition = [event for event in events if event["name"] == "composition"]
        self.assertEqual([event["ph"] for event in composition], ["B", "E"])
        self.assertTrue(any(event.get("args", {}).get("name") == 'Output TEST-"output' for event in events))
        presentation = next(event for event in events if event["name"] == "presented")
        self.assertEqual(presentation["args"]["sequence"], 42)
        self.assertEqual(presentation["args"]["refresh_ns"], 8333333)
        self.assertEqual(presentation["args"]["compositor_budget_ms"], 1.25)
        self.assertEqual(presentation["args"]["client_budget_ms"], 3.75)
        planned = next(event for event in events if event["name"] == "callback_deadline")
        target = next(event for event in events if event["name"] == "callback_deadline (target)")
        self.assertAlmostEqual(target["ts"] - planned["ts"], 5000)
        sent = next(event for event in events if event["name"] == "callbacks_sent")
        self.assertEqual(sent["args"]["lateness_ns"], 1000)
        reported = next(event for event in events if event["name"] == "presentation (reported)")
        self.assertAlmostEqual(reported["ts"] - presentation["ts"], 410.783)
        labels = [event.get("args", {}).get("name", "") for event in events if event["name"] == "process_name"]
        self.assertTrue(any(name.startswith("Updated application — Client #1") for name in labels))
        self.assertTrue(any(name.startswith("Fixture application — Client #2") for name in labels))
        self.assertEqual(self.trace["metadata"]["clock"], "CLOCK_MONOTONIC")
        self.assertGreater(self.trace["metadata"]["origin_ns"], 0)

    def test_client_presentation_feedback(self):
        events = self.trace["traceEvents"]
        presented = next(event for event in events if event["name"] == "client_presented")
        discarded = next(event for event in events if event["name"] == "client_discarded")
        reported = next(event for event in events if event["name"] == "client presentation (reported)")
        self.assertEqual(presented["args"]["sequence"], 1)
        self.assertEqual(discarded["args"]["sequence"], 2)
        self.assertEqual(presented["args"]["vblank_sequence"], 99)
        self.assertEqual(presented["args"]["refresh_ns"], 8333333)
        self.assertTrue(presented["args"]["presented"])
        self.assertFalse(discarded["args"]["presented"])
        self.assertEqual(reported["tid"], presented["tid"])
        self.assertGreater(reported["ts"], presented["ts"])
        self.assertEqual(sum(event["name"] == "presentation_requested" for event in events), 2)

    def test_cursor_sequence_commit_matching_and_privacy(self):
        events = self.trace["traceEvents"]
        self.assertTrue(self.trace["metadata"]["cursor_tracing"])
        received = [e for e in events if e["name"] == "pointer_motion_received"]
        updated = [e for e in events if e["name"] == "cursor_position_updated"]
        self.assertEqual([e["args"]["motion_id"] for e in received], [1, 2, 3, 5, 6])
        self.assertEqual([e["args"]["motion_id"] for e in updated], [1, 2, 3])
        self.assertEqual(received[0]["args"]["input_time_msec"], 2**32 - 1)
        self.assertEqual(received[1]["args"]["input_time_msec"], 0)
        self.assertTrue(received[1]["args"]["absolute"])
        spans = [e["ph"] for e in events if e["name"] == "pointer_motion_dispatch"]
        self.assertEqual(spans, ["B", "E"] * 5)
        self.assertTrue(any(e["name"] == "pointer_dispatch_interrupted" for e in events))
        all_feedback = [e for e in events if e["name"] == "cursor_presentation_feedback"]
        hidden = next(e for e in all_feedback if not e["args"]["hardware_cursor_visible"] and
                      not e["args"]["software_cursor_visible"])
        self.assertEqual(hidden["args"]["latest_position_sequence"], 4)
        self.assertNotIn("latest_position_age_ns", hidden["args"])
        feedback = [e for e in all_feedback if e is not hidden]
        self.assertEqual(len(feedback), 2)  # Destroyed/unmatched commits produce no invented match.
        self.assertTrue(feedback[0]["args"]["first_feedback_for_position"])
        self.assertFalse(feedback[1]["args"]["first_feedback_for_position"])
        self.assertNotIn("latest_position_age_ns", feedback[1]["args"])
        args = feedback[0]["args"]
        self.assertEqual(args["output_commit_sequence"], 0)  # Wrapped sequence is valid.
        self.assertEqual(args["latest_position_sequence"], 2)  # Not overwritten by motion 3.
        self.assertTrue(args["hardware_cursor_visible"])
        self.assertFalse(args["software_cursor_visible"])
        self.assertEqual(args["latest_position_age_ns"], args["presentation_ns"] - args["position_update_ns"])
        discarded = next(e for e in events if e["name"] == "cursor_commit_discarded")
        self.assertEqual(discarded["args"]["latest_position_sequence"], 3)
        self.assertNotIn("latest_position_age_ns", discarded["args"])
        software = next(e for e in events if e["name"] == "software_cursor_draw")
        self.assertTrue(software["args"]["software_cursor_visible"])
        self.assertNotIn("output_commit_sequence", software["args"])
        warp = next(e for e in events if e["name"] == "cursor_warp")
        self.assertEqual(warp["args"]["motion_id"], 4)
        self.assertNotIn("input_time_msec", warp["args"])
        self.assertTrue(any(e["name"] == "cursor commit presentation (reported)" for e in events))
        for event in events:
            if event.get("cat") == "cursor":
                self.assertFalse({"x", "y", "delta_x", "delta_y", "button", "key", "source_event"}
                                 & event["args"].keys())

    def test_bounded_capture_and_private_file(self):
        bounded = json.loads(Path(str(self.path) + ".bounded").read_text())
        self.assertEqual(bounded["metadata"]["max_events"], 1000)
        self.assertGreater(bounded["metadata"]["dropped_events"], 0)
        self.assertTrue(any(event["name"] == "capture_stopped (truncated)" for event in bounded["traceEvents"]))
        self.assertEqual(stat.S_IMODE(os.stat(self.path).st_mode), 0o600)
        # Both buffer and virtual track storage are bounded; export adds a small summary/metadata overhead.
        self.assertLess(len(bounded["traceEvents"]), 2100)

    def test_stop_closes_live_windows_as_interrupted(self):
        interrupted = json.loads(Path(str(self.path) + ".interrupted").read_text())
        events = interrupted["traceEvents"]
        self.assertTrue(any(event["name"] == "response_interrupted" for event in events))
        response = [event["ph"] for event in events if event["name"] == "callback_to_next_commit"]
        self.assertEqual(response, ["B", "E"])
        label = next(event["args"]["name"] for event in events if event["name"] == "process_name")
        application = label.split(" — ")[0]
        self.assertEqual(application, "x" * 99 + "\ufffd" + "😀" * 6)
        self.assertLessEqual(len(application.encode("utf-8")), 127)

    def test_bridge_and_patch_copies_match(self):
        bridge = (ROOT / "plugin/common/render-trace.hpp").read_bytes()
        self.assertEqual(bridge, (self.source / "src/api/wayfire/render-trace.hpp").read_bytes())
        for kind in ("control", "query", "event"):
            self.assertIn(f"struct render_trace_{kind}_v2_signal".encode(), bridge)
        for patch in sorted(p.name for p in (ROOT / "packaging/patches/wayfire").glob("*.patch")):
            shared = (ROOT / "packaging/patches/wayfire" / patch).read_bytes()
            self.assertEqual(shared, (ROOT / "packaging/arch-wayfire" / patch).read_bytes())
            self.assertIn(hashlib.blake2b(shared).hexdigest(),
                          (ROOT / "packaging/arch-wayfire/PKGBUILD").read_text())


if __name__ == "__main__":
    unittest.main()
