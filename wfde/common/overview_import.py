"""Opt-in, non-destructive import of legacy overview behavior into a labwc profile."""
import argparse
import configparser
import hashlib
import json
import os
from pathlib import Path
import re
import xml.etree.ElementTree as ET

from wfde.common.labwc_config import LabwcConfig, OVERVIEW_FIELDS, canonical_binding, _read


def translate_binding(value):
    """Only translate unambiguous keyboard activators; report everything else."""
    match = re.fullmatch(r"\s*((?:<[^>]+>\s*)*)KEY_([A-Z0-9_]+)\s*", value, re.I)
    if not match:
        raise ValueError("unsupported activator (only keyboard combinations can be imported)")
    mods = re.findall(r"<([^>]+)>", match[1].lower())
    aliases = {"super": "W", "ctrl": "C", "alt": "A", "shift": "S"}
    if any(mod not in aliases for mod in mods) or len(set(mods)) != len(mods):
        raise ValueError("unsupported or repeated modifier")
    key = match[2].upper()
    names = {"TAB": "Tab", "SPACE": "space", "ENTER": "Return", "ESC": "Escape",
             "LEFT": "Left", "RIGHT": "Right", "UP": "Up", "DOWN": "Down",
             "HOME": "Home", "END": "End", "PAGEUP": "Prior", "PAGEDOWN": "Next"}
    if re.fullmatch(r"[A-Z0-9]", key):
        key = key.lower()
    elif re.fullmatch(r"F(?:[1-9]|1[0-2])", key):
        pass
    elif key in names:
        key = names[key]
    else:
        raise ValueError("unsupported key name")
    return "-".join([aliases[mod] for mod in mods] + [key])


def _backup(path, data):
    # Content-addressed, exclusive backup: repeat imports never overwrite backups.
    digest = hashlib.sha256(data).hexdigest()[:16]
    candidate = path.with_name(path.name + ".overview-" + digest + ".bak")
    try:
        fd = os.open(candidate, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    except FileExistsError:
        if _read(candidate) != data:
            raise OSError("Overview backup conflicts with existing file")
    else:
        with os.fdopen(fd, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
    return str(candidate)


def _owned_bindings(config):
    owned = []
    for keyboard in config.root.findall("keyboard"):
        children = list(keyboard)
        for marker, binding in zip(children, children[1:]):
            if marker.tag is not ET.Comment or not (marker.text or "").startswith("wfde:overview-binding:"):
                continue
            key = marker.text.removeprefix("wfde:overview-binding:")
            actions = list(binding)
            if (binding.tag == "keybind" and binding.attrib == {"key": key}
                    and len(actions) == 1 and actions[0].tag == "action"
                    and actions[0].attrib == {"name": "ToggleOverview"} and not len(actions[0])):
                owned.append((keyboard, marker, binding))
    return owned


def import_overview(source, destination=None, *, capability=None, dry_run=False):
    """Return applied/preserved/unsupported reports; never change the source INI.

    capability is dependency injection for isolated tests. CLI always negotiates
    with the running compositor. Existing XML values/bindings always win.
    """
    if capability is None:
        from wfde.common.overview import available
        capability = available()
    parser = configparser.ConfigParser(interpolation=None)
    with Path(source).open(encoding="utf-8") as stream:
        parser.read_file(stream)
    values = parser._sections.get("overview", {})
    report = {"applied": [], "preserved": [], "unsupported": {}, "backup": None,
              "dry_run": dry_run}
    if not capability:
        report["unsupported"] = {key: "running compositor does not advertise overview" for key in values}
        return report
    config = LabwcConfig(destination, overview_available=True)
    for key, value in values.items():
        if key == "toggle":
            continue
        if key not in OVERVIEW_FIELDS:
            report["unsupported"][key] = "not applied: physics stay internal; appearance is theme-derived"
            continue
        if config._node("overview", key) is not None:
            report["preserved"].append(key)
            continue
        try:
            config.set("overview", key, value)
        except ValueError as error:
            report["unsupported"][key] = str(error)
        else:
            report["applied"].append(key)
    if "toggle" in values:
        owned = _owned_bindings(config)
        managed = {binding for _, _, binding in owned}
        keyboard = config.root.find("keyboard")
        bindings = config.root.findall("keyboard/keybind")
        if any(b not in managed and b.find("action[@name='ToggleOverview']") is not None for b in bindings):
            report["preserved"].append("toggle")
        else:
            candidates = []
            disabled = values["toggle"].strip().lower() in ("", "none")
            for activator in ([] if disabled else values["toggle"].split("|")):
                label = "toggle:" + activator.strip()
                try:
                    candidates.append((label, translate_binding(activator)))
                except ValueError as error:
                    report["unsupported"][label] = str(error)
            # Only replace generated bindings if the entire source is understood.
            if any(k.startswith("toggle:") for k in report["unsupported"]):
                for label, _ in candidates:
                    report["unsupported"][label] = "not applied: other activators unsupported"
            if disabled or candidates and not any(k.startswith("toggle:") for k in report["unsupported"]):
                occupied = {canonical_binding(b.get("key", "")) for b in bindings if b not in managed}
                for label, key in candidates:
                    if canonical_binding(key) in occupied:
                        report["unsupported"][label] = "not applied: destination key already bound"
                if not any(k.startswith("toggle:") for k in report["unsupported"]):
                    for parent, marker, binding in owned:
                        parent.remove(marker)
                        parent.remove(binding)
                        config.dirty.add("rc.xml")
                    if keyboard is None:
                        keyboard = ET.SubElement(config.root, "keyboard")
                    for label, key in candidates:
                        if canonical_binding(key) in occupied:
                            continue
                        ET.SubElement(ET.SubElement(keyboard, "keybind", key=key), "action", name="ToggleOverview")
                        occupied.add(canonical_binding(key))
                        config.dirty.add("rc.xml")
                        report["applied"].append(label)
                    marker = "wfde:overview-defaults-v1"
                    if not any(n.tag is ET.Comment and (n.text or "").strip() == marker for n in config.root.iter()):
                        keyboard.append(ET.Comment(marker))
                        config.dirty.add("rc.xml")
                    if disabled and config.dirty:
                        report["applied"].append("toggle:disabled")
    if config.dirty and not dry_run:
        original = config.original["rc.xml"]
        if _read(config.path) != original:
            raise OSError("Labwc configuration changed during overview import")
        report["backup"] = _backup(config.path, original)
        config.save(reload_compositor=False)
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="legacy Wayfire INI (read only)")
    parser.add_argument("--destination", type=Path, help="initialized labwc profile directory")
    parser.add_argument("--dry-run", action="store_true", help="report without writing or backing up")
    args = parser.parse_args(argv)
    try:
        report = import_overview(args.source, args.destination, dry_run=args.dry_run)
    except (OSError, ValueError, configparser.Error) as error:
        parser.exit(1, f"wfde-import-overview: {error}\n")
    print(json.dumps(report, indent=2))
    return 2 if report["unsupported"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
