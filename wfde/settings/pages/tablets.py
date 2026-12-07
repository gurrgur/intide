"""Pen & tablet: per-device settings for graphics tablets and pen displays.

Settings live in the labwc profile as <tablet><device name="..."> entries of
the WFDE labwc fork, matched by the pen's libinput name. A pen display's
touchscreen follows the pen to the same display.
"""
from gi.repository import Adw, GLib, Gtk

from wfde.common import tablets as T
from wfde.common.ini import is_labwc
from wfde.settings import widgets as W
from wfde.settings.widgets import IniKey

ROTATIONS = [(0, "Normal"), (90, "90° clockwise"), (180, "Upside down (left-handed)"), (270, "90° counterclockwise")]
DEFAULTS = {"output": "", "rotate": 0, "mouse_emulation": False, "relative": False,
            "sensitivity": 1.0, "min_pressure": 0.0, "max_pressure": 1.0}


def _label(name):
    """Device name without the libinput part suffix ("Wacom Movink 13")."""
    for suffix in (" Pen", " Stylus", " stylus", " pen"):
        if name.endswith(suffix) and len(name) > len(suffix):
            return name[:-len(suffix)]
    return name


def _output_label(output):
    name = " ".join(x for x in (output.get("make"), output.get("model")) if x and x != "Unknown")
    return f"{name or output['name']} ({output['name']})"


def _outputs():
    try:
        from wfde.common.display_backend import query
        return query()
    except Exception:  # noqa: BLE001 - no outputs just means "All displays" only
        return []


def build():
    p = W.page()
    if not is_labwc():
        W.group(p, description="Pen and tablet settings need the WFDE labwc session.")
        return p
    refresh_button = Gtk.Button(icon_name="view-refresh-symbolic", valign=Gtk.Align.CENTER,
                                tooltip_text="Look for tablets again")
    refresh_button.add_css_class("flat")
    groups = []

    def load():
        from wfde.common.labwc_config import LabwcConfig
        return LabwcConfig()

    def save(change, touch=None):
        """Apply change(entries) to the saved entries and save at once."""
        try:
            ini = load()
            entries = ini.tablets()
            change(entries)
            ini.set_tablets(entries)
            if touch is not None:
                ini.set_touch_output(*touch)
            ini.save()
        except (OSError, ValueError) as error:
            W.toast(p, str(error))
            return False
        return True

    def refresh(*_):
        for g in groups:
            p.remove(g)
        groups.clear()
        try:
            saved = {t["name"].lower(): t for t in load().tablets()}
        except (OSError, ValueError) as error:
            saved = {}
            W.toast(p, str(error))
        outputs = _outputs()
        connected = T.devices()
        names = {d["name"].lower() for d in connected}
        for device in connected:
            groups.append(device_group(device, saved.get(device["name"].lower()), outputs))
        if not connected:
            g = W.group(p, "Pen & tablet", "No graphics tablet or pen display is connected.",
                        suffix=refresh_button)
            groups.append(g)
        else:
            groups[0].set_header_suffix(refresh_button)
        stale = [t for key, t in saved.items() if key not in names]
        if stale:
            g = W.group(p, "Disconnected tablets", "Saved settings for tablets that are not connected now.")
            for t in stale:
                r = W.row(Adw.ActionRow, _label(t["name"]), subtitle=t["name"])
                forget = Gtk.Button(label="Forget", valign=Gtk.Align.CENTER)
                forget.connect("clicked", lambda _b, name=t["name"]: forget_device(name))
                r.add_suffix(forget)
                g.add(r)
            groups.append(g)
        pointer = W.group(p, "Pointer")
        W.switch_row(pointer, "Touchpad and mouse return to their pointer position",
                     IniKey("input/return_pointer", bool, True),
                     subtitle="After the pen or a touchscreen moved the pointer, the touchpad or mouse "
                              "picks it up where they left it instead of at the pen tip")
        groups.append(pointer)
        note = W.group(p, description="Pen smoothing is off for every tablet, so the pointer follows the pen "
                                      "tip without lag. Drawing apps can still smooth strokes themselves.")
        groups.append(note)

    def forget_device(name):
        if save(lambda entries: entries.__setitem__(slice(None), [
                t for t in entries if t["name"].lower() != name.lower()])):
            refresh()

    def device_group(device, entry, outputs):
        name = device["name"]
        own = T.own_display(device, outputs)
        kind = "Pen display" if own or device["touch"] else "Graphics tablet"
        size = (f" · {device['width_mm']} × {device['height_mm']} mm"
                if device["width_mm"] and device["height_mm"] else "")
        g = W.group(p, _label(name), f"{kind}{size}")
        current = {**DEFAULTS, **(entry or {}), "name": name}

        def update(**values):
            current.update(values)
            touch = None
            if "output" in values and device["touch"]:
                touch = (device["touch"], values["output"])

            def change(entries):
                for t in entries:
                    if t["name"].lower() == name.lower():
                        t.update(current)
                        return
                entries.append(dict(current))
            return save(change, touch)

        # Display
        choices = [("", "All displays")]
        mapped = T.find_output(outputs, current["output"])
        for output in outputs:
            label = _output_label(output)
            if own is output:
                label += " — this pen display"
            choices.append((T.output_identity(output), label))
        if current["output"] and not mapped:
            choices.append((current["output"], f"{current['output']} (not connected)"))
        selected = T.output_identity(mapped) if mapped else current["output"]
        display = W.row(Adw.ComboRow, "Map to display",
                        subtitle="The tablet's surface covers this display"
                        + (" (touch too)" if device["touch"] else ""))
        display.set_model(Gtk.StringList.new([label for _, label in choices]))
        display.set_selected(next((i for i, (v, _) in enumerate(choices) if v == selected), 0))
        display.connect("notify::selected", lambda r, _p: update(output=choices[r.get_selected()][0]))
        g.add(display)
        if own and not current["output"]:
            hint = W.row(Adw.ActionRow, "This pen display spans every display",
                         subtitle=f"Map it to {_output_label(own)} so the pen lands under its tip")
            use = Gtk.Button(label="Map", valign=Gtk.Align.CENTER)
            use.add_css_class("suggested-action")
            use.connect("clicked", lambda _b: display.set_selected(
                next(i for i, (v, _) in enumerate(choices) if v == T.output_identity(own))))
            hint.add_suffix(use)
            g.add(hint)

        # Orientation
        rotate = W.row(Adw.ComboRow, "Orientation",
                       subtitle="Turns the tablet surface; a display's own rotation applies already")
        rotate.set_model(Gtk.StringList.new([label for _, label in ROTATIONS]))
        rotate.set_selected(next((i for i, (v, _) in enumerate(ROTATIONS) if v == current["rotate"]), 0))
        rotate.connect("notify::selected", lambda r, _p: update(rotate=ROTATIONS[r.get_selected()][0]))
        g.add(rotate)

        # Pen motion
        modes = [(False, "Pen (absolute)"), (True, "Mouse (relative)")]
        mode = W.row(Adw.ComboRow, "Pen mode",
                     subtitle="Pen: the pointer jumps to where the pen is. Mouse: the pen moves the pointer.")
        mode.set_model(Gtk.StringList.new([label for _, label in modes]))
        mode.set_selected(1 if current["relative"] else 0)
        g.add(mode)
        speed = scale_row(g, "Mouse mode speed", 0.1, 4.0, 0.05, current["sensitivity"],
                          lambda v: update(sensitivity=v), marks=[1.0])
        speed.set_visible(current["relative"])

        def mode_changed(r, _p):
            relative = modes[r.get_selected()][0]
            speed.set_visible(relative)
            update(relative=relative)
        mode.connect("notify::selected", mode_changed)

        # Pressure
        scale_row(g, "Pressure threshold", 0.0, 0.5, 0.01, current["min_pressure"],
                  lambda v: update(min_pressure=v), marks=[0.0],
                  subtitle="Pressure below this counts as none; raise it if light touches leave marks",
                  percent=True)
        scale_row(g, "Full pressure at", 0.55, 1.0, 0.01, current["max_pressure"],
                  lambda v: update(max_pressure=v), marks=[1.0],
                  subtitle="Lower it to reach full pressure with a lighter hand", percent=True)

        emulate = W.row(Adw.SwitchRow, "Mouse emulation",
                        subtitle="Send mouse clicks instead of pen input; apps get no pressure or tilt")
        emulate.set_active(current["mouse_emulation"])
        emulate.connect("notify::active", lambda r, _p: update(mouse_emulation=r.get_active()))
        g.add(emulate)

        if entry:
            reset = W.row(Adw.ButtonRow, "Reset to defaults") if hasattr(Adw, "ButtonRow") else None
            if reset is None:
                reset = W.row(Adw.ActionRow, "Reset to defaults", activatable=True)
            reset.connect("activated", lambda *_: reset_device(device))
            g.add(reset)
        return g

    def reset_device(device):
        def change(entries):
            entries[:] = [t for t in entries if t["name"].lower() != device["name"].lower()]
        if save(change, (device["touch"], "") if device["touch"] else None):
            refresh()

    refresh_button.connect("clicked", refresh)
    refresh()
    return p


def scale_row(g, title, lo, hi, step, value, on_change, marks=(), subtitle=None, percent=False, debounce=400):
    """A slider row that saves after the value rests for `debounce` ms."""
    r = W.row(Adw.ActionRow, title, subtitle=subtitle or "")
    scale = Gtk.Scale.new_with_range(Gtk.Orientation.HORIZONTAL, lo, hi, step)
    scale.set_hexpand(True)
    scale.set_size_request(220, -1)
    scale.set_valign(Gtk.Align.CENTER)
    scale.set_draw_value(True)
    scale.set_value_pos(Gtk.PositionType.RIGHT)
    scale.set_digits(2)
    if percent:
        scale.set_format_value_func(lambda _s, v: f"{round(v * 100)} %")
    else:
        scale.set_format_value_func(lambda _s, v: f"{v:.2f}×")
    for mark in marks:
        scale.add_mark(mark, Gtk.PositionType.BOTTOM, None)
    scale.set_value(value)
    pending = [0]

    def fire():
        pending[0] = 0
        on_change(round(scale.get_value(), 2))
        return GLib.SOURCE_REMOVE

    def changed(_s):
        if pending[0]:
            GLib.source_remove(pending[0])
        pending[0] = GLib.timeout_add(debounce, fire)

    def flush(_w):
        if pending[0]:
            GLib.source_remove(pending[0])
            fire()
    scale.connect("value-changed", changed)
    scale.connect("unrealize", flush)
    r.add_suffix(scale)
    g.add(r)
    r.scale = scale
    return r
