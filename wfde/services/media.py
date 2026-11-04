"""Media players over MPRIS (playerctl), for the quick settings media card."""

import gi

from gi.repository import GLib, GObject

try:
    gi.require_version("Playerctl", "2.0")
    from gi.repository import Playerctl
except (ValueError, ImportError):
    Playerctl = None


class Media(GObject.Object):
    __gsignals__ = {"changed": (GObject.SignalFlags.RUN_FIRST, None, ())}

    _instance = None

    @classmethod
    def get(cls):
        if cls._instance is None:
            cls._instance = cls()
        return cls._instance

    def __init__(self):
        super().__init__()
        self.players = []
        self.manager = None
        if Playerctl is None:
            return
        try:
            self.manager = Playerctl.PlayerManager()
        except GLib.Error:
            return
        self.manager.connect("name-appeared", self._on_name)
        self.manager.connect("player-vanished", self._on_vanished)
        for name in self.manager.props.player_names:
            self._on_name(self.manager, name)

    def _on_name(self, manager, name):
        try:
            p = Playerctl.Player.new_from_name(name)
        except GLib.Error:
            return
        for sig in ("playback-status", "metadata"):
            p.connect(sig, lambda *_: self.emit("changed"))
        manager.manage_player(p)
        self.players.append(p)
        self.emit("changed")

    def _on_vanished(self, manager, player):
        if player in self.players:
            self.players.remove(player)
        self.emit("changed")

    @property
    def current(self):
        """Playing player first, else the most recent one."""
        for p in self.players:
            if p.props.playback_status == Playerctl.PlaybackStatus.PLAYING:
                return p
        return self.players[-1] if self.players else None

    def info(self):
        p = self.current
        if not p:
            return None
        try:
            return {
                "title": p.get_title() or "",
                "artist": p.get_artist() or "",
                "art": p.print_metadata_prop("mpris:artUrl") or "",
                "playing": p.props.playback_status == Playerctl.PlaybackStatus.PLAYING,
                "app": p.props.player_name,
                "can_next": p.props.can_go_next, "can_prev": p.props.can_go_previous,
            }
        except GLib.Error:
            return None

    def play_pause(self):
        if self.current:
            self.current.play_pause()

    def next(self):
        if self.current:
            self.current.next()

    def previous(self):
        if self.current:
            self.current.previous()
