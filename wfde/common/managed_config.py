"""Automatic, backed-up migration of the WFDE-owned Wayfire profile."""

import argparse
import json
import os
from pathlib import Path
import tempfile

from wfde.common.ini import WayfireIni, _KEY, _SECTION
from wfde.common.view_rules import add_app, app_id_of, join_terms, split_terms

OUTLINE = ("windeco", "outline_views")
# Apps of the template's outline list already merged into this profile, kept as a
# comment in [windeco] so an app is added once and stays removed if the user drops it.
OFFERED = "# wfde: default outline apps offered: "
# The template's outline apps before profiles recorded what they were offered.
FIRST_OFFERED = ("chromium", "google-chrome", "code", "com.microsoft.VSCode", "obsidian",
                 "md.obsidian.Obsidian")


def _outline_key(term):
    """How a template outline term is recorded as offered: its app ID, or the term itself."""
    app = app_id_of(term)
    return app if app is not None else term.strip()


def _merge_outline_defaults(ini, defaults):
    """Add apps (and app rules) that joined the template's outline list since the profile saw it."""
    template = {_outline_key(term): term for term in split_terms(defaults.get(*OUTLINE))}
    location = ini._section_range(OUTLINE[0])
    marker, offered = None, None
    if location:
        for index in range(location[0] + 1, location[1]):
            if ini.lines[index].startswith(OFFERED):
                marker = index
                try:
                    offered = [str(app) for app in json.loads(ini.lines[index][len(OFFERED):])]
                except (ValueError, TypeError):
                    offered = None
                break
    current = ini.get(*OUTLINE)
    if offered is None:
        # A profile copied from this template has seen it all; older ones the first list.
        offered = list(template) if current == defaults.get(*OUTLINE) else list(FIRST_OFFERED)
    new = [key for key in template if key not in offered]
    if new:
        value = current or "none"
        for key in new:
            term = template[key]
            if app_id_of(term) is not None:
                value = add_app(value, key)
            elif key not in (t.strip() for t in split_terms(value)):
                value = join_terms(split_terms(value) + [key])
        ini.set(*OUTLINE, value)
    line = OFFERED + json.dumps(offered + new)
    if marker is not None:
        ini.lines[marker] = line
    else:
        location = ini._section_range(OUTLINE[0])
        ini.lines.insert(location[0] + 1, line)


def managed_lines(profile, template):
    """Preserve preferences, migrate move, then fill only missing defaults."""
    ini = WayfireIni.__new__(WayfireIni)
    ini.lines = profile.splitlines()
    defaults = WayfireIni.__new__(WayfireIni)
    defaults.lines = template.splitlines()
    plugins = defaults.get("core", "plugins")
    if not plugins:
        raise ValueError("Installed WFDE template has no core/plugins policy")

    # Read all legacy sections before commenting them, keeping explicit snapping values.
    had_move = "move" in ini.sections()
    section = None
    legacy = {}
    existing = {}
    for line in ini.lines:
        header = _SECTION.match(line)
        if header:
            section = header.group("name").strip()
        else:
            key = _KEY.match(line)
            if key:
                existing.setdefault((section, key.group("key")), key.group("value").strip())
                if section == "move":
                    legacy.setdefault(key.group("key"), key.group("value").strip())
    policy = {("core", "plugins"): plugins, ("workarounds", "auto_reload_config"): "true"}
    # Legacy grid geometry animation competes with kinetic during snapped moves.
    if had_move:
        policy[("grid", "type")] = "none"
    section = None
    pinned = set()
    for index, line in enumerate(ini.lines):
        header = _SECTION.match(line)
        if header:
            section = header.group("name").strip()
        key = _KEY.match(line)
        if section == "move" and (header or key):
            ini.lines[index] = "# WFDE migrated: " + line
        elif key and (section, key.group("key")) in policy:
            option = (section, key.group("key"))
            ini.lines[index] = (f"{option[1]} = {policy[option]}" if option not in pinned else
                                "# WFDE ignored duplicate: " + line)
            pinned.add(option)
    # Policy writes bypass the public editor, which rejects these options.
    for (section, key), value in policy.items():
        if (section, key) not in pinned:
            location = ini._section_range(section)
            if location:
                ini.lines.insert(location[0] + 1, f"{key} = {value}")
            else:
                ini.lines += ["", f"[{section}]", f"{key} = {value}"]
    for key, value in legacy.items():
        if ("snapping", key) not in existing:
            ini.set("snapping", key, value)
            existing[("snapping", key)] = value
    for section in defaults.sections():
        for key, value in defaults.items(section).items():
            if (section, key) in policy:
                continue
            if (section, key) not in existing:
                ini.set(section, key, value)
                existing[(section, key)] = value
    if defaults.get(*OUTLINE):
        _merge_outline_defaults(ini, defaults)
    return "\n".join(ini.lines) + "\n"


def migrate(path, template_path):
    """Read strictly; create a recovery copy before any existing-profile mutation."""
    path = Path(path)
    template = Path(template_path).read_text(encoding="utf-8")
    if path.is_symlink():
        raise ValueError(f"Refusing to replace symlinked WFDE profile: {path}")
    try:
        original = path.read_bytes()
    except FileNotFoundError:
        original = None
    text = managed_lines(original.decode("utf-8") if original is not None else template, template)
    data = text.encode("utf-8")
    if original == data:
        return None
    path.parent.mkdir(parents=True, exist_ok=True)
    backup = None
    if original is not None:
        fd, backup = tempfile.mkstemp(prefix=path.name + ".pre-wfde-", dir=path.parent)
        with os.fdopen(fd, "wb") as stream:
            stream.write(original)
            stream.flush()
            os.fsync(stream.fileno())
    fd, temporary = tempfile.mkstemp(prefix="." + path.name + ".", dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        # Do not silently replace settings saved while migration was preparing its backup.
        current = path.read_bytes() if path.exists() else None
        if current != original or path.is_symlink():
            raise OSError("WFDE profile changed during migration; retry session startup")
        os.replace(temporary, path)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)
    return backup


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile")
    parser.add_argument("template")
    args = parser.parse_args()
    try:
        backup = migrate(args.profile, args.template)
    except (OSError, UnicodeError, ValueError) as error:
        parser.exit(1, f"WFDE configuration migration failed: {error}\n")
    if backup:
        print(f"WFDE configuration backup: {backup}")


if __name__ == "__main__":
    main()
