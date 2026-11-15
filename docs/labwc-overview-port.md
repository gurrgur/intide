# Native labwc overview

WFDE's Wayfire `plugin/overview` has been ported into the private labwc fork.
The legacy plugin remains reference code; labwc does not load it. The packaged
implementation is `packaging/arch-labwc/0011-overview.patch`.

## Ownership and behavior

Overview is compositor-owned: rendering, window geometry, workspace membership,
input grabs and touchpad gestures cannot be implemented from foreign-toplevel
metadata alone. No GTK screenshot grid, synthetic keyboard input or global
libinput daemon is involved.

- `ToggleOverview` opens on the pointer output or closes the existing overview.
  WFDE seeds Super+W and Super+Tab only after the running compositor advertises
  support, and does not overwrite conflicting/custom bindings.
- Live decorated window snapshots spread into a workspace card; neighboring
  desktop cards peek in. The backdrop is a solid surface color from the active
  light/dark theme, while cards keep the captured wallpaper. Hover highlights
  and labels a window.
- Arrow keys select; Enter/Space activates; Escape dismisses. Left click
  restores/focuses the chosen window; optional middle click requests close.
  Activation is committed when the selection is made: the target desktop is
  switched, the window is raised/focused and a minimized window is restored
  without the regular minimize animation, while the exit animation runs over
  already-active content.
  Drag a preview between cards to move its window. Touch follows pointer-style
  activation/dragging; modal input does not pass to applications or panels.
- Three-finger up/down follows opening/closing progress. Horizontal swipes move
  between adjacent desktops without wrapping. Direction, finger count and
  horizontal switching are configurable. Nonmatching gestures remain client input.
- Windows are not resized/reconfigured to make previews. Closing restores live
  scene rendering; minimized inclusion does not itself restore a window.
  A minimized client without pixels uses an explicit placeholder.

**Desktop scope:** labwc desktops are global, unlike Wayfire's per-output
workspace sets. One modal overview is shown on one output at a time; switching
its desktop changes the desktop on every output. The stage is clipped to its
output, including negative/nonzero output origins.

## Rendering and safety contract

`labwc/src/overview.c` owns scene proxies and modal state;
`overview-layout.c` contains pure layout logic;
`include/input/overview-gesture.h` contains the GNOME/Wayfire-derived tracker.
Private wlroots helpers retain shared snapshot images with bounded allocation,
explicit-sync ownership and independent presentation buffers. Original window
geometry, clipping and stacking remain compositor data.

An opaque stage covers live windows without taking their render-suppression
state, so existing window animations keep their ownership and closing reveals
normal rendering. View lifecycle, output changes, configuration reload, renderer
destruction and
session locking cancel or refresh the overview. Session lock cancels it before
saving/restoring lock focus. Pointer, keyboard, touch and tablet routing remain
modal; a claimed gesture cancels any already-forwarded client sequence.

Rendering is event-driven. The tick runs at the output's fractional frame
interval while opening, closing, dragging, gesturing or streaming content, and
backs off to 50 ms once settled. Content snapshots and client frame callbacks are
capped at 60 Hz for one or two visible windows and at 30 Hz as more windows are
shown; cards outside one screen of look-ahead keep their last proxy until they
are about to become visible. Content snapshots are skipped while opening,
closing, dragging or gesturing. Repeating an unchanged rounded-shape update no
longer damages the scene, so an idle overview does not repaint. Card corners
remain rounded during animation and gestures; wallpapers stay at full capture
resolution throughout motion.

On capable GLES2 renderers, the card fill and captured wallpaper layers are
composed once into a full-resolution opaque texture. Native-phase nearest copies
preserve captured pixels; capture margins are cropped to the output. Each card
then draws as one textured quad with rounded clipping in the fragment shader,
using the same 8×8 boundary coverage as the old corner producer. Moving/scaling
cards no longer builds CPU coverage masks or submits offscreen corner passes.
Ordinary texture shaders are unchanged. Pixman, GPUs without fragment highp,
and capture/import failures retain the original full-quality rounded-group path.

Snapshot support is limited to the fork's **SDR Pixman/GLES2 paths**. HDR,
Vulkan and unsupported formats refuse entry rather than hide windows or pretend
to provide an unimplemented live-transform fallback. Capability negotiation
reflects usable snapshot outputs; an explicit unsupported output can still reject
a request even when another output supports overview.

The existing `windowAnimations` setting and desktop `enable-animations`
preference control settling/decorative animation. Direct finger tracking stays
available with reduced motion.

## Configuration and shell integration

The private native XML contract is:

```xml
<core>
  <overview>
    <enabled>yes</enabled>
    <includeMinimized>yes</includeMinimized>
    <middleClickClose>yes</middleClickClose>
    <fingers>3</fingers>
    <invert>no</invert>
    <workspaceSwipe>yes</workspaceSwipe>
  </overview>
</core>
```

`fingers` accepts 2–5. All other fields are booleans. Defaults match the example;
WFDE does not write behavioral defaults over existing preferences. Settings →
System → Multitasking exposes enable plus the five behavioral controls only when
the running compositor implements them. Palette/geometry follow the theme;
physics remain internal rather than becoming another settings page.

`native/protocols/wfde-overview-v1.xml` advertises implemented/enabled flags and
accepts tokenized, output-specific toggle requests. `wfde-labwc-helper` bridges
these to `wfde/overview-toggle` JSON. Requests receive acceptance or an explicit
error and are never replayed after disconnect/timeout. The compositor applies
session-lock, input-inhibition and privileged-interface policy. No geometry,
workspace metadata, arbitrary actions or taskbar preview API is added.

The Task View button is capability-gated, including reconnect and policy changes.
Stock/older compositors keep the unavailable fallback. Native Alt+Tab and
text-list taskbar hover previews are unchanged.

### Optional legacy import

The Wayfire library-quarantine tool `wfde-migrate-plugins` is unchanged. Import is
a separate explicit action, never an automatic modification of old Wayfire data:

```sh
wfde-import-overview ~/.config/wfde/wayfire.ini --dry-run
wfde-import-overview ~/.config/wfde/wayfire.ini
# Optional alternative initialized profile:
wfde-import-overview SOURCE --destination /path/to/profile
```

The running compositor must advertise support. Import reads `[overview]`,
translates supported behavior and unambiguous keyboard activators, preserves
custom destination values/bindings and leaves the source INI untouched.
Unchanged WFDE-owned default bindings can be replaced by imported bindings.
Conflicts, unsupported keys and skipped activators are reported; unsupported
values cause exit status 2 rather than false success. Destination writes have an
exclusive, mode-0600, content-addressed `rc.xml.overview-SHA.bak` backup.
Dry runs create neither writes nor backups. Review the result before explicitly
reconfiguring/restarting labwc; import itself does not reload the live compositor.

## Validation and remaining limits

All compositor tests use private runtime/config directories and headless outputs.
Never point output-changing or synthetic-input checks at the live desktop.

```sh
meson compile -C build-labwc-fork
meson test -C build-labwc-fork --print-errorlogs
python3 packaging/arch-labwc/smoke-overview.py \
  --binary build-labwc-fork/labwc --output dev/share/overview-validation
meson test -C build-labwc --print-errorlogs
python3 -m unittest discover -s tests -p 'test_*.py'
```

The smoke harness builds real xdg-shell clients and private input/control clients;
its artifacts retain screenshots and logs. Virtual-pointer cannot generate
libinput swipes or touch, so deterministic tests exercise the real gesture/touch
handlers with fake wlroots events, separately from live pointer/keyboard tests.
Package checks also cover pure gesture physics and pathological layout bounds.

Final release checks: 225 discovered WFDE tests (219 pass, 6 skip), 15/15 WFDE
Meson tests, 12/12 compositor Meson tests and package layout/gesture/handler checks
pass. Both package builds pass. The clean-built, stripped compositor package
passes 18/18 smoke cases on Pixman and 18/18 on GLES2. Proxy checks pass Pixman
and GLES2, Pixman Valgrind reports zero errors/lost allocations, and handler
ASan/UBSan checks pass. The real native helper negotiates/toggles against a
private compositor. See [package notes](../packaging/arch-labwc/README.md) for
artifact paths and source identity.

Solid-backdrop follow-up (compositor pkgrel 24): the overview backdrop is now
the active light/dark theme surface instead of a blurred wallpaper snapshot;
desktop cards keep their captured wallpaper. The regenerated patch applies
cleanly to a clean source extraction, 12/12 compositor Meson tests pass, the
package builds, and its stripped binary passes 18/18 Pixman smoke cases. GLES2
was not re-run because no DRM render node was available.

Efficient-overview follow-up (compositor pkgrel 25): motion is paced to the
output's fractional refresh, idle ticks back off, unchanged rounded shapes are
no-ops, off-screen cards are not captured, and content snapshots scale from
60 Hz to 30 Hz with the number of visible windows. In a private 2880x1800@120 Hz
Pixman benchmark with six clients on a square-corner test theme, overview idle
CPU fell from 16.5% to 0.0-0.5% of one core; one 120 fps live client cost 10.5%
and six cost 26.4%, down from 37%. The regenerated patch applies cleanly to a
clean source extraction, 12/12 compositor Meson tests pass, the package builds,
and its stripped binary passes 18/18 Pixman and 18/18 GLES2 smoke cases.

Selection/GLES2 follow-up (compositor pkgrel 26): overview selection is
committed at close start, including immediate raise/focus and a minimized
restore without the regular window animation. Card corners are square only
while the card scales, and content snapshots pause during motion. In a private
2880x1800@120 Hz hardware GLES2 benchmark (radeonsi, six clients, radius 8),
animation CPU fell from about 29% to 7% of one core and the 102 dropped output
frames in the sampled run fell to 14. The regenerated patch applies cleanly to a
clean source extraction, 12/12 compositor Meson tests pass, the package builds,
and its stripped binary passes 18/18 Pixman and 18/18 GLES2 smoke cases.

Workspace-slide follow-up (compositor pkgrel 27): card wallpapers swap to a
quarter-scale motion copy while the row slides, and frame callbacks pause with
content snapshots. A hardware-GLES2 2880x1800@120 Hz switch benchmark drops from
18-22 ms output frames with full-resolution wallpapers to about 10 ms, close to
the no-wallpaper baseline. The patch applies cleanly to a clean source
extraction, 12/12 compositor Meson tests pass, the package builds, and its
stripped binary passes 18/18 Pixman and 18/18 GLES2 smoke cases.

Direct-quad follow-up (unbuilt compositor pkgrel 28): both visual shortcuts above
are reverted. Full-resolution backgrounds are composed once and GLES2 clips each
card directly in the fragment shader, retaining 8×8 antialiasing without offscreen
corner producers. The controlled scene benchmark reduces opening/scaling render
cost from 3.743 to 0.764 ms median on Radeon 780M. In separate full-compositor
120 Hz headless runs bracketed by stable baselines, opening cadence improves from
12.66–12.76 to 8.42 ms median, and CPU from 40% to 10% of one core. These measure
different things; neither is a physical-display latency guarantee. Commands and
full results are in [the package notes](../packaging/arch-labwc/README.md).
The direct route is debugger-confirmed; 13/13 GLES2 tests and 18/18 smoke checks
on both GLES2 and Pixman pass. No package was installed or live session changed.

Physical touchpad/tablet feel, real GPU explicit-sync/deadline margin, HDR/Vulkan
support and all real-world XWayland applications are not established by headless
tests. Capture trees may show overview proxies rather than normal windows; no
screencopy/ext-image capture-parity promise is made. Large live previews consume
bounded snapshot memory and rendering time; software-renderer results are not
hardware calibration.

Building never installs or changes the running compositor. Keep compositor
pkgrel 26 and a working alternative session for rollback; log out before changing
the installed compositor binary.
