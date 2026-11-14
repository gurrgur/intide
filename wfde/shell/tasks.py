"""Taskbar window buttons: pinned apps and running windows, grouped by app."""

import math
import weakref
import gi

gi.require_version("Adw", "1")
from gi.repository import Adw, Gdk, Gio, GLib, GObject, Gtk, Pango

from wfde.common.apps import Apps, icon_for, launch
from wfde.common.config import Config
from wfde.shell.surface import clear
from wfde.shell.windows import WindowTracker
from wfde.shell.previews import PreviewManager


class Group:
    """One app on the taskbar: maybe pinned, with 0..n windows."""

    def __init__(self, key, app_info, app_id=None):
        self.key = key
        self.app_info = app_info
        self.app_id = app_id
        self.windows = []

    @property
    def name(self):
        if self.app_info:
            return self.app_info.get_display_name()
        return self.app_id or "Application"

    @property
    def desktop_id(self):
        return self.app_info.get_id() if self.app_info else None


class TaskButton(Gtk.Widget):
    """Icon (+ optional label) with the Windows 11 running/active pill."""

    __gtype_name__ = "WfdeTaskButton"

    def __init__(self, tasklist, group):
        super().__init__()
        self.tasklist = tasklist
        self.group = group
        self.set_layout_manager(Gtk.BinLayout())
        self.add_css_class("task")
        self.set_focusable(True)

        self.overlay = Gtk.Overlay()
        self.overlay.set_parent(self)
        self.box = Gtk.Box(spacing=8, halign=Gtk.Align.CENTER, valign=Gtk.Align.CENTER)
        self.box.add_css_class("task-content")
        self.icon = Gtk.Image(pixel_size=24)
        self.label = Gtk.Label(ellipsize=Pango.EllipsizeMode.END, xalign=0, max_width_chars=18,
                               width_chars=14)
        self.label.add_css_class("task-label")
        self.box.append(self.icon)
        self.box.append(self.label)
        self.overlay.set_child(self.box)
        self.pill = Gtk.Box(halign=Gtk.Align.CENTER, valign=Gtk.Align.END)
        self.pill.add_css_class("pill")
        self.overlay.add_overlay(self.pill)
        self.count = Gtk.Label(halign=Gtk.Align.END, valign=Gtk.Align.START)
        self.count.add_css_class("task-count")
        self.overlay.add_overlay(self.count)

        click = Gtk.GestureClick(button=0)
        click.connect("released", self._on_click)
        self.add_controller(click)
        motion = Gtk.EventControllerMotion()
        motion.connect("enter", self._preview_enter)
        motion.connect("leave", self._preview_leave)
        self.connect("unmap", lambda *_: GLib.idle_add(self._cancel_unmapped_preview))
        self.add_controller(motion)
        self.set_has_tooltip(True)
        self.connect("query-tooltip", self._on_tooltip)

        drag = Gtk.DragSource(actions=Gdk.DragAction.MOVE)
        drag.connect("prepare", self._drag_prepare)
        drag.connect("drag-begin", lambda src, d: src.set_icon(
            Gtk.IconTheme.get_for_display(self.get_display()).lookup_by_gicon(
                icon_for(group.app_info, group.app_id), 32, self.get_scale_factor(), Gtk.TextDirection.NONE, 0), 16, 16))
        self.add_controller(drag)
        drop = Gtk.DropTarget.new(GObject.TYPE_STRING, Gdk.DragAction.MOVE)
        drop.connect("drop", self._on_drop)
        self.add_controller(drop)
        self.update()

    def _preview_enter(self, *_):
        self.add_css_class("hover")
        PreviewManager.get().enter(self)

    def _preview_leave(self, *_):
        self.remove_css_class("hover")
        if PreviewManager._instance:
            PreviewManager._instance.leave(self)

    def _cancel_unmapped_preview(self):
        if not self.get_mapped():
            self._cancel_preview()
        return False

    def _cancel_preview(self):
        if PreviewManager._instance:
            PreviewManager._instance.cancel(self)

    def do_dispose(self):
        self._cancel_preview()
        self.overlay.unparent()
        Gtk.Widget.do_dispose(self)

    # ---- state -------------------------------------------------------

    def update(self, show_label=None):
        g = self.group
        self.icon.set_from_gicon(icon_for(g.app_info, g.app_id))
        wins = g.windows
        show_label = self.tasklist.show_labels if show_label is None else show_label
        self.label.set_visible(show_label and bool(wins))
        if wins:
            w = self._main_window()
            self.label.set_text(w.title or g.name)
        self.update_property([Gtk.AccessibleProperty.LABEL],
                             [f"{g.name} — {len(wins)} windows" if len(wins) > 1
                              else (wins[0].title or g.name) if wins else g.name])
        running = bool(wins)
        active = any(w.activated and not w.minimized for w in wins)
        for cls, on in (("running", running), ("active", active), ("multiple", len(wins) > 1),
                        ("labeled", self.label.get_visible())):
            (self.add_css_class if on else self.remove_css_class)(cls)
        self.count.set_visible(False)

    def _main_window(self):
        wins = self.group.windows
        act = [w for w in wins if w.activated]
        return act[0] if act else max(wins, key=lambda w: w.focus_ts or 0)

    def _on_tooltip(self, widget, x, y, kb, tooltip):
        g = self.group
        if not g.windows:
            tooltip.set_text(g.name)
        elif len(g.windows) == 1:
            if not kb:
                return False
            tooltip.set_text(g.windows[0].title or g.name)
        else:
            if not kb:
                return False
            tooltip.set_text(f"{g.name} — {len(g.windows)} windows")
        return True

    # ---- input -------------------------------------------------------

    def _on_click(self, gesture, n, x, y):
        button = gesture.get_current_button()
        state = gesture.get_current_event_state()
        g = self.group
        running_click = button == 1 and bool(g.windows) and not state & Gdk.ModifierType.SHIFT_MASK
        if PreviewManager._instance and not running_click:
            PreviewManager._instance.cancel()
        tracker = WindowTracker.get()
        if button == 1:
            if not g.windows or state & Gdk.ModifierType.SHIFT_MASK:
                self._launch()
            elif len(g.windows) == 1:
                tracker.toggle(g.windows[0])
            else:
                # Focus timestamps reorder MRU lists; window identity gives a stable ring.
                wins = sorted(g.windows, key=lambda w: w.id)
                active = next((w for w in wins if w.activated and not w.minimized), None)
                chosen = (wins[(wins.index(active) + 1) % len(wins)] if active
                          else max(wins, key=lambda w: w.focus_ts or 0))
                tracker.activate(chosen)
        elif button == 2:
            self._launch()
        elif button == 3:
            self.tasklist.show_context_menu(self)

    def _launch(self):
        g = self.group
        if g.app_info:
            self.add_css_class("launching")
            GLib.timeout_add(600, lambda: (self.remove_css_class("launching"), False)[1])
            launch(g.app_info)

    def _drag_prepare(self, src, x, y):
        self._cancel_preview()
        if self.group.desktop_id and self.group.key in self.tasklist.pinned_keys():
            return Gdk.ContentProvider.new_for_value(self.group.desktop_id)
        return None

    def _on_drop(self, target, value, x, y):
        self.tasklist.move_pinned(value, self.group.desktop_id)
        return True


class TaskList(Gtk.Box):
    """The middle part of the taskbar."""

    instances = weakref.WeakSet()

    def __init__(self, taskbar):
        super().__init__(spacing=0)
        self.instances.add(self)
        self.add_css_class("tasklist")
        self.taskbar = taskbar
        self.cfg = Config.get()
        self.apps = Apps.get()
        self.tracker = WindowTracker.get()
        self.buttons = {}
        self.groups = []
        self.show_labels = self.cfg["taskbar.combine"] == "never"
        self._hint_id = 0
        self._popover = None
        self.tracker.connect("changed", lambda *_: self.rebuild())
        self.apps.connect("changed", lambda *_: self.rebuild())
        self.cfg.connect("changed", self._on_config)
        self.rebuild()

    def _on_config(self, cfg, key):
        if key in ("pinned", "taskbar.combine", "taskbar.buttons_on", "taskbar.current_workspace_only"):
            self.show_labels = self.cfg["taskbar.combine"] == "never"
            self.rebuild()

    def pinned_keys(self):
        return [p for p in self.cfg["pinned"]]

    # ---- model -------------------------------------------------------

    def _visible_windows(self):
        own = self.cfg["taskbar.buttons_on"] == "own"
        cur_ws = self.cfg["taskbar.current_workspace_only"]
        out = []
        for w in sorted(self.tracker.windows.values(), key=lambda w: w.order):
            if own and not self.tracker.on_output(w, self.taskbar.connector):
                continue
            if cur_ws and not self.tracker.on_current_workspace(w):
                continue
            out.append(w)
        return out

    def _build_groups(self):
        groups = {}
        order = []
        for did in self.cfg["pinned"]:
            a = self.apps.lookup(did)
            if a is None or did in groups:
                continue
            groups[did] = Group(did, a)
            order.append(did)
        for w in self._visible_windows():
            a = self.apps.for_app_id(w.app_id)
            key = a.get_id() if a else f"appid:{w.app_id or w.id}"
            g = groups.get(key)
            if g is None:
                g = groups[key] = Group(key, a, w.app_id)
                order.append(key)
            g.app_id = g.app_id or w.app_id
            g.windows.append(w)
        return [groups[k] for k in order]

    def rebuild(self):
        self.groups = self._build_groups()
        combine = self.cfg["taskbar.combine"]
        # "never combine": one button per window, with labels.
        items = []
        for g in self.groups:
            if combine == "never" and len(g.windows) > 1:
                for w in g.windows:
                    sub = Group(f"{g.key}#{w.id}", g.app_info, g.app_id)
                    sub.windows = [w]
                    items.append(sub)
            else:
                items.append(g)
        keys = [g.key for g in items]
        # reuse buttons
        for key in list(self.buttons):
            if key not in keys:
                self.remove(self.buttons.pop(key))
        prev = None
        for g in items:
            b = self.buttons.get(g.key)
            if b is None:
                b = self.buttons[g.key] = TaskButton(self, g)
                self.insert_child_after(b, prev)
            else:
                b.group = g
                if b.get_prev_sibling() is not prev:
                    self.reorder_child_after(b, prev)
                b.update()
            prev = b
        self._check_preview()
        self.schedule_hints()

    # ---- minimize targets ----------------------------------------------

    def schedule_hints(self):
        if self.tracker.ipc.supports("minimize-hints") and not self._hint_id:
            self._hint_id = GLib.timeout_add(120, self._send_hints)

    def _send_hints(self):
        self._hint_id = 0
        win = self.get_root()
        mon = self.taskbar.monitor
        if win is None or mon is None:
            return False
        geo = mon.get_geometry()
        surface_h = win.get_height()
        oy = geo.height - surface_h
        hints = []
        for b in self.buttons.values():
            ok, r = b.compute_bounds(win)
            if not ok:
                continue
            for w in b.group.windows:
                if self.cfg["taskbar.buttons_on"] == "all" and not self.tracker.on_output(w, self.taskbar.connector):
                    continue
                hints.append({"id": w.id, "x": math.floor(r.origin.x), "y": math.floor(oy + r.origin.y),
                              "width": math.ceil(r.size.width), "height": math.ceil(r.size.height)})
        self.tracker.set_hints(hints)
        if PreviewManager._instance:
            PreviewManager._instance.reconcile()
        return False

    def preview_data(self, button):
        win = self.get_root()
        mon = self.taskbar.monitor
        if win is None or mon is None:
            return None
        ok, r = button.compute_bounds(win)
        if not ok:
            return None
        return {"output": self.taskbar.connector,
                "dark": Adw.StyleManager.get_default().get_dark(),
                "animations": self.get_settings().get_property("gtk-enable-animations"),
                "font": self.get_settings().get_property("gtk-font-name"),
                "ids": sorted(w.id for w in button.group.windows),
                "tasks": self._running_anchors(),
                "anchor": {"x": math.floor(r.origin.x),
                           "y": math.floor(mon.get_geometry().height - win.get_height() + r.origin.y),
                           "width": math.ceil(r.size.width), "height": math.ceil(r.size.height)}}

    @classmethod
    def _running_anchors(cls):
        anchors = []
        for tasklist in cls.instances:
            win, mon = tasklist.get_root(), tasklist.taskbar.monitor
            if win is None or mon is None or not tasklist.get_mapped():
                continue
            for button in tasklist.buttons.values():
                if not button.group.windows or not button.get_mapped():
                    continue
                ok, r = button.compute_bounds(win)
                if ok:
                    anchors.append({"output": tasklist.taskbar.connector,
                                    "x": math.floor(r.origin.x),
                                    "y": math.floor(mon.get_geometry().height - win.get_height() + r.origin.y),
                                    "width": math.ceil(r.size.width), "height": math.ceil(r.size.height)})
        return sorted(anchors, key=lambda a: (a["output"], a["x"], a["y"]))

    def _check_preview(self):
        previews = PreviewManager._instance
        if previews and previews.button:
            if previews.button.tasklist is self and previews.button not in self.buttons.values():
                previews.cancel()
            else:
                previews.reconcile()

    def do_size_allocate(self, w, h, baseline):
        Gtk.Box.do_size_allocate(self, w, h, baseline)
        self._check_preview()
        self.schedule_hints()

    # ---- pin management -------------------------------------------------

    def is_pinned(self, desktop_id):
        return desktop_id in self.cfg["pinned"]

    def pin(self, desktop_id, on=True):
        pinned = [p for p in self.cfg["pinned"] if p != desktop_id]
        if on:
            pinned.append(desktop_id)
        self.cfg.set("pinned", pinned)

    def move_pinned(self, desktop_id, before_id):
        pinned = list(self.cfg["pinned"])
        if desktop_id not in pinned or before_id not in pinned or desktop_id == before_id:
            return
        pinned.remove(desktop_id)
        pinned.insert(pinned.index(before_id), desktop_id)
        self.cfg.set("pinned", pinned)

    # ---- popovers ---------------------------------------------------------

    def _popover_for(self, button, child):
        if PreviewManager._instance:
            PreviewManager._instance.cancel()
        if self._popover is not None:
            PreviewManager.popovers.discard(self._popover)
            self._popover.popdown()
            self._popover.unparent()
        pop = Gtk.Popover(has_arrow=False, position=Gtk.PositionType.TOP)
        pop.add_css_class("wfde-menu")
        pop.set_offset(0, -6)
        pop.set_child(child)
        pop.set_parent(button)
        pop.connect("closed", lambda p: GLib.idle_add(self._drop_popover, p))
        pop.connect("unmap", lambda p: PreviewManager.popovers.discard(p))
        self._popover = pop
        PreviewManager.popovers.add(pop)
        pop.popup()
        return pop

    def _drop_popover(self, pop):
        PreviewManager.popovers.discard(pop)
        if self._popover is pop:
            self._popover = None
        if pop.get_parent() is not None:
            pop.unparent()
        return False

    def show_context_menu(self, button):
        """Jump list: launch, pin/unpin, close."""
        g = button.group
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
        box.add_css_class("context-menu")
        pop_ref = []

        def item(icon, text, cb):
            b = Gtk.Button()
            b.add_css_class("flat")
            b.add_css_class("menu-item")
            r = Gtk.Box(spacing=12)
            if isinstance(icon, Gio.Icon):
                r.append(Gtk.Image(gicon=icon, pixel_size=16))
            else:
                r.append(Gtk.Image(icon_name=icon or "", pixel_size=16))
            r.append(Gtk.Label(label=text, xalign=0, hexpand=True))
            b.set_child(r)
            b.connect("clicked", lambda *_: (pop_ref[0].popdown(), cb()))
            box.append(b)

        a = g.app_info
        if a:
            actions = a.list_actions()
            if actions:
                lbl = Gtk.Label(label="Tasks", xalign=0)
                lbl.add_css_class("menu-heading")
                box.append(lbl)
                for act in actions[:8]:
                    item("", a.get_action_name(act), lambda act=act: launch(a, action=act))
                box.append(Gtk.Separator())
            item(icon_for(a), a.get_display_name(), lambda: launch(a))
            pinned = self.is_pinned(a.get_id())
            item("view-pin-symbolic" if not pinned else "list-remove-symbolic",
                 "Unpin from taskbar" if pinned else "Pin to taskbar",
                 lambda: self.pin(a.get_id(), not pinned))
        if g.windows:
            if len(g.windows) == 1:
                item("window-close-symbolic", "Close window", lambda: self.tracker.close(g.windows[0]))
            else:
                item("window-close-symbolic", "Close all windows",
                     lambda: [self.tracker.close(w) for w in list(g.windows)])
        pop_ref.append(self._popover_for(button, box))
