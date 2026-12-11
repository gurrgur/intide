"""Bluetooth & devices: Bluetooth, mouse, touchpad, keyboard.
Input options are Wayfire's [input] section (applies live)."""

import os
import re

from gi.repository import Adw, GLib, Gtk

from wfde.settings import widgets as W
from wfde.settings.widgets import ConfigKey, IniKey
from wfde.common.ini import is_labwc


def bluetooth():
    from wfde.services.bluetooth import Bluetooth
    bt = Bluetooth.get()
    p = W.page()
    g = W.group(p)
    power = W.row(Adw.SwitchRow, "Bluetooth")
    power.add_prefix(Gtk.Image(icon_name="bluetooth-symbolic"))
    g.add(power)
    busy = [False]
    power.connect("notify::active", lambda *_: busy[0] or bt.set_powered(power.get_active()))
    paired_g = W.group(p, "Devices")
    found_g = W.group(p, "Add a device", "Put your device in pairing mode. It shows up here.")
    scan_btn = Gtk.Button(label="Search", valign=Gtk.Align.CENTER)
    scan_btn.connect("clicked", lambda *_: bt.stop_discovery() if bt.discovering else bt.start_discovery())
    spinner = Adw.Spinner(visible=False)
    sfx = Gtk.Box(spacing=8)
    sfx.append(spinner)
    sfx.append(scan_btn)
    found_g.set_header_suffix(sfx)
    rows = []

    def dev_row(d, group):
        r = W.row(Adw.ActionRow, d.name)
        r.add_prefix(Gtk.Image(icon_name=d.icon, pixel_size=24))
        busy_dev = d.path in bt.busy
        parts = ["Connecting…" if busy_dev else ("Connected" if d.connected else ("Paired" if d.paired else
                                                                                 "Not paired"))]
        if d.battery is not None:
            parts.append(f"{d.battery}% battery")
        r.set_subtitle(" · ".join(parts))
        if d.paired:
            b = Gtk.Button(label="Disconnect" if d.connected else "Connect", valign=Gtk.Align.CENTER,
                           sensitive=not busy_dev)
            b.connect("clicked", lambda *_: bt.disconnect_device(d) if d.connected else bt.connect_device(
                d, lambda err: err and W.toast(p, f"Couldn't connect: {err}")))
            r.add_suffix(b)
            rm = Gtk.Button(icon_name="user-trash-symbolic", valign=Gtk.Align.CENTER, tooltip_text="Remove device")
            rm.add_css_class("flat")
            rm.connect("clicked", lambda *_: bt.remove_device(d))
            r.add_suffix(rm)
        else:
            b = Gtk.Button(label="Pair", valign=Gtk.Align.CENTER, sensitive=not busy_dev)
            b.add_css_class("suggested-action")
            b.connect("clicked", lambda *_: bt.connect_device(
                d, lambda err: W.toast(p, f"Couldn't pair: {err}" if err else f"{d.name} is ready")))
            r.add_suffix(b)
        group.add(r)
        rows.append((group, r))

    def refresh(*_):
        busy[0] = True
        power.set_active(bt.powered)
        power.set_sensitive(bt.available)
        busy[0] = False
        for grp, r in rows:
            grp.remove(r)
        rows.clear()
        paired_g.set_description(None if bt.available else "No Bluetooth adapter found.")
        on = bt.powered
        paired_g.set_visible(on or not bt.available)
        found_g.set_visible(on)
        devs = bt.devices()
        for d in devs:
            if d.paired:
                dev_row(d, paired_g)
        for d in devs:
            if not d.paired and (d.props.get("Name") or d.props.get("Alias", "").replace("-", ":") != d.props.get("Address")):
                dev_row(d, found_g)
        scan_btn.set_label("Stop" if bt.discovering else "Search")
        spinner.set_visible(bt.discovering)
    h = bt.connect("changed", refresh)
    p.connect("destroy", lambda *_: (bt.disconnect(h), bt.stop_discovery()))
    refresh()
    if bt.powered:
        bt.start_discovery()
    return p


def mouse():
    p = W.page()
    g = W.group(p, description=("Saved labwc preferences; device support and acceptance are not verified."
                                if is_labwc() else None))
    W.combo_row(g, "Primary mouse button", IniKey("input/left_handed_mode", bool, False),
                [(False, "Left"), (True, "Right")])
    W.scale_row(g, "Mouse pointer speed", IniKey("input/mouse_cursor_speed", float, 0.0), -1, 1, 0.05,
                digits=2, marks=[(0, None)])
    W.combo_row(g, "Enhance pointer precision", IniKey("input/mouse_accel_profile", str, "default"),
                [("default", "Default"), ("adaptive", "On (adaptive)"), ("flat", "Off (flat)")])
    g2 = W.group(p, "Scrolling")
    W.scale_row(g2, "Scroll speed", IniKey("input/mouse_scroll_speed", float, 1.0), 0.1, 3, 0.05, digits=2,
                marks=[(1, None)])
    W.switch_row(g2, "Natural scrolling", IniKey("input/mouse_natural_scroll", bool, False),
                 subtitle="Content moves with the wheel direction")
    W.switch_row(g2, "Middle click emulation", IniKey("input/middle_emulation", bool, False),
                 subtitle="Press left and right buttons together")
    return p


def touchpad():
    p = W.page()
    g = W.group(p, description=("Saved labwc preferences; device support and acceptance are not verified."
                                if is_labwc() else None))
    W.switch_row(g, "Disable touchpad while typing", IniKey("input/disable_touchpad_while_typing", bool, False))
    W.switch_row(g, "Disable touchpad when a mouse is connected",
                 IniKey("input/disable_touchpad_while_mouse", bool, False))
    W.scale_row(g, "Cursor speed", IniKey("input/touchpad_cursor_speed", float, 0.0), -1, 1, 0.05, digits=2,
                marks=[(0, None)])
    W.combo_row(g, "Acceleration", IniKey("input/touchpad_accel_profile", str, "default"),
                [("default", "Default"), ("adaptive", "Adaptive"), ("flat", "Flat")])
    g2 = W.group(p, "Taps")
    W.switch_row(g2, "Tap with a single finger to single-click", IniKey("input/tap_to_click", bool, True))
    W.switch_row(g2, "Tap twice and drag to multi-select", IniKey("input/tap_and_drag", bool, True))
    W.switch_row(g2, "Drag lock", IniKey("input/drag_lock", bool, False),
                 subtitle="Lifting the finger briefly doesn't end a tap-drag")
    W.combo_row(g2, "Right click", IniKey("input/click_method", str, "default"),
                [("default", "Device default"), ("clickfinger", "Press with two fingers"),
                 ("button-areas", "Press the lower right corner")])
    g3 = W.group(p, "Scroll & zoom",
                 "GTK 4 apps add kinetic scrolling on top of this. Scroll speed applies to all apps.")
    W.scale_row(g3, "Scroll speed", IniKey("input/touchpad_scroll_speed", float, 1.0), 0.1, 2, 0.05, digits=2,
                marks=[(1, None)])
    W.switch_row(g3, "Natural scrolling", IniKey("input/natural_scroll", bool, True),
                 subtitle="Content follows your fingers")
    W.combo_row(g3, "Scroll method", IniKey("input/scroll_method", str, "default"),
                [("default", "Device default"), ("two-finger", "Two fingers"), ("edge", "Edge"),
                 ("none", "Off")])
    g4 = W.group(p, "Gestures")
    W.combo_row(g4, "Three-finger drag", IniKey("input/3fg_drag", str, "default"),
                [("default", "Device default"), ("3fg-drag-enabled-3fg", "Drag with three fingers"),
                 ("3fg-drag-enabled-4fg", "Drag with four fingers"), ("3fg-drag-disabled", "Off")])
    if is_labwc():
        from wfde.common.overview import observe
        def update(group, supported, enabled):
            group.set_description("Configure overview swipes in System → Multitasking." if supported and enabled
                                  else "Overview swipes are unavailable or disabled in the running compositor.")
        observe(g4, update)
        return p
    g4.add(W.row(Adw.ActionRow, "Three-finger swipe up / down", subtitle="Task view (overview) / close it"))
    g4.add(W.row(Adw.ActionRow, "Three-finger swipe left / right", subtitle="Switch desktops"))
    return p


# ---- keyboard ---------------------------------------------------------------------------

def _xkb_layouts():
    """[(layout, variant, description)] from the XKB registry (evdev.xml and
    evdev.extras.xml). The XML is the source desktops use; custom layouts are
    often only registered there, not in evdev.lst."""
    import xml.etree.ElementTree as ET
    out = {}
    for name in ("evdev.xml", "evdev.extras.xml"):
        try:
            root = ET.parse(f"/usr/share/X11/xkb/rules/{name}").getroot()
        except (OSError, ET.ParseError):
            continue
        for lay in root.iter("layout"):
            ci = lay.find("configItem")
            if ci is None or ci.findtext("name") is None:
                continue
            lname = ci.findtext("name").strip()
            out.setdefault((lname, ""), (ci.findtext("description") or lname).strip())
            vl = lay.find("variantList")
            for var in (vl.iter("variant") if vl is not None else []):
                vci = var.find("configItem")
                if vci is None or vci.findtext("name") is None:
                    continue
                vname = vci.findtext("name").strip()
                out.setdefault((lname, vname), (vci.findtext("description") or vname).strip())
    if not out:
        return [("us", "", "English (US)")]
    return sorted(((l, v, d) for (l, v), d in out.items()), key=lambda t: t[2].lower())


def keyboard():
    p = W.page()
    layouts = _xkb_layouts()
    desc = {(l, v): d for l, v, d in layouts}
    g = W.group(p, "Keyboard layouts", "The first layout is the default. Switch with the shortcut below."
                + (" Labwc preferences are saved and reconfigure is requested; hardware acceptance is not verified."
                   if is_labwc() else ""))
    rows = []

    def current():
        ls = [x.strip() for x in (IniKey("input/xkb_layout").get() or "us").split(",")]
        vs = [x.strip() for x in (IniKey("input/xkb_variant").get() or "").split(",")]
        vs += [""] * (len(ls) - len(vs))
        return list(zip(ls, vs))

    def save(pairs):
        from wfde.common.ini import set_options
        try:
            set_options({"input/xkb_layout": ",".join(l for l, _ in pairs),
                         "input/xkb_variant": ",".join(v for _, v in pairs)})
        except (OSError, ValueError, NotImplementedError) as error:
            W.toast(p, str(error))
        refresh()

    def refresh():
        for r in rows:
            g.remove(r)
        rows.clear()
        pairs = current()
        for i, (l, v) in enumerate(pairs):
            r = W.row(Adw.ActionRow, desc.get((l, v), f"{l} {v}".strip()), subtitle=f"{l}{('(' + v + ')') if v else ''}")
            if i > 0:
                up = Gtk.Button(icon_name="go-up-symbolic", valign=Gtk.Align.CENTER, tooltip_text="Make default")
                up.add_css_class("flat")
                up.connect("clicked", lambda *_, i=i: save([pairs[i]] + pairs[:i] + pairs[i + 1:]))
                r.add_suffix(up)
            if len(pairs) > 1:
                rm = Gtk.Button(icon_name="list-remove-symbolic", valign=Gtk.Align.CENTER, tooltip_text="Remove")
                rm.add_css_class("flat")
                rm.connect("clicked", lambda *_, i=i: save(pairs[:i] + pairs[i + 1:]))
                r.add_suffix(rm)
            g.add(r)
            rows.append(r)
        add = W.row(Adw.ComboRow, "Add a layout")
        W.searchable(add)
        add.set_model(Gtk.StringList.new(["Choose…"] + [d for _, _, d in layouts]))
        add.set_selected(0)

        def picked(*_):
            i = add.get_selected()
            if i > 0:
                l, v, _ = layouts[i - 1]
                if (l, v) not in pairs:
                    GLib.idle_add(lambda: save(pairs + [(l, v)]) and False)
        add.connect("notify::selected", picked)
        g.add(add)
        rows.append(add)
    refresh()

    g2 = W.group(p, "Typing")

    class OptKey(W.Binding):
        """One xkb option group (e.g. grp:) inside input/xkb_options."""

        def __init__(self, prefix):
            self.prefix = prefix

        def _opts(self):
            return [o for o in (IniKey("input/xkb_options").get() or "").split(",") if o]

        def get(self):
            return next((o for o in self._opts() if o.startswith(self.prefix)), "")

        def set(self, value):
            opts = [o for o in self._opts() if not o.startswith(self.prefix)]
            if value:
                opts.append(value)
            IniKey("input/xkb_options").set(",".join(opts))
    W.combo_row(g2, "Switch layouts with", OptKey("grp:"),
                [("", "No shortcut"), ("grp:alt_shift_toggle", "Alt+Shift"),
                 ("grp:ctrl_shift_toggle", "Ctrl+Shift"), ("grp:win_space_toggle", "Win+Space"),
                 ("grp:caps_toggle", "Caps Lock")])
    W.combo_row(g2, "Caps Lock key", OptKey("caps:"),
                [("", "Caps Lock"), ("caps:escape", "Escape"), ("caps:ctrl_modifier", "Ctrl"),
                 ("caps:backspace", "Backspace"), ("caps:none", "Disabled")])
    W.combo_row(g2, "Compose key", OptKey("compose:"),
                [("", "None"), ("compose:ralt", "Right Alt"), ("compose:rctrl", "Right Ctrl"),
                 ("compose:menu", "Menu"), ("compose:caps", "Caps Lock")])
    W.scale_row(g2, "Repeat delay", IniKey("input/kb_repeat_delay", int, 600 if is_labwc() else 400), 150, 1000, 10,
                fmt=lambda v: f"{int(v)} ms")
    W.scale_row(g2, "Repeat rate", IniKey("input/kb_repeat_rate", int, 25 if is_labwc() else 40), 5, 80, 1,
                fmt=lambda v: f"{int(v)}/s")
    W.switch_row(g2, "Num Lock on at sign-in", IniKey("input/kb_numlock_default_state", bool, False),
                 subtitle="Applies to newly recognized keyboards" if is_labwc() else None)
    test = W.row(Adw.EntryRow, "Type here to test")
    g2.add(test)
    if is_labwc():
        touch = W.group(p, "Touch keyboard")
        W.switch_row(touch, "Show the touch keyboard when tapping a text field",
                     ConfigKey("touch_keyboard.show_on_tap"),
                     subtitle="With a finger or a pen. The taskbar button and Win+Ctrl+O always open it")
    g3 = W.group(p, "Shortcuts")
    W.nav_row(g3, "Keyboard shortcuts", "View and customize keyboard shortcuts", None,
              lambda: p.get_root().push("shortcuts"))
    return p
