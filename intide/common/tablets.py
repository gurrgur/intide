"""Graphics tablets and pen displays known to udev, grouped per physical device.

libinput names each part of a tablet after the kernel device ("Wacom Movink 13
Pen", "... Pad", "... Finger") and groups the parts by LIBINPUT_DEVICE_GROUP.
labwc matches its per-device settings by those names. Reads sysfs and the udev
database only, so it needs no access to /dev/input.
"""
from pathlib import Path


def _properties(sys_root, run_root, event):
    try:
        dev = (sys_root / "class/input" / event / "dev").read_text().strip()
        lines = (run_root / f"udev/data/c{dev}").read_text().splitlines()
    except (OSError, ValueError):
        return {}
    return dict(line[2:].split("=", 1) for line in lines if line.startswith("E:") and "=" in line)


def _read(path):
    try:
        return path.read_text().strip()
    except OSError:
        return ""


def devices(sys_root="/sys", run_root="/run"):
    """Pen devices, one dict per physical tablet:
    name (libinput name of the pen), touch (touchscreen of the same device or
    None), pad (None or name), serial, width_mm, height_mm."""
    sys_root, run_root = Path(sys_root), Path(run_root)
    try:
        events = sorted((p.name for p in (sys_root / "class/input").iterdir() if p.name.startswith("event")),
                        key=lambda e: int(e[5:]) if e[5:].isdigit() else 0)
    except OSError:
        return []
    groups = {}
    for event in events:
        props = _properties(sys_root, run_root, event)
        name = _read(sys_root / "class/input" / event / "device/name")
        if not name or props.get("ID_INPUT") != "1":
            continue
        group = props.get("LIBINPUT_DEVICE_GROUP") or name
        if props.get("ID_INPUT_TOUCHSCREEN") == "1":
            kind = "touch"
        elif props.get("ID_INPUT_TABLET_PAD") == "1":
            kind = "pad"
        elif props.get("ID_INPUT_TABLET") == "1":
            kind = "pen"
        else:
            continue
        entry = groups.setdefault(group, {})
        props["INTIDE_UNIQ"] = _read(sys_root / "class/input" / event / "device/uniq")
        entry.setdefault(kind, (name, props))
    out = []
    for parts in groups.values():
        if "pen" not in parts:
            continue  # a plain touchscreen
        name, props = parts["pen"]

        def size(key):
            try:
                return int(props.get(key, ""))
            except ValueError:
                return None
        out.append({
            "name": name,
            "touch": parts["touch"][0] if "touch" in parts else None,
            "pad": parts["pad"][0] if "pad" in parts else None,
            "serial": props.get("ID_SERIAL_SHORT") or props["INTIDE_UNIQ"],
            "width_mm": size("ID_INPUT_WIDTH_MM"),
            "height_mm": size("ID_INPUT_HEIGHT_MM"),
        })
    return out


def output_identity(output):
    """What Settings writes to mapToOutput: the output description without its
    " (connector)" suffix ("make model serial"), stable across ports; the
    connector name when there is no usable description."""
    name, description = output["name"], (output.get("description") or "").strip()
    suffix = f" ({name})"
    if description.endswith(suffix) and len(description) > len(suffix):
        return description[:-len(suffix)]
    return name


def find_output(outputs, value):
    """The output a mapToOutput value names (connector or identity), or None."""
    if not value:
        return None
    for output in outputs:
        if output["name"].lower() == value.lower():
            return output
    for output in outputs:
        if output_identity(output).lower() == value.lower():
            return output
    return None


def own_display(tablet, outputs):
    """For a pen display: the output whose description carries the tablet's
    USB serial (Wacom reports the same serial on both)."""
    serial = (tablet.get("serial") or "").lower()
    if len(serial) < 4:
        return None
    for output in outputs:
        if serial in (output.get("description") or "").lower().split():
            return output
    return None
