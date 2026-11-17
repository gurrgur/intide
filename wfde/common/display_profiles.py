"""Confirmed layouts per connector combination, beside the managed Wayfire INI.

Saved only after compositor confirmation; an interrupted save loses the new
profile, never promotes an unconfirmed layout. Connector identity matches labwc.
"""
import json
import os
from pathlib import Path
import tempfile

from wfde.common.ini import wayfire_config_path


def topology(outputs):
    if not isinstance(outputs, list) or not outputs:
        raise ValueError("Empty or invalid display profile")
    names = [o["name"] for o in outputs]
    if not all(isinstance(n, str) and n and "\0" not in n for n in names) or len(set(names)) != len(names):
        raise ValueError("Invalid or duplicate display identifiers")
    return sorted(names)


def save(outputs):
    names = topology(outputs)
    path = Path(wayfire_config_path() + ".outputs.json")
    try:
        profiles = json.loads(path.read_text())
    except FileNotFoundError:
        profiles = []
    if not isinstance(profiles, list):
        raise ValueError("Invalid display profile file; refusing to overwrite")
    profiles = [p for p in profiles if topology(p) != names]
    profiles.append(outputs)
    data = json.dumps(profiles, allow_nan=False, indent=2) + "\n"
    if len(data.encode()) > 1024 * 1024:
        raise ValueError("Display profile file too large")
    fd, temporary = tempfile.mkstemp(prefix=".outputs-", dir=path.parent)
    try:
        with os.fdopen(fd, "w") as file:
            file.write(data)
            file.flush()
            os.fsync(file.fileno())
        os.replace(temporary, path)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)
