"""Settings pages known to search (start menu) and command-line navigation."""

PAGES = [
    # id, title, icon, keywords
    ("display", "Display", "video-display-symbolic", "monitor screen resolution scale refresh rate night light orientation"),
    ("sound", "Sound", "audio-speakers-symbolic", "audio volume speaker microphone output input"),
    ("notifications", "Notifications", "preferences-system-notifications-symbolic", "do not disturb banners"),
    ("power", "Power & battery", "battery-good-symbolic", "sleep screen timeout power mode battery lock"),
    ("multitasking", "Multitasking", "view-grid-symbolic", "workspaces desktops snap snapping alt tab windows taskview overview swipes gestures"),
    ("about", "About", "help-about-symbolic", "system info version device specifications"),
    ("bluetooth", "Bluetooth & devices", "bluetooth-symbolic", "pair device headphones"),
    ("mouse", "Mouse", "input-mouse-symbolic", "pointer speed scroll buttons"),
    ("touchpad", "Touchpad", "input-touchpad-symbolic", "tap scrolling gestures speed natural"),
    ("keyboard", "Keyboard", "input-keyboard-symbolic", "layout repeat language input"),
    ("shortcuts", "Keyboard shortcuts", "preferences-desktop-keyboard-shortcuts-symbolic", "shortcuts hotkeys keybindings bindings keys custom command"),
    ("wifi", "Wi-Fi", "network-wireless-symbolic", "network wireless internet"),
    ("network", "Network & internet", "network-workgroup-symbolic", "ethernet airplane vpn proxy"),
    ("background", "Background", "preferences-desktop-wallpaper-symbolic", "wallpaper picture"),
    ("colors", "Colors", "preferences-color-symbolic", "dark mode light theme accent transparency"),
    ("taskbar", "Taskbar", "view-continuous-symbolic", "tray alignment combine labels"),
    ("start", "Start", "view-app-grid-symbolic", "menu pinned folders"),
    ("themes", "Themes & fonts", "applications-graphics-symbolic", "icons cursor font gtk frames decorations shadows windeco win10 win11 title bar font"),
    ("outline-apps", "Outline-only apps", "window-new-symbolic", "outline rounded corners title bar csd client side decorations chrome vscode code electron windeco pick window"),
    ("default-apps", "Default apps", "application-x-executable-symbolic", "browser mail file associations"),
    ("startup", "Startup apps", "system-run-symbolic", "autostart login"),
    ("datetime", "Date & time", "preferences-system-time-symbolic", "clock timezone time zone 24 hour"),
    ("region", "Language & region", "preferences-desktop-locale-symbolic", "locale format language"),
    ("accessibility", "Accessibility", "preferences-desktop-accessibility-symbolic", "text size large cursor contrast animations"),
    ("accounts", "Accounts", "avatar-default-symbolic", "user picture password"),
]


def search_pages(text, limit=4):
    t = text.strip().lower()
    if len(t) < 2:
        return []
    from wfde.common.ini import is_labwc
    # labwc-wfde has no outline-only frames: the page is Wayfire's windeco.
    hidden = {"outline-apps"} if is_labwc() else set()
    out = []
    for pid, title, icon, kw in PAGES:
        if pid in hidden:
            continue
        if t in title.lower() or any(w.startswith(t) for w in kw.split()):
            out.append((pid, title, icon))
    return out[:limit]
