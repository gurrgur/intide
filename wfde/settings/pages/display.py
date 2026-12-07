"""Display settings: arrangement, resolution, refresh rate, scale,
orientation, adaptive sync. Previewed through verified native output IPC;
persisted only after confirmation. Labwc uses an independent rollback watchdog;
Wayfire uses compositor-owned rollback."""

import json
import math
import shutil
import subprocess

from gi.repository import Adw, Gdk, GLib, Gtk

from wfde.common.ini import WayfireIni, is_labwc
from wfde.common.ipc import IPCError, Wayfire
from wfde.settings import widgets as W

# 133% and 167% are exact in the fractional-scale protocol (1/120 steps) and
# divide common resolutions evenly (e.g. 3840x2160 -> 2880x1620 and 2304x1296).
SCALES = [1.0, 1.25, 4 / 3, 1.5, 5 / 3, 1.75, 2.0, 2.25, 2.5, 2.75, 3.0]


def scale_text(scale):
    """INI value for a scale. Round down: wlroots truncates the logical size, so
    5/3 written as 1.666667 would make a 3840 px wide display 2303 px wide."""
    return f"{math.floor(scale * 1e6 + 1e-9) / 1e6:.6f}"


def scale_is_sharp(scale, width, height):
    """Whether apps render 1:1 at this scale: a 1/120 step (what the
    fractional-scale protocol can tell clients) that divides the mode into a
    whole-number logical size. Others are resampled and look slightly soft."""
    steps = round(scale * 120)
    return (abs(steps - scale * 120) < 1e-6 and width > 0 and height > 0
            and width * 120 % steps == 0 and height * 120 % steps == 0)


def scale_labels(width, height):
    return [f"{round(s * 100)}%" + ("" if scale_is_sharp(s, width, height) else " (may look blurry)")
            for s in SCALES]
TRANSFORMS = [("normal", "Landscape"), ("90", "Portrait"), ("180", "Landscape (flipped)"),
              ("270", "Portrait (flipped)"), ("flipped", "Landscape (mirrored)"),
              ("flipped-90", "Portrait (mirrored)"), ("flipped-180", "Landscape (mirrored, inverted)"),
              ("flipped-270", "Portrait (mirrored, inverted)")]


class Output:
    def __init__(self, d):
        self.name = d["name"]
        self.description = d.get("description") or d["name"]
        self.make = d.get("make") or ""
        self.model = d.get("model") or ""
        self.enabled = d.get("enabled", True)
        self.modes = d.get("modes", [])
        cur = next((m for m in self.modes if m.get("current")), None) or (self.modes[0] if self.modes else
                                                                          {"width": 1920, "height": 1080,
                                                                           "refresh": 60.0})
        self.width, self.height = cur["width"], cur["height"]
        self.refresh = round(cur.get("refresh", 60.0), 3)
        pos = d.get("position") or {"x": 0, "y": 0}
        self.x, self.y = pos.get("x", 0), pos.get("y", 0)
        self.scale = float(d.get("scale") or 1.0)
        self.transform = str(d.get("transform") or "normal")
        self.vrr = bool(d.get("adaptive_sync"))
        self.vrr_available = d.get("vrr_available", True)
        self.hdr = bool(d.get("hdr"))
        self.hdr_available = bool(d.get("hdr_available", False))
        self.physical = d.get("physical_size") or {}

    @property
    def title(self):
        if self.builtin:
            return "Built-in display"
        name = " ".join(x for x in (self.make, self.model) if x and x != "Unknown")
        return name or self.name

    @property
    def builtin(self):
        return self.name.startswith(("eDP", "LVDS", "DSI"))

    def logical_size(self):
        w, h = self.width, self.height
        if self.transform in ("90", "270", "flipped-90", "flipped-270"):
            w, h = h, w
        return w / self.scale, h / self.scale

    def resolutions(self):
        seen = []
        for m in sorted(self.modes, key=lambda m: (-m["width"] * m["height"], -m["width"])):
            r = (m["width"], m["height"])
            if r not in seen:
                seen.append(r)
        return seen

    def rates(self, w, h):
        return sorted({round(m["refresh"], 3) for m in self.modes if (m["width"], m["height"]) == (w, h)},
                      reverse=True)

    def preferred(self):
        return next(((m["width"], m["height"]) for m in self.modes if m.get("preferred")), None)

    def snapshot(self):
        return (self.enabled, self.width, self.height, self.refresh, self.x, self.y, self.scale,
                self.transform, self.vrr, self.hdr)

    def restore(self, snap):
        (self.enabled, self.width, self.height, self.refresh, self.x, self.y, self.scale,
         self.transform, self.vrr, self.hdr) = snap


def read_outputs():
    if is_labwc():
        from wfde.common.display_backend import query
        try:
            return [Output(d) for d in query()]
        except (IPCError, OSError, ValueError, KeyError, TypeError):
            return None
    client = Wayfire(timeout=5)
    try:
        reply = client.call("wfde/list-outputs", retry=False)
        if not isinstance(reply, dict) or reply.get("result") != "ok" or not isinstance(reply.get("outputs"), list):
            raise IPCError("Invalid native output list")
        return [Output(d) for d in reply["outputs"]]
    except (IPCError, OSError, ValueError, KeyError, TypeError):
        pass  # Older plugins can still enumerate through output-management.
    finally:
        client.close()
    if not shutil.which("wlr-randr"):
        return None
    try:
        out = subprocess.run(["wlr-randr", "--json"], capture_output=True, text=True, timeout=5, check=True).stdout
        return [Output(d) for d in json.loads(out)]
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError):
        return None


def write_outputs(outputs, ini=None):
    if is_labwc():
        raise NotImplementedError("Use LabwcPreview to persist confirmed labwc output profiles")
    ini = ini if ini is not None else WayfireIni()
    for o in outputs:
        sec = f"output:{o.name}"
        if not o.enabled:
            ini.set(sec, "mode", "off")
            continue
        rate = f"@{int(round(o.refresh * 1000))}" if o.refresh > 0 else ""
        ini.set(sec, "mode", f"{o.width}x{o.height}{rate}")
        ini.set(sec, "position", f"{int(o.x)},{int(o.y)}")
        ini.set(sec, "scale", scale_text(o.scale))
        ini.set(sec, "transform", o.transform)
        ini.set(sec, "vrr", "true" if o.vrr else "false")
        ini.set(sec, "hdr", "true" if o.hdr else "false")
        # HDR is applied to a 10-bit render format (Wayfire option `depth`).
        if o.hdr:
            ini.set(sec, "depth", "10")
        else:
            ini.remove(sec, "depth")
    ini.save()


def output_request(o):
    transforms = ["normal", "90", "180", "270", "flipped", "flipped-90", "flipped-180", "flipped-270"]
    return dict(name=o.name, enabled=o.enabled, width=o.width, height=o.height,
                refresh=int(round(o.refresh * 1000)), x=int(o.x), y=int(o.y), scale=o.scale,
                transform=transforms.index(o.transform), vrr=o.vrr, hdr=o.hdr)


class DisplayPreview:
    """Wayfire compositor-owned transaction; labwc uses its separate watchdog backend."""

    def __init__(self, outputs, profile_outputs=None):
        if is_labwc():
            raise NotImplementedError("Use LabwcPreview for watchdog-managed labwc display previews")
        self.outputs = outputs
        self.profile_outputs = profile_outputs if profile_outputs is not None else outputs
        self.ipc = Wayfire(timeout=5)
        self.ini = None
        self.original_options = None

    def call(self, action):
        data = {"action": action}
        if action == "apply":
            data["outputs"] = [output_request(o) for o in self.outputs]
        try:
            reply = self.ipc.call("wfde/configure-outputs", data, retry=False)
        except IPCError as error:
            if "method" in str(error).lower():
                raise IPCError("Display control needs the updated wfde plugin. Install it and start a new session.") from error
            raise
        if not isinstance(reply, dict) or reply.get("result") != "ok":
            raise IPCError("Invalid display-control reply")

    def persist(self):
        self.call("check")
        self.ini = WayfireIni()
        # Unlike the generic editor, display persistence must not hide read errors.
        with open(self.ini.path) as config:
            self.ini.lines = config.read().splitlines()
        self.original_options = {
            f"output:{o.name}": {key: self.ini.get(f"output:{o.name}", key)
                                for key in ("mode", "position", "scale", "transform", "vrr", "hdr",
                                            "depth")}
            for o in self.outputs}
        original_lines = self.ini.lines[:]
        try:
            write_outputs(self.outputs, self.ini)
        except OSError as error:
            self.ini.lines = original_lines
            try:
                self.ini.save()
            except OSError as restore_error:
                raise OSError(f"Could not save display config: {error}; could not restore file: {restore_error}") from error
            raise

    def save_profile(self):
        from wfde.common.display_profiles import save
        save([output_request(o) for o in self.profile_outputs])

    def revert(self):
        errors = []
        if self.original_options is not None:
            try:
                with open(self.ini.path) as config:
                    self.ini.lines = config.read().splitlines()
                for section, options in self.original_options.items():
                    for key, value in options.items():
                        if value is None:
                            self.ini.remove(section, key)
                        else:
                            self.ini.set(section, key, value)
                self.ini.save()
            except OSError as error:
                errors.append(f"Could not restore display config: {error}")
        try:
            self.call("revert")
        except (IPCError, OSError) as error:
            errors.append(f"Could not verify display rollback: {error}")
        if errors:
            raise IPCError("; ".join(errors))

    def close(self):
        self.ipc.close()


class Arrangement(Gtk.DrawingArea):
    """Drag monitors to arrange them; they snap to each other's edges."""

    def __init__(self, page):
        super().__init__()
        self.page = page
        self.add_css_class("display-arrangement")
        self.set_content_height(220)
        self.set_hexpand(True)
        self.set_draw_func(self._draw)
        self._drag = None
        drag = Gtk.GestureDrag()
        drag.connect("drag-begin", self._begin)
        drag.connect("drag-update", self._update)
        drag.connect("drag-end", self._end)
        self.add_controller(drag)

    def _layout(self):
        outs = [o for o in self.page.outputs if o.enabled]
        if not outs:
            return 1, 0, 0
        x0 = min(o.x for o in outs)
        y0 = min(o.y for o in outs)
        x1 = max(o.x + o.logical_size()[0] for o in outs)
        y1 = max(o.y + o.logical_size()[1] for o in outs)
        w, h = self.get_width(), self.get_height()
        s = min((w - 40) / max(1, x1 - x0), (h - 40) / max(1, y1 - y0))
        ox = (w - (x1 - x0) * s) / 2 - x0 * s
        oy = (h - (y1 - y0) * s) / 2 - y0 * s
        return s, ox, oy

    def _rect(self, o, layout):
        s, ox, oy = layout
        lw, lh = o.logical_size()
        return ox + o.x * s, oy + o.y * s, lw * s, lh * s

    def _draw(self, area, cr, w, h):
        layout = self._layout()
        fg = self.get_color()
        accent = Adw.StyleManager.get_default().get_accent_color_rgba()
        for i, o in enumerate(self.page.outputs):
            if not o.enabled:
                continue
            x, y, rw, rh = self._rect(o, layout)
            if self._drag and self._drag[0] is o:
                x += self._drag[3]
                y += self._drag[4]
            sel = o is self.page.selected
            r = 6
            cr.new_sub_path()
            cr.arc(x + rw - r, y + r, r, -math.pi / 2, 0)
            cr.arc(x + rw - r, y + rh - r, r, 0, math.pi / 2)
            cr.arc(x + r, y + rh - r, r, math.pi / 2, math.pi)
            cr.arc(x + r, y + r, r, math.pi, 3 * math.pi / 2)
            cr.close_path()
            if sel:
                cr.set_source_rgba(accent.red, accent.green, accent.blue, 0.85)
            else:
                cr.set_source_rgba(fg.red, fg.green, fg.blue, 0.18)
            cr.fill_preserve()
            cr.set_source_rgba(fg.red, fg.green, fg.blue, 0.5 if sel else 0.3)
            cr.set_line_width(1)
            cr.stroke()
            cr.set_source_rgba(1, 1, 1, 1) if sel else cr.set_source_rgba(fg.red, fg.green, fg.blue, 0.9)
            cr.select_font_face("Sans", 0, 1)
            cr.set_font_size(min(28, rh * 0.35))
            label = str(i + 1)
            ext = cr.text_extents(label)
            cr.move_to(x + rw / 2 - ext.width / 2 - ext.x_bearing, y + rh / 2 - ext.height / 2 - ext.y_bearing)
            cr.show_text(label)

    def _hit(self, x, y):
        layout = self._layout()
        for o in reversed(self.page.outputs):
            if not o.enabled:
                continue
            rx, ry, rw, rh = self._rect(o, layout)
            if rx <= x <= rx + rw and ry <= y <= ry + rh:
                return o
        return None

    def _begin(self, g, x, y):
        o = self._hit(x, y)
        if o is None:
            return
        self.page.select(o)
        self._drag = [o, x, y, 0, 0, self._layout()]

    def _update(self, g, dx, dy):
        if self._drag:
            self._drag[3], self._drag[4] = dx, dy
            self.queue_draw()

    def _end(self, g, dx, dy):
        if not self._drag:
            return
        o, _, _, _, _, layout = self._drag
        self._drag = None
        s = layout[0]
        if abs(dx) + abs(dy) < 3:
            self.queue_draw()
            return
        o.x += dx / s
        o.y += dy / s
        snap(o, [p for p in self.page.outputs if p is not o and p.enabled])
        normalize(self.page.outputs)
        self.page.mark_dirty()
        self.queue_draw()


def snap(o, others):
    """Attach @o to the closest edge of another output, without overlap."""
    if not others:
        o.x, o.y = 0, 0
        return
    w, h = o.logical_size()
    best = None
    for p in others:
        pw, ph = p.logical_size()
        cands = [
            (p.x + pw, o.y), (p.x - w, o.y),          # right / left of p
            (o.x, p.y + ph), (o.x, p.y - h),          # below / above p
        ]
        for cx, cy in cands:
            # keep some overlap along the shared edge
            if cx in (p.x + pw, p.x - w):
                cy = min(max(cy, p.y - h + 1), p.y + ph - 1)
                for edge in (p.y, p.y + ph - h):    # snap aligned edges
                    if abs(cy - edge) < 40:
                        cy = edge
            else:
                cx = min(max(cx, p.x - w + 1), p.x + pw - 1)
                for edge in (p.x, p.x + pw - w):
                    if abs(cx - edge) < 40:
                        cx = edge
            d = math.hypot(cx - o.x, cy - o.y)
            if best is None or d < best[0]:
                best = (d, cx, cy)
    o.x, o.y = round(best[1]), round(best[2])


def normalize(outputs):
    en = [o for o in outputs if o.enabled]
    if not en:
        return
    x0 = min(o.x for o in en)
    y0 = min(o.y for o in en)
    for o in en:
        o.x = int(round(o.x - x0))
        o.y = int(round(o.y - y0))


class DisplayPage(Adw.PreferencesPage):
    def __init__(self):
        super().__init__()
        self.outputs = read_outputs()
        self.selected = None
        self._saved = None
        self._busy = False
        self._pending = False
        if not self.outputs:
            g = W.group(self)
            g.add(W.row(Adw.ActionRow, "Can't read display information",
                                subtitle=("Native output-management helper is needed to list monitors."
                                          if is_labwc() else "The updated wfde plugin or wlr-randr is needed to list monitors.")))
            return
        if is_labwc():
            W.group(self, "Preview safety",
                    "A separate watchdog restores settings if Settings closes or confirmation expires. "
                    "Compositor crashes, watchdog termination or hardware rollback failures cannot be recovered automatically. "
                    "Other display managers must be stopped. "
                    "Confirmed layouts are saved for each connected display combination.")
        self._saved = [o.snapshot() for o in self.outputs]

        g = W.group(self, "Arrangement", "Drag displays to rearrange them. Select a display to change its settings.")
        self.arr = Arrangement(self)
        frame = Gtk.Box(margin_bottom=6)
        frame.append(self.arr)
        g.add(frame)
        btns = Gtk.Box(spacing=8, halign=Gtk.Align.END)
        self.apply_btn = Gtk.Button(label="Apply", sensitive=False)
        self.apply_btn.add_css_class("suggested-action")
        self.apply_btn.connect("clicked", lambda *_: self.apply())
        self.revert_btn = Gtk.Button(label="Revert", sensitive=False)
        self.revert_btn.connect("clicked", lambda *_: self.revert())
        btns.append(self.revert_btn)
        btns.append(self.apply_btn)
        g.set_header_suffix(btns)

        self.sel_group = W.group(self, "")
        self.chooser = W.row(Adw.ComboRow, "Display")
        self.chooser.set_model(Gtk.StringList.new([f"{i + 1}. {o.title}" for i, o in enumerate(self.outputs)]))
        self.chooser.connect("notify::selected", lambda r, _: self._busy or self.select(
            self.outputs[r.get_selected()]))
        self.sel_group.add(self.chooser)
        self.enabled = W.row(Adw.SwitchRow, "Use this display")
        self.enabled.connect("notify::active", lambda *_: self._set("enabled", self.enabled.get_active()))
        self.sel_group.add(self.enabled)

        sg = W.group(self, "Scale & layout")
        self.scale = W.row(Adw.ComboRow, "Scale", subtitle="Change the size of text, apps and other items")
        self.scale.set_model(Gtk.StringList.new(scale_labels(0, 0)))
        self.scale.connect("notify::selected", self._on_scale)
        sg.add(self.scale)
        self.res = W.row(Adw.ComboRow, "Display resolution")
        self.res.connect("notify::selected", self._on_res)
        sg.add(self.res)
        self.orient = W.row(Adw.ComboRow, "Display orientation")
        self.orient.set_model(Gtk.StringList.new([t for _, t in TRANSFORMS]))
        self.orient.connect("notify::selected", lambda r, _: self._busy or self._set(
            "transform", TRANSFORMS[r.get_selected()][0]))
        sg.add(self.orient)

        ag = W.group(self, "Advanced display")
        self.rate = W.row(Adw.ComboRow, "Refresh rate",
                                 subtitle="A higher rate gives smoother motion, but also uses more power")
        self.rate.connect("notify::selected", self._on_rate)
        ag.add(self.rate)
        self.vrr = W.row(Adw.SwitchRow, "Variable refresh rate",
                                 subtitle="Adaptive sync (FreeSync / G-Sync compatible) for games and video")
        self.vrr.connect("notify::active", lambda *_: self._set("vrr", self.vrr.get_active()))
        ag.add(self.vrr)
        if is_labwc():
            ag.add(vrr_mode_row(self))
            ag.add(tearing_mode_row(self))
        self.hdr = W.row(Adw.SwitchRow, "High dynamic range",
                         subtitle="10-bit output for HDR video; other apps are tone-mapped to it")
        self.hdr.connect("notify::active", lambda *_: self._set("hdr", self.hdr.get_active()))
        ag.add(self.hdr)
        self.info = W.row(Adw.ActionRow, "Display information")
        ag.add(self.info)

        from wfde.settings.pages import system
        system.night_light_group(self)
        self.select(next((o for o in self.outputs if o.enabled), self.outputs[0]))

    # ---- selection --------------------------------------------------------------

    def select(self, o):
        self.selected = o
        self._busy = True
        self.chooser.set_selected(self.outputs.index(o))
        self.chooser.set_visible(len(self.outputs) > 1)
        self.enabled.set_visible(len(self.outputs) > 1)
        self.enabled.set_active(o.enabled)
        self.sel_group.set_title(W.esc(f"{self.outputs.index(o) + 1}. {o.title}"))
        self.sel_group.set_description(W.esc(o.description) if o.description != o.title else None)
        self._fill_scales()
        self._res_list = o.resolutions()
        pref = o.preferred()
        labels = [f"{w} × {h}" + (" (Recommended)" if (w, h) == pref else "") for w, h in self._res_list]
        self.res.set_model(Gtk.StringList.new(labels))
        if (o.width, o.height) in self._res_list:
            self.res.set_selected(self._res_list.index((o.width, o.height)))
        self._fill_rates()
        self.orient.set_selected(next((i for i, (t, _) in enumerate(TRANSFORMS) if t == o.transform), 0))
        self.vrr.set_active(o.vrr)
        self.vrr.set_sensitive(o.vrr_available)
        if is_labwc():
            self.vrr.set_subtitle("Allow adaptive sync (FreeSync / G-Sync compatible); "
                                  "hardware support is checked when applying" if o.vrr_available else
                                  "Compositor does not expose adaptive-sync control")
        else:
            self.vrr.set_subtitle("Hardware support is checked when applying" if o.vrr_available else
                                  "Adaptive sync is unavailable on this display")
        self.hdr.set_active(o.hdr)
        self.hdr.set_sensitive(o.hdr_available)
        self.hdr.set_subtitle("10-bit output for HDR video; other apps are tone-mapped to it"
                              if o.hdr_available else
                              "This display or renderer has no HDR (BT.2020/PQ) support")
        phys = o.physical
        size = ""
        if phys.get("width") and phys.get("height"):
            diag = math.hypot(phys["width"], phys["height"]) / 25.4
            size = f' · {diag:.1f}"'
        self.info.set_subtitle(f"{o.name} · {o.width}×{o.height} @ {o.refresh:.2f} Hz{size}")
        self._busy = False
        if hasattr(self, "arr"):
            self.arr.queue_draw()

    def _fill_scales(self):
        """Scale choices for the selected mode; marks the ones that blur apps."""
        o = self.selected
        busy, self._busy = self._busy, True
        self.scale.set_model(Gtk.StringList.new(scale_labels(o.width, o.height)))
        self.scale.set_selected(min(range(len(SCALES)), key=lambda i: abs(SCALES[i] - o.scale)))
        self._busy = busy

    def _fill_rates(self):
        o = self.selected
        self._rates = o.rates(o.width, o.height) or [o.refresh]
        self.rate.set_model(Gtk.StringList.new([f"{r:.2f} Hz" for r in self._rates]))
        best = min(range(len(self._rates)), key=lambda i: abs(self._rates[i] - o.refresh))
        self.rate.set_selected(best)

    def _set(self, attr, value):
        if self._busy or self.selected is None:
            return
        setattr(self.selected, attr, value)
        if attr in ("transform", "enabled"):
            snap_all(self.outputs)
        self.mark_dirty()
        self.arr.queue_draw()

    def _on_scale(self, row, _):
        if self._busy:
            return
        self._set("scale", SCALES[row.get_selected()])
        snap_all(self.outputs)

    def _on_res(self, row, _):
        if self._busy:
            return
        i = row.get_selected()
        if 0 <= i < len(self._res_list):
            o = self.selected
            o.width, o.height = self._res_list[i]
            rates = o.rates(o.width, o.height)
            o.refresh = min(rates, key=lambda r: abs(r - o.refresh)) if rates else o.refresh
            self._busy = True
            self._fill_rates()
            self._fill_scales()
            self._busy = False
            self.mark_dirty()
            self.arr.queue_draw()

    def _on_rate(self, row, _):
        if self._busy:
            return
        i = row.get_selected()
        if 0 <= i < len(self._rates):
            self._set("refresh", self._rates[i])

    # ---- apply / revert ------------------------------------------------------------

    def mark_dirty(self):
        dirty = [o.snapshot() for o in self.outputs] != self._saved
        self.apply_btn.set_sensitive(dirty)
        self.revert_btn.set_sensitive(dirty)

    def revert(self):
        for o, snap_ in zip(self.outputs, self._saved):
            o.restore(snap_)
        self.select(self.selected)
        self.mark_dirty()

    def apply(self):
        if self._pending:
            return
        if not any(o.enabled for o in self.outputs):
            W.toast(self, "At least one display has to stay on")
            return
        current = read_outputs()
        if current is None or {o.name: o.snapshot() for o in current} != dict(zip(
                [o.name for o in self.outputs], self._saved)):
            self._error("Displays changed or could not be read. Reopen Display settings before applying.")
            return
        changed = [o for o, saved in zip(self.outputs, self._saved) if o.snapshot() != saved]
        if not changed:
            return
        preview = None
        try:
            if is_labwc():
                from wfde.common.display_backend import LabwcPreview
                preview = LabwcPreview(self.outputs, [output_request(o) for o in current])
            else:
                preview = DisplayPreview(changed, self.outputs)
            preview.call("apply")
        except (IPCError, OSError, ValueError) as error:
            if preview is not None:
                preview.close()
            self._error(str(error))
            return
        self._pending = True
        self.set_sensitive(False)
        self._confirm(preview)

    def _error(self, message):
        dialog = Adw.AlertDialog(heading="Couldn't apply display settings", body=message)
        dialog.add_response("close", "Close")
        dialog.present(self)

    def _finish_preview(self, preview, keep=False, error=None):
        try:
            if keep:
                preview.call("keep")
                self._saved = [o.snapshot() for o in self.outputs]
                try:
                    if hasattr(preview, "save_profile"):
                        preview.save_profile()
                except (OSError, ValueError, KeyError, TypeError) as failure:
                    # Hardware is already confirmed; do not attempt an impossible rollback.
                    self._error(f"Display settings kept, but the layout profile could not be saved: {failure}")
            else:
                preview.revert()
                self.revert()
                GLib.timeout_add(600, self._verify_rollback)
        except (IPCError, OSError) as failure:
            error = f"{error}\n{failure}" if error else str(failure)
            if keep:
                return self._finish_preview(preview, error=error)
        finally:
            if not keep or error is None:
                preview.close()
                self._pending = False
                self.set_sensitive(True)
                self.mark_dirty()
        if error:
            self._error(error)
        return False

    def _verify_rollback(self):
        if self._pending:
            return False
        current = read_outputs()
        if current is None or {o.name: o.snapshot() for o in current} != dict(zip(
                [o.name for o in self.outputs], self._saved)):
            self._error("Previous display settings could not be verified after rollback. Reopen Display settings to inspect the current state.")
        return False

    def _confirm(self, preview):
        secs = [15]
        d = Adw.AlertDialog(heading="Keep these display settings?",
                            body=f"Reverting to previous display settings in {secs[0]} seconds.")
        d.add_response("revert", "Revert")
        d.add_response("keep", "Keep changes")
        d.set_response_appearance("keep", Adw.ResponseAppearance.SUGGESTED)
        d.set_default_response("revert")
        d.set_close_response("revert")

        def tick():
            secs[0] -= 1
            if secs[0] <= 0:
                d.close()
                return False
            d.set_body(f"Reverting to previous display settings in {secs[0]} seconds.")
            return True
        src = GLib.timeout_add_seconds(1, tick)

        def response(dlg, r):
            GLib.source_remove(src) if secs[0] > 0 else None
            if r == "keep":
                try:
                    preview.persist()
                except (IPCError, OSError) as error:
                    self._finish_preview(preview, error=str(error))
                    return
                # Let the config reload finish before accepting the hardware state.
                GLib.timeout_add(600, lambda: self._finish_preview(preview, keep=True))
            else:
                self._finish_preview(preview)
        d.connect("response", response)
        # Present after Wayfire applied the change (the window may move or rescale).
        GLib.timeout_add(600, lambda: (d.present(self), False)[1])


def snap_all(outputs):
    """Re-attach outputs after a size change so they don't overlap or float."""
    en = [o for o in outputs if o.enabled]
    if len(en) < 2:
        normalize(outputs)
        return
    en.sort(key=lambda o: (o.x, o.y))
    placed = [en[0]]
    for o in en[1:]:
        snap(o, placed)
        placed.append(o)
    normalize(outputs)


VRR_MODES = (("fullscreen", "Only in fullscreen"), ("always", "Always"))


def vrr_mode_row(page):
    """When displays that allow VRR use it; one labwc setting for all displays."""
    from wfde.common.labwc_config import LabwcConfig
    row = W.row(Adw.ComboRow, "Use variable refresh rate",
                subtitle="For every display that allows it. Always can make the desktop "
                         "stutter or flicker and turns off WFDE's frame pacing.")
    row.set_model(Gtk.StringList.new([label for _, label in VRR_MODES]))
    try:
        mode = LabwcConfig().get("display", "vrr_mode") or "fullscreen"
    except (OSError, ValueError):
        row.set_sensitive(False)
        return row
    row.set_selected(next((i for i, (m, _) in enumerate(VRR_MODES) if m == mode), 0))

    def changed(*_):
        try:
            config = LabwcConfig()
            config.set("display", "vrr_mode", VRR_MODES[row.get_selected()][0])
            config.save()
        except (OSError, ValueError) as error:
            W.toast(page, str(error))
    row.connect("notify::selected", changed)
    return row


# labwc's <core><allowTearing> values as they are.
TEARING_MODES = (("no", "No"), ("yes", "Yes"), ("fullscreen", "Fullscreen"),
                 ("fullscreenForced", "Fullscreen (forced)"))


def tearing_mode_row(page):
    """When the active window may tear; one labwc setting for all displays,
    with per-app overrides in App rules."""
    from wfde.common.labwc_config import LabwcConfig
    row = W.row(Adw.ComboRow, "Allow tearing",
                subtitle="Less input lag, visible tear lines. Yes: when the active app asks. "
                         "Fullscreen: when it asks in fullscreen. Forced: every fullscreen app. "
                         "App rules can override it per app.")
    row.set_model(Gtk.StringList.new([label for _, label in TEARING_MODES]))
    try:
        mode = LabwcConfig().get("display", "tearing_mode") or "no"
    except (OSError, ValueError):
        row.set_sensitive(False)
        return row
    row.set_selected(next((i for i, (m, _) in enumerate(TEARING_MODES) if m == mode), 0))

    def changed(*_):
        try:
            config = LabwcConfig()
            config.set("display", "tearing_mode", TEARING_MODES[row.get_selected()][0])
            config.save()
        except (OSError, ValueError) as error:
            W.toast(page, str(error))
    row.connect("notify::selected", changed)
    return row


def build():
    return DisplayPage()
