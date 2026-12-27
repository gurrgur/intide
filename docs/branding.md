# Intide Branding

**Intide** is the rebrand of `wfde`. The name combines *Inti* (sun) with *DE* (desktop environment) and *in-tide*.

## Naming & Casing

| Context | Form | Notes |
| --- | --- | --- |
| Product / prose | `Intide` | Title case in docs, UI, and desktop entry (`Name=Intide`). |
| Compact badge | `INTIDE` | Optional all-caps lockup (greeter, about banner). |
| Machine identifier | `intide` | Lowercase for packages, CLI, paths, env vars, and `DesktopNames=intide`. |
| Reverse-DNS app ID | `org.intide.*` | Replaces `org.wfde.*` (e.g. `org.intide.Settings`). |

Avoid mixed casing (`InTide`, `IntiDE`) in user-facing copy and identifiers.

## Component Mapping (`wfde` → `intide`)

- **Session & desktop entry:** `intide.desktop`, `intide-portals.conf`, `intide-session`, `intide-session-start`, `XDG_CURRENT_DESKTOP=intide`
- **Binaries (`bin/` & crates):** `intide-session`, `intide-ctl`, `intide-settings`, `intide-perf`, `intide-mousepad`, `intide-shell`, `intide-lock`, `intide-helper`
- **Systemd user units (`session/systemd/`):** `intide-session.target`, `intide-shell.service`, `intide-kanshi.service`, `intide-polkit-agent.service`, `skip-in-intide.conf`
- **Packages (`crates/`, `intide/`):** Rust crates `intide-common`, `intide-shell`, `intide-lock`, `intide-services`, `intide-helper`; Python package `intide/` (replacing `wfde/`)
- **Directories:** `/usr/lib/intide`, `/usr/share/intide`, `~/.config/intide`
- **Themes & assets (`data/`):** `Intide` / `Intide-Dark` (labwc themes), `IntideLight.colors` / `IntideDark.colors` (color schemes), `intide-win11` (union style), `intide-logo-light` / `intide-logo-dark` / `intide-*-symbolic` (icons), `90-intide-tablet.quirks`

## Start-Menu Icon

A tall panel beside two tiles, `intide-start-symbolic`, in the foreground color of the taskbar. It is drawn like every other icon of the theme, in [`tools/icon-theme/glyphs.py`](../tools/icon-theme/glyphs.py), and shown with any icon theme. Settings → Start can show the distribution logo instead.
