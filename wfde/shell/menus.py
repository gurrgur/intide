"""Small flyouts: Run dialog (Win+R) and the power user menu (Win+X)."""

from gi.repository import Gdk, Gio, GLib, Gtk

from wfde.common.apps import launch_preferred, open_uri, spawn
from wfde.services import power
from wfde.shell.surface import Flyout


class RunDialog(Flyout):
    def __init__(self, app):
        super().__init__("wfde-run", side="left", css_class="run-dialog")
        self.set_application(app)
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=12)
        head = Gtk.Box(spacing=12)
        head.append(Gtk.Image(icon_name="system-run-symbolic", pixel_size=32))
        lbl = Gtk.Label(label="Type the name of a program, folder, document or internet resource, "
                              "and it will be opened for you.", wrap=True, xalign=0, max_width_chars=40)
        head.append(lbl)
        box.append(head)
        self.entry = Gtk.Entry(placeholder_text="Open:", hexpand=True)
        self.entry.connect("activate", lambda *_: self._run())
        box.append(self.entry)
        btns = Gtk.Box(spacing=8, halign=Gtk.Align.END)
        ok = Gtk.Button(label="OK")
        ok.add_css_class("suggested-action")
        ok.connect("clicked", lambda *_: self._run())
        cancel = Gtk.Button(label="Cancel")
        cancel.connect("clicked", lambda *_: self.close())
        btns.append(ok)
        btns.append(cancel)
        box.append(btns)
        self.set_body(box)
        self.history = []

    def on_open(self):
        self.entry.set_text(self.history[-1] if self.history else "")
        GLib.idle_add(lambda: (self.entry.grab_focus(), self.entry.select_region(0, -1), False)[2])

    def _run(self):
        text = self.entry.get_text().strip()
        if not text:
            return
        self.history = [h for h in self.history if h != text] + [text]
        self.close()
        if "://" in text:
            open_uri(text)
        elif text.startswith(("/", "~")):
            import os
            open_uri(Gio.File.new_for_path(os.path.expanduser(text)).get_uri())
        else:
            spawn(text)


class PowerMenu(Flyout):
    """Win+X / right-click on Start."""

    def __init__(self, app, shell):
        super().__init__("wfde-power-menu", side="left", css_class="power-menu")
        self.set_application(app)
        self.shell = shell
        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=1)
        items = [
            ("Apps", lambda: spawn(["wfde-settings", "default-apps"])),
            ("Power Options", lambda: spawn(["wfde-settings", "power"])),
            ("System", lambda: spawn(["wfde-settings", "about"])),
            ("Device Manager", lambda: spawn(["wfde-settings", "bluetooth"])),
            ("Network Connections", lambda: spawn(["wfde-settings", "network"])),
            None,
            ("Terminal", lambda: launch_preferred("terminal")),
            ("Task Manager", lambda: launch_preferred("task_manager")),
            ("Settings", lambda: spawn(["wfde-settings"])),
            ("File Explorer", lambda: open_uri(Gio.File.new_for_path(GLib.get_home_dir()).get_uri())),
            ("Search", lambda: shell.open_search(None)),
            ("Run", lambda: shell.open_run(None)),
            None,
        ]
        power_items = [("Lock", power.lock), ("Sign out", power.logout)]
        if power.can("Suspend"):
            power_items.append(("Sleep", power.suspend))
        power_items += [("Shut down", power.power_off), ("Restart", power.reboot)]

        def add(target, label, cb):
            b = Gtk.Button(label=label)
            b.get_child().set_xalign(0)
            b.add_css_class("flat")
            b.add_css_class("menu-item")
            b.connect("clicked", lambda *_, cb=cb: (self.close(), cb()))
            target.append(b)

        for it in items:
            if it is None:
                box.append(Gtk.Separator())
            else:
                add(box, *it)
        # Windows 10: "Shut down or sign out" opens a submenu.
        sub = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=1)
        sub.add_css_class("submenu")
        for label, cb in power_items:
            add(sub, label, cb)
        self.rev = Gtk.Revealer(child=sub, transition_type=Gtk.RevealerTransitionType.SLIDE_DOWN,
                                transition_duration=120)
        toggle = Gtk.Button()
        toggle.add_css_class("flat")
        toggle.add_css_class("menu-item")
        row = Gtk.Box()
        row.append(Gtk.Label(label="Shut down or sign out", xalign=0, hexpand=True))
        self.arrow = Gtk.Image(icon_name="pan-end-symbolic")
        row.append(self.arrow)
        toggle.set_child(row)
        toggle.connect("clicked", lambda *_: self._flip(not self.rev.get_reveal_child()))
        box.append(toggle)
        box.append(self.rev)
        box.append(Gtk.Separator())
        add(box, "Desktop", lambda: shell.show_desktop())
        self.set_body(box)

    def _flip(self, on):
        self.rev.set_reveal_child(on)
        self.arrow.set_from_icon_name("pan-down-symbolic" if on else "pan-end-symbolic")

    def on_open(self):
        self.rev.set_transition_duration(0)
        self._flip(False)
        self.rev.set_transition_duration(120)
