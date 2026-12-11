//! Settings pages known to search (Start menu) and command-line navigation.

/// (id, title, icon, keywords)
pub const PAGES: &[(&str, &str, &str, &str)] = &[
    ("display", "Display", "video-display-symbolic", "monitor screen resolution scale refresh rate night light orientation"),
    ("sound", "Sound", "audio-speakers-symbolic", "audio volume speaker microphone output input"),
    ("notifications", "Notifications", "preferences-system-notifications-symbolic", "do not disturb banners"),
    ("power", "Power & battery", "battery-good-symbolic", "sleep screen timeout power mode battery lock"),
    ("multitasking", "Multitasking", "view-grid-symbolic", "workspaces desktops snap snapping alt tab windows taskview overview swipes gestures"),
    ("about", "About", "help-about-symbolic", "system info version device specifications"),
    ("bluetooth", "Bluetooth & devices", "bluetooth-symbolic", "pair device headphones"),
    ("mouse", "Mouse", "input-mouse-symbolic", "pointer speed scroll buttons"),
    ("touchpad", "Touchpad", "input-touchpad-symbolic", "tap scrolling gestures speed natural"),
    ("tablet", "Pen & tablet", "input-tablet-symbolic", "graphics tablet pen display wacom stylus pressure map display monitor orientation left handed smoothing drawing"),
    ("keyboard", "Keyboard", "input-keyboard-symbolic", "layout repeat language input touch keyboard on-screen osk"),
    ("shortcuts", "Keyboard shortcuts", "preferences-desktop-keyboard-shortcuts-symbolic", "shortcuts hotkeys keybindings bindings keys custom command"),
    ("wifi", "Wi-Fi", "network-wireless-symbolic", "network wireless internet"),
    ("network", "Network & internet", "network-workgroup-symbolic", "ethernet airplane vpn proxy"),
    ("background", "Background", "preferences-desktop-wallpaper-symbolic", "wallpaper picture"),
    ("colors", "Colors", "preferences-color-symbolic", "dark mode light theme accent transparency"),
    ("taskbar", "Taskbar", "view-continuous-symbolic", "tray alignment combine labels touch keyboard on-screen osk"),
    ("start", "Start", "view-app-grid-symbolic", "menu pinned folders"),
    ("themes", "Themes & fonts", "applications-graphics-symbolic", "icons cursor font gtk frames decorations title bar font corner radius"),
    ("outline-apps", "App rules", "window-new-symbolic", "outline-only apps rounded corners title bar csd client side decorations chrome vscode code electron dark light titlebar color no titlebar terminal vrr variable refresh rate adaptive sync fullscreen touchpad scroll speed scrolling corner radius rounded outline radius"),
    ("default-apps", "Default apps", "application-x-executable-symbolic", "browser mail file associations"),
    ("startup", "Startup apps", "system-run-symbolic", "autostart login"),
    ("datetime", "Date & time", "preferences-system-time-symbolic", "clock timezone time zone 24 hour"),
    ("region", "Language & region", "preferences-desktop-locale-symbolic", "locale format language"),
    ("accessibility", "Accessibility", "preferences-desktop-accessibility-symbolic", "text size large cursor contrast animations"),
    ("accounts", "Accounts", "avatar-default-symbolic", "user picture password"),
];

/// Pages matching a search: (id, title, icon), at most `limit`.
pub fn search_pages(text: &str, limit: usize) -> Vec<(&'static str, &'static str, &'static str)> {
    let t = text.trim().to_lowercase();
    if t.chars().count() < 2 {
        return Vec::new();
    }
    PAGES
        .iter()
        .filter(|(_, title, _, kw)| title.to_lowercase().contains(&t) || kw.split_whitespace().any(|w| w.starts_with(&t)))
        .map(|(id, title, icon, _)| (*id, *title, *icon))
        .take(limit)
        .collect()
}

#[cfg(test)]
mod tests {
    #[test]
    fn search() {
        assert_eq!(super::search_pages("wall", 4)[0].0, "background");
        assert!(super::search_pages("w", 4).is_empty());
    }
}
