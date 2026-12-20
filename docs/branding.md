# Intide Branding

**Intide** is the rebrand of `wfde`. The name combines *Inti* (sun) with *DE* (desktop environment) and *in-tide* — matching the rising solar disk over horizon/tidal bands.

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

## Mark & Start-Menu Icon

- **Symbol:** `Solstice` — monochrome rising solar disk over two rounded horizon bands on a `24 × 24` grid.
- **Canonical geometry (`24 × 24` viewBox):**
  ```xml
  <g id="solstice">
    <path d="M2.63 12.8A9.4 9.4 0 1 1 21.37 12.8Z"/>
    <rect x="2.29" y="14.8" width="19.42" height="2.4" rx="1.2"/>
    <rect x="6.13" y="19" width="11.74" height="2.2" rx="1.1"/>
  </g>
  ```
- **Usage:** Single-color symbolic mark inheriting foreground color on light and dark panels, verified at `24 px` and `16 px`.
- **Design references:** `design/intide/solstice.svg` (canonical mark + variations), `design/intide/solstice-motion.html` (hover/click/loading studies).
