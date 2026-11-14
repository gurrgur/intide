"""Non-grabbing taskbar hover list for compositors without native previews."""


class WindowList:
    LEAVE_GRACE = 400

    def __init__(self, manager):
        self.manager = manager
        self.button = None
        self.popover = None
        self.rows = {}
        self.leave_source = 0
        self.inside = False

    def _stop_leave(self):
        if self.leave_source:
            self.manager.timer.source_remove(self.leave_source)
            self.leave_source = 0

    def enter(self, *_):
        self.inside = True
        self._stop_leave()
        # Crossing a neighbour on the way to the popup must not retarget it.
        self.manager._stop_timer()

    def leave_button(self):
        if not self.inside:
            self.leave()

    def leave(self, *_):
        self.inside = False
        self._stop_leave()
        self.leave_source = self.manager.timer.timeout_add(self.LEAVE_GRACE, self._expire)

    def _expire(self):
        self.leave_source = 0
        self.manager.cancel()
        return False

    def show(self, button):
        from gi.repository import Gtk
        self._stop_leave()
        if self.button is not button:
            self.close()
            self.button = button
            pop = Gtk.Popover(has_arrow=False, autohide=False, position=Gtk.PositionType.TOP)
            pop.add_css_class("wfde-menu")
            pop.add_css_class("window-list")
            pop.set_offset(0, -6)
            pop.set_parent(button)
            self.popover = pop
            self.box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
            # NEVER ignores the natural width cap; EXTERNAL also hides the bar.
            self.scroll = Gtk.ScrolledWindow(hscrollbar_policy=Gtk.PolicyType.EXTERNAL,
                                            vscrollbar_policy=Gtk.PolicyType.AUTOMATIC,
                                            propagate_natural_width=True,
                                            propagate_natural_height=True)
            self.scroll.set_child(self.box)
            pop.set_child(self.scroll)
            motion = Gtk.EventControllerMotion()
            motion.connect("enter", self.enter)
            motion.connect("leave", self.leave)
            pop.add_controller(motion)
            key = Gtk.EventControllerKey()
            key.connect("key-pressed", self._key)
            pop.add_controller(key)
            focus = Gtk.EventControllerFocus()
            focus.connect("leave", lambda *_: self._unmapped(pop))
            pop.add_controller(focus)
            teardown = Gtk.EventControllerLegacy()
            teardown.connect("event", self._event)
            pop.add_controller(teardown)
            pop.connect("unmap", self._unmapped)
        self.update()
        # autohide=False makes this an ungrabbed child of the ordinary taskbar
        # layer surface: never a privileged surface above session-lock clients.
        if self.popover is not None:
            self.popover.popup()

    def _key(self, ctl, keyval, code, state):
        from gi.repository import Gdk
        if keyval == Gdk.KEY_Escape:
            self.manager.cancel()
            return True
        return False

    def _event(self, ctl, event):
        from gi.repository import Gdk
        if event is None or (ctl is not None and ctl.get_widget() is not self.popover):
            return False
        kind = event.get_event_type()
        if (kind == Gdk.EventType.GRAB_BROKEN
                or (kind == Gdk.EventType.FOCUS_CHANGE and not event.get_in())):
            self.manager.cancel()
        return False

    def _unmapped(self, pop):
        if self.popover is pop:
            self.manager.cancel()

    def _action(self, wid, close=False):
        if self.button is None:
            return
        tracker = self.button.tasklist.tracker
        # Resolve at click time: never retain a closed or old connection's handle.
        window = tracker.windows.get(wid)
        if window is None or not any(w.id == wid for w in self.button.group.windows):
            return
        if close:
            tracker.close(window)
        else:
            tracker.activate(window)
            self.manager.cancel()

    def update(self):
        from gi.repository import Gtk, Pango
        if self.button is None:
            return
        monitor = self.button.tasklist.taskbar.monitor
        if monitor is None:
            self.manager.cancel()
            return
        geometry = monitor.get_geometry()
        # Leave room for taskbar, popup padding and shadow even on small outputs.
        max_height = max(1, geometry.height - 96)
        self.scroll.set_max_content_height(max_height)
        self.scroll.set_max_content_width(min(340, max(1, geometry.width - 96)))
        windows = self.button.group.windows
        ids = {w.id for w in windows}
        for wid in list(self.rows):
            if wid not in ids:
                row, *_ = self.rows.pop(wid)
                self.box.remove(row)
        previous = None
        for w in windows:
            if w.id not in self.rows:
                row = Gtk.Box(spacing=4)
                activate = Gtk.Button(hexpand=True)
                activate.add_css_class("flat")
                activate.add_css_class("menu-item")
                label = Gtk.Label(xalign=0, ellipsize=Pango.EllipsizeMode.END,
                                  max_width_chars=40)
                activate.set_child(label)
                activate.connect("clicked", lambda _, wid=w.id: self._action(wid))
                close = Gtk.Button(icon_name="window-close-symbolic")
                close.add_css_class("flat")
                close.connect("clicked", lambda _, wid=w.id: self._action(wid, close=True))
                row.append(activate)
                row.append(close)
                self.box.append(row)
                self.rows[w.id] = row, activate, label, close
            row, activate, label, close = self.rows[w.id]
            self.box.reorder_child_after(row, previous)
            previous = row
            title = w.title or self.button.group.name
            state = "Minimized" if w.minimized else "Active" if w.activated else ""
            label.set_text(f"{title} — {state}" if state else title)
            activate.set_tooltip_text(title)
            activate.update_property([Gtk.AccessibleProperty.LABEL],
                                     [f"Activate {title}" + (f", {state}" if state else "")])
            close.set_tooltip_text(f"Close {title}")
            close.update_property([Gtk.AccessibleProperty.LABEL], [f"Close {title}"])
        height = self.box.measure(Gtk.Orientation.VERTICAL, -1).natural
        # AUTOMATIC includes the scrollbar's minimum height even when it is hidden.
        self.scroll.set_policy(Gtk.PolicyType.EXTERNAL,
                               Gtk.PolicyType.NEVER if height <= max_height
                               else Gtk.PolicyType.AUTOMATIC)
        self.popover.present()

    def close(self):
        self._stop_leave()
        pop, self.popover = self.popover, None
        self.button = None
        self.rows.clear()
        self.inside = False
        if pop is not None:
            pop.popdown()
            if pop.get_parent() is not None:
                pop.unparent()
        self.box = self.scroll = None
