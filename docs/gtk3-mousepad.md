# Opt-in Mousepad styling

Run real Mousepad with Intide caption controls, without changing other apps:

```sh
INTIDE_DATA_DIR="$PWD/data" python3 bin/intide-mousepad [FILES...]
```

Requires Mousepad, Python/PyGObject, GTK 3.24, and installed `adw-gtk3`
(light and dark). Missing Mousepad/theme stylesheets produce a clear error.
`INTIDE_DATA_DIR`, when set, must contain `gtk3-mousepad.css` and the shared
`caption-icons/` directory. Otherwise the launcher uses checkout-relative
`data/`, or Intide's installed data directory for the installed launcher.

The wrapper creates a temporary `themes/Intide/gtk-3.0/gtk.css`, importing the
installed adw-gtk3 stylesheet and `gtk3-mousepad.css` by absolute file URI.
Caption SVG URLs are relative to that imported Intide stylesheet, not the
temporary theme. Theme lookup checks GLib's user/system data directories and
`~/.themes`. At launch, `org.gnome.desktop.interface color-scheme` selects light
or dark; a running window does not track subsequent appearance changes.

Only the child gets `GTK_THEME=Intide`, `GTK_CSD=1`, and the temporary theme
directory prepended to `XDG_DATA_DIRS`. `XDG_DATA_HOME` and original system data
directories remain available unchanged, including user font/data lookup.
**User GTK configuration, font, DPI, scaling environment, cache location and
GSettings backend are preserved**, not copied or replaced with defaults.
Mousepad runs with `--disable-server`, so existing windows remain unaffected.
The temporary theme stays alive until Mousepad exits, then is removed.
The wrapper writes no GTK/desktop settings. Mousepad uses its normal preferences
and can retain preferences, history and session state: these are not isolated.
**Documents opened or saved in Mousepad are real files**, not scratch text.

## Appearance and limits

- GTK's caption-only `headerbar.default-decoration` becomes 30px normally,
  plus its normal 1px bottom border; maximized it becomes 23px without that border.
  Real headerbars retain native vertical metrics and other controls.
- Caption painted targets are 46×30px normally and 46×23px maximized. For native
  adw-gtk3's 46px real-headerbar content, bottom margins of 16px/23px fill the
  remaining height, rather than stretching the target. GTK widget allocations
  include these CSS margins; painted targets exclude them.
- Accessibility font-driven expansion is preserved. Exceptionally large fonts
  or custom taller headerbars may expand captions beyond those target heights;
  fixed native-adw margins cannot dynamically subtract arbitrary header height.
  No font, DPI or scale override is used to enforce geometry.
- Win11 corners are 8px, including Close's top-right hover corner; maximized and
  tiled corners are square. Maximized decoration shadows/insets are removed.
- Active caption backgrounds are white / `#202020`; backdrop backgrounds are
  `#F3F3F3` / `#2B2B2B`. Glyphs are black / white, inactive alpha `0x66`.
  Regular hover/pressed backgrounds use foreground alpha `0x1A` / `0x33`.
  Close hover is `#C42B1C` with white foreground; pressed uses that background
  at alpha `.902` and white foreground at alpha `.702`.
- Shared 10×10 symbolic SVGs follow windeco's glyph geometry. GTK3 named GtkImages
  ignore CSS `-gtk-icon-source`, so their stock glyph is suppressed and replaced
  by a recolored SVG background on the caption button (including Restore when
  maximized). No duplicate stock icon is painted.
- Other widgets retain adw-gtk3 styling. Native actions, editing, focus and
  keyboard shortcuts remain Mousepad/GTK behavior. This is opaque GTK3 styling,
  not Mica/acrylic or GTK4 CSS.

## Focused checks

Use GTK3 `broadwayd`, **not** `gtk4-broadwayd`, and an unused display/port:

```sh
runtime=$(mktemp -d)
broadwayd --address=127.0.0.1 --port=18083 :83 >"$runtime/broadway.log" 2>&1 &
server=$!
trap 'kill "$server" 2>/dev/null; rm -rf "$runtime"' EXIT
XDG_CONFIG_HOME="$runtime" GTK_MODULES= GTK_CSD=1 \
  GDK_BACKEND=broadway BROADWAY_DISPLAY=:83 \
  python3 -B tests/gtk3_mousepad.py
```

Test-only GTK settings make geometry reproducible at Sans 11/96 DPI; the launcher
never sets them. Checks load the generated theme through native GTK theme lookup,
verify both palettes, default-decoration 31/23px versus unchanged 47px explicit
headerbars, caption painted heights and bottom margins, rendered SVGs, colors,
and maximized top/right allocations. A separate child reads custom font/DPI
from a user's `settings.ini`. Launcher checks cover environment preservation,
argument forwarding, theme lifetime/cleanup and missing Mousepad/adw-gtk3.
Python cairo is needed for rendered-icon checks. No browser is needed.

Physical pointer hit-testing, HiDPI and Wayland/X11 compositor behavior remain
unverified. Other Mousepad/adw-gtk3 versions may need metric rechecking.

Integration files: `bin/intide-mousepad`, `data/gtk3-mousepad.css`,
`tests/gtk3_mousepad.py`, `docs/gtk3-mousepad.md`. Mousepad and adw-gtk3 remain
optional dependencies; packaging must install the shared caption assets beside
the stylesheet.
