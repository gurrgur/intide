#!/usr/bin/env python3
"""Record a bounded Wayfire/Wayland timeline for Perfetto using the current session."""
import argparse
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from wfde.common.ipc import IPCError, Wayfire  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    start = commands.add_parser("start", help="Start a fresh in-memory capture")
    start.add_argument("--max-events", type=int, default=100000)
    commands.add_parser("status")
    stop = commands.add_parser("stop", help="Stop and export; never overwrites existing files")
    stop.add_argument("--output", type=lambda value: str(Path(value).absolute()))
    args = parser.parse_args()
    data = {"action": args.action}
    if args.action == "start":
        data["max_events"] = args.max_events
    if args.action == "stop" and args.output:
        data["path"] = args.output
    try:
        print(json.dumps(Wayfire(timeout=60).call("wfde/trace-events", data), indent=2))
    except (IPCError, OSError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
