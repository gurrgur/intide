"""Minimal line-preserving editor for wayfire.ini.

Wayfire reloads its config file when it changes, so writing an option here
applies it live. Comments, order and unknown sections are kept untouched.
"""

import os
import re

_SECTION = re.compile(r"^\s*\[(?P<name>[^\]]+)\]\s*(?:#.*)?$")
_KEY = re.compile(r"^\s*(?P<key>[^=#;\s][^=]*?)\s*=\s?(?P<value>.*)$")


def wayfire_config_path():
    path = os.environ.get("WFDE_WAYFIRE_CONFIG")
    if path:
        return path
    from wfde import CONFIG_DIR
    return os.path.join(CONFIG_DIR, "wayfire.ini")


class WayfireIni:
    def __init__(self, path=None):
        self.path = path or wayfire_config_path()
        self.reload()

    def reload(self):
        try:
            with open(self.path) as f:
                self.lines = f.read().splitlines()
        except OSError:
            self.lines = []

    def _section_range(self, section):
        start = None
        for i, line in enumerate(self.lines):
            m = _SECTION.match(line)
            if m:
                if start is not None:
                    return start, i
                if m.group("name").strip() == section:
                    start = i
        if start is not None:
            return start, len(self.lines)
        return None

    def sections(self):
        return [m.group("name").strip() for m in map(_SECTION.match, self.lines) if m]

    def get(self, section, key, default=None):
        r = self._section_range(section)
        if not r:
            return default
        for line in self.lines[r[0] + 1:r[1]]:
            m = _KEY.match(line)
            if m and m.group("key") == key:
                return m.group("value").strip()
        return default

    def items(self, section):
        r = self._section_range(section)
        out = {}
        if r:
            for line in self.lines[r[0] + 1:r[1]]:
                m = _KEY.match(line)
                if m:
                    out[m.group("key")] = m.group("value").strip()
        return out

    def set(self, section, key, value):
        if (section.strip(), key.strip()) in {("core", "plugins"), ("workarounds", "auto_reload_config")}:
            raise ValueError(f"WFDE owns {section}/{key}; this is not a user preference")
        value = str(value)
        r = self._section_range(section)
        if not r:
            if self.lines and self.lines[-1].strip():
                self.lines.append("")
            self.lines += [f"[{section}]", f"{key} = {value}"]
            return
        last_key = r[0]
        for i in range(r[0] + 1, r[1]):
            m = _KEY.match(self.lines[i])
            if m:
                last_key = i
                if m.group("key") == key:
                    self.lines[i] = f"{key} = {value}"
                    return
        self.lines.insert(last_key + 1, f"{key} = {value}")

    def remove(self, section, key):
        if (section.strip(), key.strip()) in {("core", "plugins"), ("workarounds", "auto_reload_config")}:
            raise ValueError(f"WFDE owns {section}/{key}; this is not a user preference")
        r = self._section_range(section)
        if not r:
            return
        for i in range(r[0] + 1, r[1]):
            m = _KEY.match(self.lines[i])
            if m and m.group("key") == key:
                del self.lines[i]
                return

    def save(self):
        # Write in place: Wayfire watches this file and reloads it.
        with open(self.path, "w") as f:
            f.write("\n".join(self.lines) + "\n")


def is_labwc():
    return os.environ.get("WFDE_COMPOSITOR") == "labwc"


def compositor_config(path=None):
    """Select the session's editor; explicit WayfireIni remains available for migration."""
    if is_labwc():
        from wfde.common.labwc_config import LabwcConfig
        return LabwcConfig(path)
    return WayfireIni(path)


def set_options(options, path=None):
    """Set {"section/key": value} in one write."""
    ini = compositor_config(path)
    for full, value in options.items():
        section, key = full.split("/", 1)
        ini.set(section, key, value)
    ini.save()
