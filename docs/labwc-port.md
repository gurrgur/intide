# Experimental labwc port

Branch: `experimental/labwc`. WFDE's GTK shell and Settings run on labwc using
native Wayland window-management and output-management protocols.

## Local compositor

The local build uses pinned **labwc 0.20.2 and wlroots 0.20.2**, not the animation
PR or experimental transform-node wlroots branch. The private wlroots build is
statically linked; system wlroots libraries are not replaced.

Local patches provide:

- Windows 11 frames: rounded corners for floating windows (client content and
  caption clipped, maximized/tiled/fullscreen windows square), a 1px outline and a
  soft shadow; 30px normal / 23px maximized titlebars, 46px-wide button targets,
  independently centered 10px SVG glyphs and hover/pressed caption backgrounds,
  including the red Close button. Maximized and tiled windows have no border.
- `outlineFrame="yes"` window rules for selected client-decorated apps: outline,
  shadow and rounded content without another titlebar.
- Fractional scene geometry: `wlr_scene` keeps floating-point logical positions
  and extents until framebuffer projection, so native fractional-scale buffers are
  not resampled merely because a window moves. Border rects follow the client's
  projected edges, avoiding one-pixel gaps or overlaps at fractional scales. See
  [the rendering contract](labwc-fractional-scaling.md).
- Window open/close/minimize/maximize animations, the native window overview,
  opt-in late repaint (`compositorRenderBudget`, `clientRenderBudget`), opt-in
  independent DRM cursor updates and keyboard focus kept during move/resize.

### Rounded frames and animations again (pkgrel 45)

Rounded corners, shadows and outline-only frames are rebuilt on analytic
rounded-rect shapes evaluated by one GLES2 shader in the normal output pass: no
corner groups, offscreen passes, coverage rings or corner images. Only the corner
squares and the outline/shadow ring are shaded; window interiors keep the plain,
unblended path, and a rounded window costs the same as a square one in
`wfde-move-bench`. Resizing a rounded, shadowed window renders about 5x faster than
the release-30 implementation. Shadows are one rect per window and state instead
of eight textured buffers. Without GLES2 (pixman, Vulkan) frames are square and
shadowless.

Animations advance once per output repaint instead of from an 8 ms timer. Opening
windows fade and slide live, without snapshots; closing, minimizing and the old
half of a maximize use one snapshot each, and the maximize crossfade shows the old
snapshot twice under the live window instead of rendering a blended buffer per
frame.

Theme assets live in `data/labwc/themes/{WFDE,WFDE-Dark}/labwc/` and install under
`/usr/share/themes/`. Light/dark mode follows GSettings; custom themes are kept.
Segoe UI is requested when available; fontconfig supplies a fallback otherwise.
Shadows use labwc's native size/color model, not windeco's exact blur/offset.
Pkgrel 6 antialiases client corners and outlines on GLES2/Pixman SDR outputs,
compositing only small corner tiles. Native SSD top corners remain unchanged.
Vulkan, HDR and unsupported formats retain hard clipping; input retains its
pixel-centre policy. Separate capture trees may not reproduce these masks.

### Fractional geometry and physical outlines

Pkgrel 17 extends bundled `wlr_scene` to preserve floating-point logical positions
and extents until framebuffer projection. Native fractional-scale buffers no longer
need resampling merely because a window moves. Client clipping, damage, input and
animation snapshots follow that geometry; labwc retains fractional placement through
resize/restore, single-axis maximize, unsnap resistance and output-layout changes.

Compositor outlines use `floor(nominal_width * output_scale)` physical pixels:
nominal 1px stays 1 physical pixel from 100% to below 200%, then becomes 2 pixels. SSD captions,
outline-only CSD and rounded corners share physical boundaries. Client-owned CSD
strokes and genuinely scaled client buffers can still require filtering.

A private AMD-DCC-only asynchronous corner-composition submission boundary addresses
an observed compressed-output blending issue. It adds no CPU wait or full repaint;
its performance cost is unmeasured. See [implementation contract, regression commands
and limits](labwc-fractional-scaling.md). No live profile or new setting is required;
the separate 0007 shadow repair remains excluded.

### Removed performance inspector

Compositor pkgrel 18 removes the experimental inspector backend, GUI, action and
built-in shortcut. WFDE pkgrel 19 drops the preset binding and removes only its
exact obsolete form during normal profile initialization, preserving custom
bindings. Recorded CSV files are not deleted. The package now applies patches
0001–0006 and 0009; scheduler default `maxRenderTime=0` is unchanged.

### Window motion and snapped frames

Pkgrel 15 retains 20 logical pixels of entrance travel and 250 ms slide timing
without scaling. Fade-in uses independent circular ease-out. Unmaximize enters from
above; normal opening, maximize and minimize-restore still enter from below.
Close/minimize remain 120 ms. Maximize/unmaximize retain the old decorated
image until accepted new geometry arrives, then blend old/new premultiplied
contents with complementary weights over the same 250 ms. Opaque overlap stays
opaque rather than exposing the desktop. The old image moves upward over
120 ms and stays at that offset until the blend ends; live content refreshes
on damage. Normal opening, minimizing and restoring are otherwise unchanged.

Pair blending allocates a bounded intermediate each active tick. Large windows
can hit the shared snapshot limit and skip the effect; native GPU smoothness
and deadline margin still need hardware testing. Package 13 and commit `a8e7920`
retain the separately committed 20-pixel-only behavior for rollback.

Close/minimize tails now occupy a per-workspace band above their matching window
layer, so raising the next focused window cannot hide the exit animation. Higher
window layers, popups, panels and lock surfaces retain their ordering; tails remain
noninteractive and disappear with their workspace.

Snapped windows have square corners, no outline or external resize border;
native captions/buttons remain. Unsnap restores the floating borders.
The existing **Animation effects** accessibility preference controls motion;
`<core><windowAnimations>no</windowAnimations></core>` also disables it.
Vulkan/HDR/unsupported targets skip motion safely. Input stays at committed
geometry, so it can briefly differ from the translated visual during opening.

See `packaging/arch-labwc/README.md` for source pins, patch names, package version
and reproducible checks. Old `labwc-pr3767` package archives are historical build
artifacts, not sources for the current package. Building does not install them.

### Upgrading earlier palette overrides

Earlier experimental builds wrote unmarked entries into
`~/.config/wfde/labwc/themerc-override` (or `$WFDE_LABWC_CONFIG/themerc-override`).
They cannot be distinguished safely from intentional user overrides, so they are
kept. An upgrade alone may therefore retain the old colors. New generated
entries carry ownership markers; changing themes removes only unchanged owned
entries, preserving user edits.

To adopt the new palette, **copy the override file to a backup first**. Review
and remove only confirmed legacy-generated palette entries, not the whole file:
`window.{active,inactive}.{title.bg.color,border.color,label.text.color,button.unpressed.image.color}`,
`osd.{bg.color,border.color,label.text.color}`, and
`osd.window-switcher.style-{thumbnail,classic}.item.active.{border.color,bg.color}`.
Keep intentional overrides, other settings and comments. Next WFDE login seeds
marked defaults for WFDE/WFDE-Dark; custom themes get no generated palette.

## Displays and kanshi

WFDE owns `~/.config/wfde/labwc/outputs.kanshi`; it never changes
`~/.config/kanshi/config`. The session starts a private managed kanshi instance
through `wfde-kanshi.service` or the non-systemd session lifetime supervisor.
Confirmed configurations are saved as profiles for their connected topology.

Display previews must first stop and wait for that exact managed kanshi child,
so its automatic profiles cannot fight the preview. Unrelated display managers
must be stopped separately; WFDE never kills another kanshi instance. Output enumeration/test/apply
uses native output management. An independent helper owns preview timeout and
rolls back when the Settings client disconnects; Keep persists the accepted
layout before automatic management resumes. Failed application/rollback must be
reported, not treated as success. VRR is tested against the compositor/hardware;
protocol support alone does not establish hardware acceptance.

**Recovery limit:** this is not a compositor-owned atomic transaction. A killed
watchdog/compositor, rejected rollback or partial compositor commits can prevent
recovery. Keep a known-good session and recovery path available. If the watchdog
fails, automatic profiles may remain paused rather than racing a pending revert.

## Decorations, outlines and Alt+Tab

Settings manages outline selection with explicit application IDs or supported
glob patterns. Native matching is case-insensitive. Exact IDs escape glob
metacharacters; unrelated labwc rules are preserved. A matching CSD app keeps its
own titlebar; the compositor adds only the outline/corners/shadow. The outline
picker API from Wayfire is not available; selection does not pretend to pick a
window using unsupported IPC.

Alt+Tab uses labwc's native thumbnail OSD, with a readable title, matched
light/dark palette and accent selection. Preview/outline side effects are
disabled by default. This remains window switching. The fork's separate
[native overview](labwc-overview-port.md) supplies Task View, with a live window
layout, desktop cards and continuous touchpad swipes. WFDE negotiates support
with the running compositor before exposing the button/settings; stock/older
compositors keep the unavailable fallback. Labwc desktops switch globally across
outputs. HDR/Vulkan outputs refuse overview entry rather than showing blank
previews. See the overview page for safe legacy import and validation limits.

## Session and configuration safety

- Existing `~/.config/wfde/wayfire.ini` and `~/.config/labwc` are not overwritten.
  WFDE uses `~/.config/wfde/labwc` and preserves existing bindings/preferences.
- Shell preferences remain in `~/.config/wfde/shell.json`.
- Environment overrides are parsed data, not executed scripts. Session-owned
  `LABWC_*`, `WFDE_COMPOSITOR`, `WFDE_LABWC_CONFIG` and session identity variables
  cannot be overridden through that file.
- Systemd services are stopped after compositor exit. The non-systemd supervisor
  owns its fallback process group and prevents shell restart after logout.
- Building local packages does not install them or change the live compositor.
  Installing the new package replaces stock labwc or the earlier PR package;
  log out before switching compositor packages.

## Taskbar hover window list

Labwc uses a text-list fallback instead of compositor-rendered thumbnails. Hover
an app icon for 300ms to open its window list; when a list is open, dwell on
another app for 200ms to switch. A 400ms leave grace bridges the taskbar-to-list
gap, and entering the list keeps it open. Passing across a neighboring icon does
not switch immediately. Running-icon clicks retain their normal toggle/cycle
behavior rather than opening or dismissing the list.

Each row activates/restores that exact window; its separate Close button closes
only that window. Titles/state and window additions/removals update while open.
Short groups hug their contents; long titles and large groups are capped to
monitor bounds and scroll as needed. Shrinking back to one row also shrinks the
popup and resets scrolling; the native thumbnail limit does not truncate this list. Opening another flyout/context menu, dragging, unmapping the
anchor/output or losing the backend cancels it. The ordinary non-grabbing GTK
popup stays under session-lock surfaces; hovering does not steal keyboard focus.
Wayfire's existing native preview path is retained when supported.

## Remaining gaps

- Compositor-rendered taskbar hover previews (Task View is now provided by the
  fork's [native overview](labwc-overview-port.md) on supported SDR outputs).
- Per-window workspace metadata/control and geometry unavailable through the
  foreign-toplevel protocol; current-desktop filtering does not invent them.
- Old kinetic animations and custom Wayfire snapping controller (native labwc
  switching/snapping remains available).
- Fully atomic compositor-owned output transactions.

### Caffeine

Caffeine uses logind's **idle-only** inhibitor on labwc. WFDE's combined swayidle
listener watches logind's `BlockInhibited` property and disables its automatic
lock, screen-off and suspend timeouts while that inhibitor exists. Manual Lock
and configured before-sleep handling remain active. The new package requires
swayidle 1.9.1 or newer, whose behavior was checked against its source.

No compositor patch, sleep inhibitor or lid-switch inhibitor is used. Turning
Caffeine off, losing its inhibitor or exiting the shell releases the owned FD;
settings and battery changes do not bypass an active inhibitor. WFDE starts
swayidle with `-C /dev/null`, keeping unrelated swayidle config out of this
managed session. Other independently running idle daemons are outside this
control path.

Inhibition does not undo commands already dispatched, unlock an existing lock
screen, or unconditionally wake an already powered-off display. Manual sleep
and lid-close policy are unchanged. Logind failure leaves Caffeine off with an
error.

The choice persists in `~/.config/wfde/shell.json` (`power.caffeine`): the shell
re-acquires the inhibitor at login, retrying five times two seconds apart while
logind or the compositor are not ready, and again after a lost inhibitor. A
failed enable is not remembered; exiting the shell releases the inhibitor but
keeps the choice.

Automatic screen power-off uses swayidle plus `wlopm`. Logout requires a verified
inherited labwc PID/session identity; ad-hoc launches without `XDG_SESSION_ID`
should exit their disposable compositor directly. The kernel's ` (deleted)`
executable suffix after a package upgrade is accepted without dropping the UID,
session or pidfd checks. This case has an isolated logout regression test.

## Checks

Overview release (compositor pkgrel 23 / WFDE pkgrel 22): 225 discovered WFDE
tests (219 passed, 6 skipped), 15/15 WFDE Meson tests, 12/12 compositor Meson
tests and package gesture/layout/handler checks passed. Clean compositor archive
extraction/patching/build and both package builds passed. The staged stripped
compositor passes all 18 headless overview cases on Pixman and all 18 on GLES2,
including lock/output destruction, rounded rendering, desktop DND, focus recovery,
capability policy and adjacent-output clipping. Proxy tests cover ownership,
budget release, downsampling and fractional transforms; live gesture protocol
routing, sanitizer handler checks and a real native-helper handshake also pass.
No packages were installed. Hardware gesture feel/explicit-sync timing remain
unverified; see [overview validation and limits](labwc-overview-port.md).

Solid-backdrop follow-up (compositor pkgrel 24): 12/12 compositor Meson tests
pass, the regenerated overview patch applies cleanly to a clean source extraction,
the package builds, and the stripped package binary passes all 18 Pixman overview
smoke cases. GLES2 was not re-run at that check (no DRM render node was available).
No packages were installed.

Efficient-overview follow-up (compositor pkgrel 25): 12/12 compositor Meson tests
pass, the regenerated overview patch applies cleanly to a clean source extraction,
the package builds, and the stripped package binary passes all 18 Pixman and all
18 GLES2 overview smoke cases. An idle overview now stops repainting, motion is
paced to the output's fractional refresh, and live-preview snapshots scale from
60 Hz to 30 Hz with the number of visible windows. In a private 2880x1800@120 Hz
Pixman benchmark with six clients on a square-corner test theme, overview idle
CPU fell from 16.5% to 0.0-0.5% of one core; one 120 fps live client cost 10.5%
and six cost 26.4% (down from 37%). No packages were installed.

Selection/GLES2 follow-up (compositor pkgrel 26): 12/12 compositor Meson tests
pass, the regenerated overview patch applies cleanly to a clean source
extraction, the package builds, and the stripped package binary passes all 18
Pixman and all 18 GLES2 overview smoke cases. Overview selection now commits
activation at close start, including an immediate raise/focus and a minimized
restore without the regular window animation. Card corners stay square while
the card scales, and content snapshots pause during motion. In a private
2880x1800@120 Hz hardware GLES2 benchmark (radeonsi, six clients, radius 8),
animation CPU fell from about 29% to 7% of one core and sampled dropped output
frames fell from 102 to 14. No packages were installed.

Workspace-slide follow-up (compositor pkgrel 27): 12/12 compositor Meson tests
pass, the regenerated overview patch applies cleanly to a clean source
extraction, the package builds, and the stripped package binary passes all 18
Pixman and all 18 GLES2 overview smoke cases. Card rows use a quarter-scale
wallpaper while sliding, with the full-resolution copy restored at rest; frame
callbacks pause with content snapshots. A hardware-GLES2 2880x1800@120 Hz switch
benchmark drops from 18-22 ms output frames to about 10 ms. No packages were
installed.

Updated artifacts:

- `packaging/arch-labwc/labwc-wfde-0.20.2-27-x86_64.pkg.tar.zst` (smooth workspace slides)
- `packaging/arch-labwc/labwc-wfde-0.20.2-26-x86_64.pkg.tar.zst` (overview activation/GLES2)
- `packaging/arch-labwc/labwc-wfde-0.20.2-25-x86_64.pkg.tar.zst` (efficient overview)
- `packaging/arch-labwc/labwc-wfde-0.20.2-24-x86_64.pkg.tar.zst` (solid overview backdrop)
- `packaging/arch-labwc/labwc-wfde-0.20.2-23-x86_64.pkg.tar.zst` (blurred backdrop)

Do not install the earlier WFDE pkgrel 11 validation artifact: its display-helper
install path was wrong. Labwc pkgrel 1 also had an XWayland outline-reload bug
fixed in pkgrel 2. Earlier archives are retained locally, not recommended builds.
Neither updated package was installed by this work.

Compositor pkgrel 8 passed five Meson tests, 192 isolated GL/Pixman AA reference
scenes across four scales and eight output transforms, and the existing
corner/native-frame/XWayland smokes. New Pixman/GLES2 protocol tests cover window
lifecycle, delayed/constrained configure replies and concurrent snapshot handoff;
strict sanitizer checks passed. Native SSD top assets remain unchanged.
Pkgrel 9 repeats the clean build, five Meson tests, focused sanitizers and both
motion protocol tests with explicit entrance-direction and gentler-alpha checks;
unchanged native/AA matrix evidence is reused from pkgrel 8.
Pkgrel 14 additionally passed 640 pair-reference cases across four scales and
all eight transforms, both protocol smokes and strict sanitizers; the 192 AA
cases and three native/frame/XWayland smokes were rerun on identical source.
Snapshots and corner passes add rendering work; native GPU stress, multi-output/
fractional-scale motion and the existing 2 ms experimental repaint budget need
separate hardware calibration. Scheduler code and default 0 remain unchanged.

WFDE pkgrel 16 validation: 200 discovered tests (194 passed, 6 skipped), all
12 Meson tests, staged installation and the Arch package build passed. Private
pointer and real-backend checks verified hover timing, live rows, bounded scrolling,
exact-ID activation/close and list persistence during running-icon clicks. Real
swayidle/private-logind smoke checks passed automatic inhibition, manual actions,
config/battery restarts, FD-loss recovery and idle-only inhibitor requests.
A private
headless desktop smoke rendered all 24 Settings pages and Start, then moved a
synthetic output from x=0 to x=80 and reverted it to x=0 through the native
watchdog with a real managed kanshi process. The saved profile was unchanged.
Native Alt+Tab was exercised with a private virtual keyboard in both themes;
thumbnail/title/selection rendering was verified and window geometry stayed unchanged.

Use private/headless compositors, config directories and D-Bus sessions. Never
run output-changing checks against the live desktop. Unit tests and headless
Pixman rendering do not establish physical GPU, multi-monitor, physical fractional-scale display,
all real-world XWayland application behavior, real-device acceptance or live logout behavior.

Relevant upstream references:

- [Configuration](https://labwc.github.io/labwc-config.5.html)
- [Actions](https://labwc.github.io/labwc-actions.5.html)
- [Theme](https://labwc.github.io/labwc-theme.5.html)
- [Kanshi configuration](https://man.archlinux.org/man/kanshi.5.en)
- [Kanshi controls](https://man.archlinux.org/man/kanshictl.1.en)
