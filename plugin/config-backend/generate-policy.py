#!/usr/bin/env python3
"""Compile the managed plugin set from the shipped profile, never runtime data."""
import configparser
import json
import pathlib
import re
import sys

config = configparser.ConfigParser(interpolation=None, strict=True)
config.read(sys.argv[1], encoding="utf-8")
plugins = config.get("core", "plugins").split()
if not plugins or len(plugins) != len(set(plugins)) or any(
    not re.fullmatch(r"[a-zA-Z0-9_-]+", plugin) for plugin in plugins
) or not {"wfde", "ipc", "ipc-rules"}.issubset(plugins):
    raise SystemExit("Invalid canonical WFDE plugin policy")
pathlib.Path(sys.argv[2]).write_text(
    "// Generated from data/wayfire.ini. Do not edit.\n"
    "#pragma once\n"
    "namespace wfde { inline constexpr char managed_plugins[] = "
    + json.dumps(" ".join(plugins)) + "; }\n",
    encoding="utf-8",
)
