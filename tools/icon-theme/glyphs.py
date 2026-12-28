"""Drawings of the Intide icon theme and the names they are installed under.

Core glyphs are drawn on a 16px grid with 1px round strokes. Center lines sit on
half pixels, so straight edges are sharp at 16px. Where one shape lies on another
one, the lower shape is cut back to leave a 1px gap, like the tucked triangles of
the Intide logo.
"""
from math import cos, hypot, radians, sin


def n(v):
    return f"{v:.3f}".rstrip("0").rstrip(".")


def arc(cx, cy, r, start, end):
    """Clockwise arc; degrees, 0 is up."""
    p = [(cx + r * sin(radians(a)), cy - r * cos(radians(a))) for a in (start, end)]
    large = int(end - start > 180)
    return f"M{n(p[0][0])} {n(p[0][1])}A{n(r)} {n(r)} 0 {large} 1 {n(p[1][0])} {n(p[1][1])}"


def circle(cx, cy, r):
    return f"M{n(cx - r)} {n(cy)}a{n(r)} {n(r)} 0 1 1 {n(2 * r)} 0a{n(r)} {n(r)} 0 1 1 {n(-2 * r)} 0Z"


def rect(x, y, w, h, r):
    c = f"a{n(r)} {n(r)} 0 0 1 "
    return (f"M{n(x + r)} {n(y)}h{n(w - 2 * r)}{c}{n(r)} {n(r)}v{n(h - 2 * r)}{c}{n(-r)} {n(r)}"
            f"h{n(2 * r - w)}{c}{n(-r)} {n(-r)}v{n(2 * r - h)}{c}{n(r)} {n(-r)}Z")


class Glyph:
    """stroke/fill: the drawing. dim: strokes shown faintly. over: strokes on top
    of the rest, which is cut back around them. over_fill: the same, filled."""

    def __init__(self, stroke=(), fill=(), dim=(), over=(), over_fill=()):
        self.stroke, self.fill, self.dim = list(stroke), list(fill), list(dim)
        self.over, self.over_fill = list(over), list(over_fill)


SLASH = "M2.5 2.5L13.5 13.5"
CROSS = "M10.5 10.5L14.5 14.5M14.5 10.5L10.5 14.5"
BOLT = "M13 2L8.6 8.7H11.2L10 14L14.4 7.2H11.8Z"

# --- status -----------------------------------------------------------------

WAVES = [arc(8, 12.5, r, -45, 45) for r in (3.5, 6.5, 9.5)]
DOT = circle(8, 12.5, 1.1)


def wifi(level, **kw):
    return Glyph(stroke=WAVES[:level], fill=[DOT], dim=WAVES[level:], **kw)


CONE = "M1.5 6.5V9.5A1 1 0 0 0 2.5 10.5H4L6.8 13.1A0.42 0.42 0 0 0 7.5 12.8V3.2A0.42 0.42 0 0 0 6.8 2.9L4 5.5H2.5A1 1 0 0 0 1.5 6.5Z"
SOUND = [arc(6.5, 8, r, 50, 130) for r in (4, 6, 8)]


def volume(level):
    return Glyph(stroke=[CONE] + SOUND[:level], dim=SOUND[level:])


CELL = [rect(1.5, 4.5, 11, 7, 2), "M14.5 7V9"]


def battery(percent, charging=False):
    width = 8 * percent / 100
    fill = [rect(3, 6, max(width, 1), 4, min(0.8, max(width, 1) / 2))] if percent else []
    if charging:  # the bolt takes the place of the terminal, so that the level stays readable
        return Glyph(stroke=CELL[:1], fill=fill, over_fill=[BOLT])
    return Glyph(stroke=CELL, fill=fill)


BLUETOOTH = "M4.5 4.8L11.2 11L8 14V2L11.2 5L4.5 11.2"
BELL = ["M8 1.5A4.3 4.3 0 0 0 3.7 5.8V8.6L2.6 10.8A0.5 0.5 0 0 0 3 11.5H13A0.5 0.5 0 0 0 13.4 10.8L12.3 8.6V5.8A4.3 4.3 0 0 0 8 1.5Z",
        "M6.4 13.6A1.9 1.9 0 0 0 9.6 13.6"]
MIC = [rect(6.5, 1.5, 4, 8, 2), "M3.5 7.5A5 5 0 0 0 13.5 7.5M8.5 12.5V14.5"]


def socket(x):
    return [rect(x, 2.5, 11, 11, 2), f"M{x + 3} 10.5v-3h1v-2h3v2h1v3Z"]


SUN = [circle(8.5, 8.5, 2.5)] + [
    f"M{n(8.5 + 5 * sin(radians(a)))} {n(8.5 - 5 * cos(radians(a)))}"
    f"L{n(8.5 + 6 * sin(radians(a)))} {n(8.5 - 6 * cos(radians(a)))}" for a in range(0, 360, 45)]
MOON = "M6.3 1.9A6.4 6.4 0 1 0 14.1 9.7A5.3 5.3 0 0 1 6.3 1.9Z"

# --- system -----------------------------------------------------------------


def cog(teeth, outer, inner, tip, foot, corner):
    """Cog wheel with round corners. tip, foot: half the width of a tooth, in radians."""
    pts = []
    for i in range(teeth):
        a = radians(360 * i / teeth)
        pts += [(8 + r * sin(a + d), 8 - r * cos(a + d))
                for r, d in ((inner, -foot), (outer, -tip), (outer, tip), (inner, foot))]
    d = ""
    for i, (x, y) in enumerate(pts):
        ends = []
        for qx, qy in (pts[i - 1], pts[(i + 1) % len(pts)]):
            length = hypot(qx - x, qy - y)
            k = min(corner, length * 0.48) / length
            ends.append(f"{n(x + (qx - x) * k)} {n(y + (qy - y) * k)}")
        d += f"{'L' if d else 'M'}{ends[0]}Q{n(x)} {n(y)} {ends[1]}"
    return d + "Z"


SETTINGS = [cog(6, 6.8, 5, 0.24, 0.38, 1.1), circle(8, 8, 2.2)]
LOCK = [rect(3.5, 6.5, 9, 7, 2)]
SCREEN = [rect(1.5, 2.5, 13, 9, 2), "M8 11.5V13.5M5.5 13.5H10.5"]
FRAME = rect(1.5, 2.5, 13, 11, 2)
WINDOW = [FRAME, "M1.5 5.5H14.5"]
FOLDER = "M1.5 4.5A2 2 0 0 1 3.5 2.5H5.7A1.5 1.5 0 0 1 6.8 3L8.2 4.5H12.5A2 2 0 0 1 14.5 6.5V11.5A2 2 0 0 1 12.5 13.5H3.5A2 2 0 0 1 1.5 11.5Z"
PAGE = "M5 1.5H8.7A1.5 1.5 0 0 1 9.8 1.9L12.1 4.2A1.5 1.5 0 0 1 12.5 5.3V12.5A2 2 0 0 1 10.5 14.5H5.5A2 2 0 0 1 3.5 12.5V3A1.5 1.5 0 0 1 5 1.5Z"
CIRCLE = circle(8.5, 8.5, 6)
TILES = [rect(x, y, 4, 4, 1.2) for x in (2.5, 9.5) for y in (2.5, 9.5)]
KEYBOARD = [rect(1.5, 3.5, 13, 9, 2), "M5.5 9.5H10.5"]
KEYS = [circle(x, 6.5, 0.6) for x in (3.5, 6.5, 9.5, 12.5)]

# Four outlined tiles, on whole pixels at the 20px of the taskbar. Their 0.8 line is as
# wide there as the 1px line of the 16px task view icon. Strokes are always 1px, so the
# tiles are filled rings: the inner edge runs backwards.
def tile(x, y):
    c = "a0.8 0.8 0 0 0 "
    return (rect(x, y, 5.6, 5.6, 1.6) + f"M{n(x + 1.6)} {n(y + 0.8)}{c}-0.8 0.8v2.4{c}0.8 0.8"
            f"h2.4{c}0.8 -0.8v-2.4{c}-0.8 -0.8Z")


START = [tile(x, y) for x in (1.6, 8.8) for y in (1.6, 8.8)]
# The lower window ends 1px before the upper one.
TASK_VIEW = [rect(1.5, 4.5, 10, 10, 2), "M4.7 2.3A2 2 0 0 1 6.4 1.5H12.5A2 2 0 0 1 14.5 3.5V9.6A2 2 0 0 1 13.7 11.3"]
RESTORE = [rect(3.5, 5.5, 7, 7, 1.5), "M6.2 3.5H11A1.5 1.5 0 0 1 12.5 5V9.8"]


def chevron(size, turn):
    pts = [(-size / 2, -size), (size / 2, 0), (-size / 2, size)]
    c, s = {"right": (1, 0), "down": (0, 1), "left": (-1, 0), "up": (0, -1)}[turn]
    pts = [(8 + x * c - y * s, 8 + x * s + y * c) for x, y in pts]
    return Glyph(["M" + "L".join(f"{n(x)} {n(y)}" for x, y in pts)])


CORE = {
    # Network
    "network-wireless-signal-excellent": wifi(3),
    "network-wireless-signal-good": wifi(2),
    "network-wireless-signal-ok": wifi(1),
    "network-wireless-signal-weak": wifi(0),
    "network-wireless-signal-none": Glyph(dim=WAVES + [circle(8, 12.5, 0.6)]),
    "network-wireless-acquiring": Glyph(fill=[DOT], stroke=WAVES[1:2], dim=[WAVES[0], WAVES[2]]),
    "network-wireless-offline": wifi(0, over=[CROSS]),
    "network-wireless-disabled": Glyph(stroke=WAVES, fill=[DOT], over=[SLASH]),
    "network-wireless-no-route": wifi(3, over=["M13.5 9V11.5"], over_fill=[circle(13.5, 13.9, 0.7)]),
    "network-wired": Glyph(socket(2.5)),
    "network-wired-no-route": Glyph(socket(1.5) + ["M14.5 7.5V11"], fill=[circle(14.5, 13.3, 0.7)]),
    "network-offline": Glyph(socket(2.5), over=[CROSS]),
    "network-transmit-receive": Glyph(["M5.5 13V3.5M2.5 6.5L5.5 3.5L8.5 6.5", "M10.5 3V12.5M7.5 9.5L10.5 12.5L13.5 9.5"]),
    "bluetooth": Glyph([BLUETOOTH]),
    "bluetooth-active": Glyph([BLUETOOTH], fill=[circle(2.6, 8, 0.8), circle(13.4, 8, 0.8)]),
    "bluetooth-disabled": Glyph([BLUETOOTH], over=[SLASH]),
    # Sound
    "audio-volume-muted": Glyph([CONE, "M10.5 6L14.5 10M14.5 6L10.5 10"]),
    "audio-volume-low": volume(1),
    "audio-volume-medium": volume(2),
    "audio-volume-high": volume(3),
    "audio-input-microphone": Glyph(MIC),
    "microphone-disabled": Glyph(MIC, over=[SLASH]),
    "audio-speakers": Glyph([rect(3.5, 1.5, 9, 13, 2), circle(8, 9.5, 2.5)], fill=[circle(8, 4.5, 0.8)]),
    # Power
    "battery-missing": Glyph(CELL, over=[SLASH]),
    "system-shutdown": Glyph([arc(8.5, 8.5, 6, 35, 325), "M8.5 1.5V7.5"]),
    "system-reboot": Glyph([arc(8, 8, 6, 60, 360), "M13.5 1.7V5H10.2"]),
    "system-log-out": Glyph(["M6.5 1.5H4.5A2 2 0 0 0 2.5 3.5V11.5A2 2 0 0 0 4.5 13.5H6.5", "M6.5 7.5H13.5M10.5 4.5L13.5 7.5L10.5 10.5"]),
    "system-lock-screen": Glyph(LOCK + ["M5.5 6.5V4.5A2.5 2.5 0 0 1 10.5 4.5V6.5"], fill=[circle(8, 10, 1)]),
    "channel-insecure": Glyph(LOCK + ["M5.5 6.5V4A2.5 2.5 0 0 1 10.3 3"], fill=[circle(8, 10, 1)]),
    # Display
    "display-brightness": Glyph(SUN),
    "night-light": Glyph([MOON]),
    "weather-clear-night": Glyph([MOON], fill=[circle(11.5, 3.5, 0.8)]),
    "intide-dark-mode": Glyph([CIRCLE], fill=["M8.5 4.5A4 4 0 0 1 8.5 12.5Z"]),
    "video-display": Glyph(SCREEN),
    "computer": Glyph([rect(2.5, 2.5, 11, 8, 2), "M1.5 13.5H14.5"]),
    # Notifications
    "preferences-system-notifications": Glyph(BELL),
    "notifications-disabled": Glyph(BELL, over=[SLASH]),
    # Shell
    "emblem-system": Glyph(SETTINGS),
    "intide-start": Glyph(fill=START),
    "intide-taskview": Glyph(TASK_VIEW),
    "system-search": Glyph([circle(6.8, 6.8, 5.3), "M10.7 10.7L14.5 14.5"]),
    "view-app-grid": Glyph(TILES),
    "view-grid": Glyph([rect(2.5, 2.5, 12, 12, 2), "M8.5 2.5V14.5M2.5 8.5H14.5"]),
    "view-continuous": Glyph([FRAME, "M1.5 9.5H14.5"], fill=[circle(x, 11.5, 0.6) for x in (5.5, 8, 10.5)]),
    "application-menu": Glyph(["M2.5 4.5H13.5M2.5 8.5H13.5M2.5 12.5H13.5"]),
    "view-more": Glyph(fill=[circle(8, y, 1) for y in (3, 8, 13)]),
    "view-more-horizontal": Glyph(fill=[circle(x, 8, 1) for x in (3, 8, 13)]),
    "pan-end": chevron(3, "right"), "pan-start": chevron(3, "left"),
    "pan-down": chevron(3, "down"), "pan-up": chevron(3, "up"),
    "go-next": chevron(4.5, "right"), "go-previous": chevron(4.5, "left"),
    "go-down": chevron(4.5, "down"), "go-up": chevron(4.5, "up"),
    "window-close": Glyph(["M4 4L12 12M12 4L4 12"]),
    "window-minimize": Glyph(["M3.5 8.5H12.5"]),
    "window-maximize": Glyph([rect(3.5, 3.5, 9, 9, 1.5)]),
    "window-restore": Glyph(RESTORE),
    "window-shade": Glyph(["M3.5 4.5H12.5", "M5 10.5L8 7.5L11 10.5"]),
    "window-new": Glyph([rect(2.5, 2.5, 12, 12, 2), "M8.5 5.5V11.5M5.5 8.5H11.5"]),
    "list-add": Glyph(["M8.5 3V14M3 8.5H14"]),
    "list-remove": Glyph(["M3 8.5H14"]),
    "object-select": Glyph(["M3 8.5L6.5 12L13 4.5"]),
    "dialog-information": Glyph([CIRCLE, "M8.5 8.5V11.5"], fill=[circle(8.5, 5.8, 0.75)]),
    "dialog-error": Glyph([CIRCLE, "M6.5 6.5L10.5 10.5M10.5 6.5L6.5 10.5"]),
    # Files and devices
    "folder": Glyph([FOLDER]),
    "x-office-document": Glyph([PAGE, "M6 7.5H10M6 9.5H10M6 11.5H8.5"]),
    "text-x-generic": Glyph([PAGE]),
    "application-x-executable": Glyph(WINDOW),
    "folder-download": Glyph(["M8.5 1.5V10.5M5 7L8.5 10.5L12 7", "M3 13.5H14"]),
    "utilities-terminal": Glyph([FRAME, "M4.5 6L6.5 8L4.5 10M8 10.5H11"]),
    "input-keyboard": Glyph(KEYBOARD, fill=KEYS),
    "input-mouse": Glyph([rect(4.5, 1.5, 8, 13, 4), "M8.5 4.5V6.5"]),
    "input-touchpad": Glyph([rect(2.5, 2.5, 12, 11, 2), "M2.5 9.5H14.5M8.5 9.5V13.5"]),
    "input-tablet": Glyph([rect(1.5, 3.5, 13, 10, 2)], over=["M6.5 10.5L13.5 2"]),
}

for step in range(0, 101, 10):
    CORE[f"battery-level-{step}"] = battery(step)
    CORE[f"battery-level-{step}-charging"] = battery(step, True)

# Installed name: core glyph that it shares.
SHARED = {
    "network-wireless": "network-wireless-signal-excellent",
    "network-wireless-connected": "network-wireless-signal-excellent",
    "network-error": "network-offline",
    "network-idle": "network-transmit-receive",
    "network-wired-disconnected": "network-offline",
    "microphone-sensitivity-high": "audio-input-microphone",
    "microphone-sensitivity-muted": "microphone-disabled",
    "audio-card": "audio-speakers",
    "changes-prevent": "system-lock-screen",
    "changes-allow": "channel-insecure",
    "channel-secure": "system-lock-screen",
    "preferences-system": "emblem-system",
    "open-menu": "application-menu",
    "edit-find": "system-search",
    "dialog-close": "window-close",
    "system-file-manager": "folder",
    "folder-documents": "x-office-document",
    "document-new": "text-x-generic",
    "display": "video-display",
    "help-about": "dialog-information",
    "preferences-desktop-keyboard": "input-keyboard",
    "battery-empty": "battery-level-0", "battery-caution": "battery-level-10",
    "battery-low": "battery-level-20", "battery-good": "battery-level-60",
    "battery-full": "battery-level-100", "battery-full-charged": "battery-level-100-charging",
    "battery-empty-charging": "battery-level-0-charging",
    "battery-caution-charging": "battery-level-10-charging",
    "battery-low-charging": "battery-level-20-charging",
    "battery-good-charging": "battery-level-60-charging",
    "battery-full-charging": "battery-level-100-charging",
    "battery-level-100-charged": "battery-level-100-charging",
    "battery": "battery-level-100",
}

# Installed name: Phosphor icon (regular weight, 1px at 16px). The sort arrows are
# the other way round in Phosphor than in Adwaita and Breeze.
PHOSPHOR = {
    "airplane-mode": "airplane",
    "network-vpn": "shield-check",
    "network-workgroup": "network",
    "audio-headphones": "headphones",
    "audio-headset": "headset",
    "audio-x-generic": "music-notes",
    "folder-music": "music-notes",
    "image-x-generic": "image",
    "folder-pictures": "image",
    "video-x-generic": "film-strip",
    "folder-videos": "film-strip",
    "avatar-default": "user",
    "system-users": "users",
    "phone": "device-mobile",
    "input-gaming": "game-controller",
    "applications-graphics": "paint-brush",
    "preferences-color": "palette",
    "preferences-desktop-wallpaper": "paint-roller",
    "preferences-desktop-accessibility": "person-simple-circle",
    "preferences-desktop-locale": "translate",
    "preferences-desktop-keyboard-shortcuts": "command",
    "preferences-system-time": "clock",
    "power-profile-power-saver": "leaf",
    "power-profile-balanced": "scales",
    "power-profile-performance": "gauge",
    "system-run": "rocket-launch",
    "process-working": "circle-notch",
    "web-browser": "globe",
    "mail-unread": "envelope-simple",
    "find-location": "crosshair-simple",
    "mark-location": "map-pin",
    "user-home": "house",
    "go-home": "house",
    "user-trash": "trash",
    "edit-delete": "trash",
    "user-bookmarks": "bookmark-simple",
    "view-pin": "push-pin",
    "view-refresh": "arrow-clockwise",
    "edit-undo": "arrow-u-up-left",
    "edit-redo": "arrow-u-up-right",
    "edit-copy": "copy",
    "edit-cut": "scissors",
    "edit-paste": "clipboard",
    "edit-clear": "backspace",
    "edit-select-all": "selection-all",
    "document-edit": "pencil-simple",
    "document-open": "folder-open",
    "document-save": "floppy-disk",
    "document-save-as": "floppy-disk",
    "document-print": "printer",
    "document-properties": "sliders-horizontal",
    "document-open-recent": "clock-counter-clockwise",
    "document-send": "paper-plane-tilt",
    "emblem-shared": "share-network",
    "insert-link": "link",
    "insert-image": "image",
    "media-playback-start": "play",
    "media-playback-pause": "pause",
    "media-playback-stop": "stop",
    "media-record": "record",
    "media-skip-forward": "skip-forward",
    "media-skip-backward": "skip-back",
    "media-seek-forward": "fast-forward",
    "media-seek-backward": "rewind",
    "media-playlist-repeat": "repeat",
    "media-playlist-shuffle": "shuffle",
    "media-eject": "eject",
    "media-removable": "usb",
    "media-optical": "disc",
    "drive-harddisk": "hard-drive",
    "printer": "printer",
    "camera-photo": "camera",
    "camera-web": "webcam",
    "zoom-in": "magnifying-glass-plus",
    "zoom-out": "magnifying-glass-minus",
    "view-fullscreen": "corners-out",
    "view-restore": "corners-in",
    "view-list": "list-bullets",
    "view-sort-ascending": "sort-descending",
    "view-sort-descending": "sort-ascending",
    "view-reveal": "eye",
    "view-conceal": "eye-slash",
    "sidebar-show": "sidebar-simple",
    "help-contextual": "question",
    "help-browser": "question",
    "dialog-question": "question",
    "dialog-warning": "warning",
    "dialog-password": "key",
    "starred": "star-fill",
    "non-starred": "star",
    "alarm": "alarm",
    "x-office-calendar": "calendar-blank",
    "accessories-calculator": "calculator",
    "package-x-generic": "package",
    "folder-open": "folder-open",
    "folder-new": "folder-plus",
    "network-server": "hard-drives",
}

# More names, for Qt and KDE apps. Installed name: core glyph or Phosphor icon.
QT_SHARED = {
    "configure": "emblem-system",
    "settings-configure": "emblem-system",
    "preferences-other": "emblem-system",
    "configure-toolbars": "emblem-system",
    "dialog-cancel": "window-close",
    "tab-close": "window-close",
    "document-close": "window-close",
    "dialog-ok": "object-select",
    "dialog-ok-apply": "object-select",
    "dialog-apply": "object-select",
    "checkmark": "object-select",
    "application-exit": "system-log-out",
    "arrow-down": "go-down",
    "arrow-up": "go-up",
    "arrow-left": "go-previous",
    "arrow-right": "go-next",
    "go-previous-view": "go-previous",
    "go-next-view": "go-next",
    "overflow-menu": "view-more",
    "documentinfo": "dialog-information",
    "view-list-icons": "view-app-grid",
    "tab-new": "window-new",
    "object-locked": "system-lock-screen",
    "object-unlocked": "channel-insecure",
    "document-encrypt": "system-lock-screen",
    "document-decrypt": "channel-insecure",
    "player-volume": "audio-volume-high",
    "player-volume-muted": "audio-volume-muted",
    "notification-active": "preferences-system-notifications",
    "notification-inactive": "notifications-disabled",
    "input-keyboard-virtual-on": "input-keyboard",
}
QT_PHOSPHOR = {
    "edit-rename": "textbox",
    "edit-clear-all": "broom",
    "edit-clear-history": "broom",
    "edit-move": "arrows-out-cardinal",
    "edit-duplicate": "copy",
    "edit-image": "image",
    "edit-comment": "chat-text",
    "edit-find-replace": "swap",
    "edit-select": "selection",
    "edit-select-text": "cursor-text",
    "edit-select-none": "selection-slash",
    "edit-select-invert": "selection-inverse",
    "edit-delete-remove": "trash",
    "edit-download": "download-simple",
    "trash-empty": "trash",
    "help-contents": "book-open",
    "help-whatsthis": "question",
    "document-open-folder": "folder-open",
    "document-save-all": "floppy-disk",
    "document-import": "file-arrow-down",
    "document-export": "file-arrow-up",
    "document-revert": "arrow-counter-clockwise",
    "document-duplicate": "copy",
    "document-new-from-template": "files",
    "document-share": "share-network",
    "document-print-preview": "file-magnifying-glass",
    "document-preview": "file-magnifying-glass",
    "document-preview-archive": "file-magnifying-glass",
    "document-edit-sign": "signature",
    "archive-insert": "file-plus",
    "archive-remove": "file-minus",
    "archive-extract": "box-arrow-up",
    "view-preview": "image",
    "view-list-details": "list-dashes",
    "view-list-tree": "tree-view",
    "view-list-text": "list-dashes",
    "view-sidetree": "tree-view",
    "view-filter": "funnel",
    "view-sort": "arrows-down-up",
    "view-visible": "eye",
    "view-hidden": "eye-slash",
    "visibility": "eye",
    "password-show-on": "eye",
    "password-show-off": "eye-slash",
    "view-private": "detective",
    "view-split-left-right": "square-split-horizontal",
    "view-split-top-bottom": "square-split-vertical",
    "view-left-close": "x-square",
    "view-right-close": "x-square",
    "view-right-new": "square-split-horizontal",
    "view-file-columns": "columns",
    "view-calendar": "calendar-blank",
    "view-certificate": "certificate",
    "view-history": "clock-counter-clockwise",
    "view-media-playlist": "playlist",
    "view-pages-single": "file",
    "view-pages-facing": "book-open",
    "view-presentation": "presentation-chart",
    "view-statistics": "chart-bar",
    "view-barcode-qr": "qr-code",
    "view-grid-on": "grid-four",
    "show-grid": "grid-four",
    "sidebar-expand-left": "sidebar-simple",
    "sidebar-collapse-left": "sidebar-simple",
    "bookmarks": "bookmarks-simple",
    "bookmark-new": "bookmark-simple",
    "bookmark": "bookmark-simple",
    "favorite": "star",
    "rating": "star-fill",
    "rating-unrated": "star",
    "donate": "heart",
    "folder-sync": "arrows-clockwise",
    "color-picker": "eyedropper",
    "download": "download-simple",
    "upload": "upload-simple",
    "upload-media": "upload-simple",
    "get-hot-new-stuff": "download-simple",
    "object-rotate-left": "arrow-counter-clockwise",
    "object-rotate-right": "arrow-clockwise",
    "object-flip-horizontal": "flip-horizontal",
    "object-flip-vertical": "flip-vertical",
    "image-flip-horizontal": "flip-horizontal",
    "image-flip-vertical": "flip-vertical",
    "transform-move": "arrows-out-cardinal",
    "transform-crop": "crop",
    "transform-browse": "hand",
    "transform-scale": "resize",
    "transform-rotate": "arrow-clockwise",
    "window-pin": "push-pin",
    "window-unpin": "push-pin-slash",
    "window-duplicate": "copy",
    "configure-shortcuts": "command",
    "format-text-bold": "text-b",
    "format-text-italic": "text-italic",
    "format-text-underline": "text-underline",
    "format-text-strikethrough": "text-strikethrough",
    "format-text-superscript": "text-superscript",
    "format-text-subscript": "text-subscript",
    "format-justify-left": "text-align-left",
    "format-justify-center": "text-align-center",
    "format-justify-right": "text-align-right",
    "format-justify-fill": "text-align-justify",
    "format-list-unordered": "list-bullets",
    "format-list-ordered": "list-numbers",
    "format-indent-more": "text-indent",
    "format-indent-less": "text-outdent",
    "format-fill-color": "paint-bucket",
    "insert-text": "text-t",
    "draw-text": "text-t",
    "draw-eraser": "eraser",
    "draw-freehand": "pencil-simple",
    "draw-brush": "paint-brush",
    "draw-highlight": "highlighter",
    "draw-circle": "circle",
    "draw-rectangle": "rectangle",
    "draw-polygon": "polygon",
    "draw-line": "line-segment",
    "draw-polyline": "line-segments",
    "draw-arrow": "arrow-up-right",
    "select-rectangular": "selection",
    "align-horizontal-left": "align-left",
    "align-horizontal-center": "align-center-horizontal",
    "align-horizontal-right": "align-right",
    "align-vertical-top": "align-top",
    "align-vertical-center": "align-center-vertical",
    "align-vertical-bottom": "align-bottom",
    "system-switch-user": "user-switch",
    "system-suspend": "moon",
    "user-identity": "user",
    "im-user": "user",
    "process-stop": "prohibit",
    "tools-report-bug": "bug",
    "tools-wizard": "magic-wand",
    "appointment-new": "calendar-plus",
    "code-block": "code-block",
    "code-context": "code",
    "dialog-messages": "chat",
    "dialog-object-properties": "sliders-horizontal",
    "dialog-scripts": "scroll",
    "zoom-fit-best": "frame-corners",
    "zoom-fit-width": "arrows-horizontal",
    "go-top": "arrow-line-up",
    "go-bottom": "arrow-line-down",
    "go-first": "arrow-line-left",
    "go-last": "arrow-line-right",
    "go-jump": "arrow-bend-down-right",
    "layer-new": "stack-plus",
    "layer-delete": "stack-minus",
    "layer-visible-off": "eye-slash",
    "mail-attachment": "paperclip",
    "mail-message-new": "envelope-simple",
    "mail-send": "paper-plane-tilt",
    "measure": "ruler",
    "network-connect": "plugs-connected",
    "network-disconnect": "plugs",
    "plugins": "puzzle-piece",
    "preferences-plugin": "puzzle-piece",
    "quickopen": "lightning",
    "server-database": "database",
    "run-build": "hammer",
    "debug-run": "bug",
    "tag-new": "tag",
    "tools": "wrench",
    "tools-media-optical-burn": "fire",
    "media-playlist-repeat-song": "repeat-once",
    "player-time": "clock",
    "chronometer": "timer",
    "office-chart-pie": "chart-pie",
    "globe": "globe",
    "languages": "translate",
    "contrast": "circle-half",
    "compass": "compass",
    "add-subtitle": "subtitles",
}

# Qt and KDE apps mostly ask for names without -symbolic. These get the drawings under
# the plain name too, at the small sizes where Papirus and Breeze have one color as well.
# App and file icons are not among them: they stay in color.
PLAIN = """
    application-menu audio-volume-high audio-volume-low audio-volume-medium audio-volume-muted
    dialog-close dialog-error dialog-information dialog-password dialog-question dialog-warning
    document-edit document-new document-open document-open-recent document-print document-properties
    document-save document-save-as document-send edit-clear edit-copy edit-cut edit-delete edit-find
    edit-paste edit-redo edit-select-all edit-undo find-location folder-new folder-open go-down go-home
    go-next go-previous go-up help-about help-contextual insert-image insert-link list-add list-remove
    mail-unread mark-location media-eject media-playback-pause media-playback-start media-playback-stop
    media-playlist-repeat media-playlist-shuffle media-record media-seek-backward media-seek-forward
    media-skip-backward media-skip-forward non-starred object-select open-menu pan-down pan-end pan-start
    pan-up starred system-lock-screen system-log-out system-reboot system-run system-search
    system-shutdown view-continuous view-fullscreen view-grid view-list view-more view-more-horizontal
    view-refresh view-restore view-sort-ascending view-sort-descending window-close window-maximize
    window-minimize window-new window-restore window-shade zoom-in zoom-out
""".split()
PLAIN += [*QT_SHARED, *QT_PHOSPHOR]
# The same, at 16px only: larger ones are in color.
PLAIN_16 = """
    audio-card audio-headphones audio-headset audio-input-microphone audio-speakers battery bluetooth
    camera-photo camera-web computer display drive-harddisk folder folder-documents folder-download
    folder-music folder-pictures folder-videos input-gaming input-keyboard input-mouse input-tablet
    input-touchpad media-optical media-removable network-server network-vpn network-wired network-wireless
    network-workgroup phone printer user-bookmarks user-home user-trash video-display
""".split()

# Directional icons that GTK looks up with an -rtl suffix: the icon to use there.
# It does not fall back to the -rtl icon of an inherited theme.
RTL = {
    "go-next": "go-previous", "go-previous": "go-next",
    "pan-end": "pan-start", "pan-start": "pan-end",
    "edit-undo": "edit-redo", "edit-redo": "edit-undo",
    "media-seek-forward": "media-seek-backward", "media-seek-backward": "media-seek-forward",
    "media-skip-forward": "media-skip-backward", "media-skip-backward": "media-skip-forward",
}

# Directional icons without a counterpart: mirrored for right-to-left text.
MIRRORED = [
    "audio-volume-muted", "audio-volume-low", "audio-volume-medium", "audio-volume-high",
    "edit-clear", "sidebar-show", "system-log-out", "view-list", "view-sort-ascending", "view-sort-descending",
]
