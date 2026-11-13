# Local labwc-wfde package (Arch Linux)

## Sources and package identity

This build uses **vanilla labwc 0.20.2**, not the animation proof of concept:

| Component | Immutable release commit |
| --- | --- |
| labwc 0.20.2 | `97f28877a343e062f3178d201f0248cd9c2610cf` |
| upstream wlroots 0.20.2 | `d783533489e1f75d6886c2ab5c5960090ef268f8` |

Release tags were resolved through GitHub/GitLab APIs. Both archives, both local patches, and build-time regression sources have SHA-256 checksums in `PKGBUILD`.

`0001-native-frames.patch` adds native frame support and a private wlroots scene-region clipping API. wlroots is statically linked into labwc; no wlroots shared library, headers, or pkg-config file are installed. This avoids exposing a modified system ABI. Meson is forced to use this pinned subproject with downloads disabled. **Neither PR 3767 nor transform-node MR 5482 is included.** Historical source caches and old package archives are retained but are not build inputs.

`0002-late-repaint.patch` adds the opt-in scheduler documented below; the original native-frame patch and both source pins are unchanged.

The real package is **`labwc-wfde`**, version **`0.20.2-4`**, providing `labwc=0.20.2`, conflicting with `labwc` and `labwc-pr3767`. Its real package identity satisfies `labwc-wfde=0.20.2`; it does not rely on the old PR package's incompatible virtual version. Installing it replaces the compositor binary/session entry. The user separately installed pkgrel 3 for native calibration; package builds do not install automatically.

## Build without installing

Use Arch with `base-devel` and the dependencies declared in `PKGBUILD` already available:

```sh
cd packaging/arch-labwc
makepkg --verifysource --force
makepkg --cleanbuild --force --noconfirm
pacman -Qip ./labwc-wfde-0.20.2-4-x86_64.pkg.tar.zst
pacman -Qlp ./labwc-wfde-0.20.2-4-x86_64.pkg.tar.zst
```

Use `--cleanbuild` when rebuilding patched sources. Do not add `-s` or `-i` to a build-only workflow. Four compile jobs are used. Build/cache/package files remain locally ignored. Man pages are disabled because this builder has no `scdoc`; upstream sample docs/config remain packaged.

Built pkgrel 4 diagnostic candidate (not installed by this work):

```text
d44490ffd87d60430c4758426101c25590ddb5eaa21e7f2996b0715a3d1f0aef  labwc-wfde-0.20.2-4-x86_64.pkg.tar.zst
```

Retained pkgrel 3 candidate (subsequently installed by the user):

```text
20658edb395c74054208ce3c0d7b8465360d69bfdb37475804a5f7ad28d8f83a  labwc-wfde-0.20.2-3-x86_64.pkg.tar.zst
```

Retained pkgrel 2 rollback artifact:

```text
5e17a3b290f7245e22b968e401aa4398eddbc73658a67bd6b2a39e4307dff760  labwc-wfde-0.20.2-2-x86_64.pkg.tar.zst
```

### pkgrel 2: Xwayland preference fix

Reconfigure/fullscreen restoration now queries the current Xwayland Motif decoration hints through a backend-specific `view_impl.wants_decorations` callback. All Xwayland decoration decisions use the shared query, preserving `serverDecoration` rule priority. Xwayland no longer falls through the Wayland-only `ssd_preference`/default-server preference during outline reload. Wayland negotiation remains unchanged.

The unchanged pkgrel 1 archive is retained (SHA-256 `f72810eb2d0f9e554cbee3ebd503c831836548d58ebc5f4fea22498fa3f0bd93`). Its Xwayland regression reproduces the unwanted native caption at the first outline-add/reconfigure step; pkgrel 2 passes.

## Experimental late repaint

The new scheduler is **opt-in pending native calibration**. It targets the
client-dispatch → presentation gap measured by the sibling `wl-latency` probe:
labwc median 14.20 ms versus GNOME 7.52 ms, on the same 120 Hz panel at scale 2
with VRR disabled. These were small sequential software-timing runs, not
physical input-to-photon measurements or proof of a scheduler root cause.

Add the setting inside the **existing** `<core>` element of your labwc `rc.xml`
(do not replace the complete file):

```xml
<maxRenderTime>2</maxRenderTime>
```

WFDE's normal configuration path is `~/.config/wfde/labwc/rc.xml`. The value is
an integer render **budget in milliseconds before predicted presentation**, not
a fixed delay. `0` (default) retains the original immediate scheduler. Start with
`2` for a separate test run; smaller positive budgets repaint later but can miss
a refresh and make latency worse. Tune on real hardware with background load,
not from a headless timing result. This global setting is evaluated separately
for each output; no new WFDE settings UI or per-output configuration is added.

The design follows [Sway's repaint scheduling](https://github.com/swaywm/sway/pull/4588):
predict the next refresh from actual presentation feedback, send client frame
callbacks before a deferred repaint, then commit the latest scene near the
deadline. It does not merely move callbacks ahead of the same immediate commit.
Unknown/stale timing and unsafe output conditions retain the immediate path;
VRR and tearing are not enabled by this patch. Existing scene composition,
native frames, cursor-plane handling and private wlroots ABI remain unchanged.

Building does **not** install the package, edit your configuration, or restart
a compositor. Keep the pkgrel 2 archive and a known-good login session available
for rollback. Native A/B validation must compare the same patched binary with
budgets `0` and `2`, matched refresh/VRR/window placement, then repeat in reversed
order. Measure both probe pacing modes and watch missed presentations/discards
and sustained rendering load before adopting a smaller budget.

For each budget, run the sibling probe inside that native labwc session (30
physical clicks, same window placement), changing the output filename:

```sh
cd ../wl-latency
mkdir -p results
./build/wl-latency --samples 30 --timeout 120 --pacing immediate \
  > results/labwc-budget0.csv 2> results/labwc-budget0.log
# After applying maxRenderTime=2 in the same patched compositor:
./build/wl-latency --samples 30 --timeout 120 --pacing immediate \
  > results/labwc-budget2.csv 2> results/labwc-budget2.log
python3 tools/compare.py --warmup 5 \
  budget0=results/labwc-budget0.csv budget2=results/labwc-budget2.csv
```

The `cd` assumes starting at the WFDE repository root. Repeat separately with
`--pacing frame`; do not pool the two policies. Thirty trials are exploratory,
not sufficient for reliable tail estimates. Increasing budget if frames are
missed is safer than reducing it to chase the best median.

No claim of matching or beating GNOME is made until that native test is run.

## Scheduler diagnosis (pkgrel 4)

Pkgrel 4 changes diagnostics, **not scheduling decisions**. With a positive
render budget it counts per-output activity without per-frame logging. Explicit
SIGHUP/reconfigure prints one `labwc-repaint` stderr line per nonempty output
interval and resets counters. Default `0` stays silent. No extra configuration
switch is needed. Summaries contain output/scheduler metadata, not input or
window contents.

After separately installing the diagnostic package and restarting native labwc,
keep the same budget/display settings. From a terminal inside that session:

```sh
labwc --reconfigure  # snapshot/reset previous activity; do not change config
# Run the same 30-click probe, retaining CSV and stderr.
labwc --reconfigure  # snapshot the measurement interval
journalctl --user -b _COMM=labwc --since '5 minutes ago' --no-pager \
  | grep 'labwc-repaint'
```

If this session does not journal compositor stderr, retain the session's own
stderr log instead. The first summary is the reset boundary; the second covers
the test interval. Reconfigure also invalidates the scheduling prediction, so
retain warmup exclusion and never include that operation inside a timed trial.

Interpretation:

- `deferred=0`: no timer was successfully armed. Fallback counters identify the
  first failing guard (`flip`, `vrr`, `tearing`, `config`, `phase`, `deadline`).
  `phase` means invalid/non-DRM timing; `deadline` means stale phase or too little
  remaining time. `armfail` counts attempted timer arming failures.
- `deferred>0` alone is not proof new client pixels were rendered. Check
  `deferredbuffers`, actual buffer commits during timer execution, and `matched`,
  their presentations matched by output commit sequence.
- `missed` counts matched presentations at least half a refresh after the stored
  target. Many misses with successful deferral suggest an insufficient deadline
  margin; that does not identify GPU time or justify lowering the budget.
- `untracked` counts overwritten correlation slots/invalid timestamps; `awaiting`
  is an unresolved slot at snapshot time. Correlation uses bounded storage, not
  an unbounded event history. Counts are output-wide, not per-probe trials.
- `skip_unusable`/`skip_session` mean no repaint was attempted; they are not
  immediate commits. `commits` counts successful output commits, while `buffers`
  counts the subset carrying a buffer.

No guard is removed and no stale presentation phase is extrapolated merely to
make the `deferred` count increase. The native cause remains unproven until these
counters are collected.

## Native caption/theme contract

The separate WFDE package supplies the `WFDE` and `WFDE-Dark` themes; this compositor package does not duplicate their assets or alter user configuration. Native theme files are under `themes/<name>/labwc/` (Openbox theme fallback also remains supported).

New keys, alongside existing native keys:

```text
window.titlebar.height: 30
window.titlebar.height.maximized: 23
window.button.width: 46
window.button.height: 30
window.button.icon.size: 10
window.titlebar.padding.width: 0
window.titlebar.padding.height: 0
window.button.spacing: 0
window.button.hover.bg.color: #0000001a
window.button.close.hover.bg.color: #c42b1c
window.button.pressed.bg.color: #00000033
window.button.close.pressed.bg.color: #c42b1ce6
```

Explicit heights override font-derived caption height, excluding the normal top border. Fully maximized captions use the separate height. Margins, title buffers, button targets, border geometry and shadows use the same effective height; fixed-height SSD buffers are recreated when it changes.

A nonzero `window.button.icon.size` separates glyph size from target size: caption glyphs remain 10×10, with full-caption 46×30 normal /46×23 maximized hit/hover rectangles. Application icons stay 16px, centered in the native left target. Without these new keys, ordinary native themes keep their previous sizing behavior.

Use baked-color glyph-only SVGs, **not full-button hover backgrounds**:

- `iconify-{active,inactive}.svg`
- `max-{active,inactive}.svg`
- `max_toggled-{active,inactive}.svg`
- `close-{active,inactive}.svg`
- Corresponding `_hover` variants before `-active` / `-inactive`.

Existing format precedence remains PNG, SVG, XBM, bitmap fallback. The compositor paints hover/pressed backgrounds independently, using the hover glyph during a press; close pressed glyph opacity is 0.7. Leaving a button cancels its pressed visual. No windeco hover-fade animation is added. Native shadow size/color keys remain supported; no Gaussian-sigma or Y-offset extensions were added.

## Outline-only selected CSD windows

```xml
<windowRules>
  <windowRule identifier="org.example.*" outlineFrame="yes" />
  <windowRule identifier="org.example.Unframed" outlineFrame="no" />
</windowRules>
```

`outlineFrame=yes` wraps a **client-side-decorated** window with native BORDER-only SSD: all-four-corner client clipping, an outside outline, and the normal native shadow policy, **without a native titlebar**. Genuine SSD requests remain FULL; it does not renegotiate away a client's titlebar. Existing `serverDecoration` rules retain their meaning. `outlineFrame=no` opts out. Later matching rules win. Adding/removing these selections applies on compositor reconfigure without restarting the app, including applying deferred selections when leaving fullscreen.

`identifier` matches app_id through `fnmatch(pattern, value, FNM_CASEFOLD)`: shell `*`, `?`, bracket expressions and backslash escapes; case-insensitive, with no pathname/dot restrictions. For literal IDs, escape each `\\`, `*`, `?`, `[` and `]` with backslash, then XML-escape the attribute. Titles and other native rule conditions remain available.

Floating FULL SSD retains native top corners and gains clipped client/border bottom corners. Outline-only CSD rounds all four corners. Radius follows `<theme><cornerRadius>8</cornerRadius></theme>`, reduced by border width for the inner client contour. Maximized/fullscreen and tiled-and-notified/too-narrow states follow the native square-corner policy. Removing SSD clears the mask; Xwayland remaps reapply it.

Clips affect the full client content subtree, render visibility, opaque-region occlusion and input hit testing—not decoration-colored paint over the client. XDG popups have a separate scene tree and are not clipped. Direct scanout is disabled for masked subtrees. Existing external resize grab areas remain available.

## Validation

### Pkgrel 4 diagnostics

Clean temporary-copy checksum verification/build, both Meson tests, and the
rounded-geometry baseline passed. Extracted-binary metadata/dependencies/private
wlroots checks passed. Private headless runtime verified default-0 progress and
silence, budget-2 progress with correct non-DRM phase fallback, SIGHUP interval
report/reset, reload 2 → 0 and output disable/enable recovery. Logs verified
reset rather than cumulative counters. All 24 owned child PIDs were absent
after cleanup; pkgrel 2 and 3 archives were unchanged.

An initial harness assertion rejected a valid discarded trial; that attempt is
retained, the harness was corrected, and the bounded final rerun passed. Pkgrel 3
graphical regressions were reused rather than rerun because styling is unchanged.
Evidence: `/tmp/labwc-pkgrel4-validation.x8040x/REPORT.md`.

**Not verified:** actual DRM defer activation, real timer/commit-sequence deadline
correlation, or any speedup. This build enables diagnosis; it is not a claimed
performance fix and was not installed by the agent.

### Pkgrel 3 candidate

- Source checksum verification and a clean temporary-copy `makepkg` build passed;
  no compiler warnings were observed. Both Meson tests (`wfde-scene-clip`,
  `wfde-repaint`) and the standalone rounded-geometry baseline passed.
- Repaint helper checks cover budget parsing/overflow, fresh/stale timing,
  deadline rounding, default ordering, early callback/coalescing, failed timer
  arming, invalidation and blocked timer-fire progress. They do not exercise
  real DRM event-loop/listener integration.
- Final archive extracted and tested; metadata/dependencies are correct, `ldd`
  has no missing libraries and `readelf` has no shared wlroots dependency.
- Private headless Pixman smoke passed three presented click trials in both
  pacing modes at budgets `0` and `2`, reload `2` → `0`, and output disable/enable.
  These prove fallback progress, **not** deferred DRM timing or performance.
- Existing corners, native-caption/theme/CSD-outline and Xwayland Motif/reload
  regressions passed against the extracted pkgrel 3 binary. All 75 tracked
  child processes were absent after cleanup; no live desktop was modified.
- Two internal read-only reviews found no concrete defect. Build/runtime evidence
  is retained locally at `/tmp/labwc-pkgrel3-validation.PHbwQT/REPORT.md`.

**Native calibration update:** user installed pkgrel 3 and explicitly enabled
`maxRenderTime=2` in their private configuration. The first native 120 Hz,
scale-2, VRR-off test completed 30 trials (25 post-warmup button timings), median
14.05 ms / p95 16.16 ms, versus the earlier pkgrel 2 median 14.20 ms. This is
**not a convincing improvement** and does not establish whether the scheduler
actually deferred or missed its intended refresh. GNOME's earlier matched-VRR
median was 7.52 ms. No package/WFDE default was changed.

**Still untested:** direct evidence of DRM deferred-timer execution, hardware
session pause/resume, VRR/tearing transitions and GPU deadline margin. Native
result artifacts remain in sibling `wl-latency/results/native-labwc-budget2-20261113T190243Z/`.
No native speedup is claimed.

### Existing pkgrel 2 coverage (before late repaint)

Performed against the pkgrel 2 package binary:

- Real clean `makepkg` build and source checksum verification passed, with no compiler warnings.
- `check()`: scene-mask regression passed (buffer/rectangle visibility, all-four hit testing, background occlusion, movement and mask reset); geometry regression passed (bottom/all-four curves, border ring, symmetry, square/tiny/zero geometry).
- `python smoke-corners.py`: isolated headless Pixman rendering passed floating all-four rounded corners and maximized/tiled/fullscreen all-four square corners.
- `python smoke-native-frames.py`: real WFDE assets passed normal 30px/maximized 23px captions, virtual-pointer 46×30/46×23 close targets, 10px vector glyph, red hover and pressed background, both themes' exact active/inactive caption colors, and CSD outline/no-caption clipping with selection added/removed on the **same running client** by reconfigure.
- `python smoke-xwayland-outline.py`: a compiled XCB client paints its own blue caption/green body and requests CSD using Motif hints. On the **same client**, real isolated Xwayland passed outline add/repeated SIGHUP, fullscreen entry/reconfigure/exit with no native caption, outline removal and unselected fullscreen exit. Switching current Motif hints to SSD then back to CSD also passed, including reconfigure. Screenshots distinguish the client's own 24px caption from an unwanted native 30px caption. The final archive's extracted binary was used for this regression.
- Final archive extracted and binary compared byte-for-byte with the smoke-tested binary. `--version` reports `labwc 0.20.2 (+xwayland +nls +rsvg +libsfdo) wlroots-0.20.2`; `ldd` has no missing libraries. `readelf` has no shared wlroots dependency; built symbols contain neither zoom animation nor scene transform-node entry points.

Logs: `makepkg.log`, `src/build/meson-logs/testlog.txt`. Screenshots/logs: `build/pixel-smoke/`, `build/native-smoke/`, `build/xwayland-smoke/`. Optional graphical-smoke dependencies: `foot`, `grim`, `python-pillow`, a C compiler and `wayland-scanner`; the Xwayland test additionally needs `Xwayland`, XCB headers and `xprop` (failure diagnostics only). `smoke-xwayland-outline.py --binary PATH --output DIR` can test an independently extracted archive. Xwayland uses a private `-shm` wrapper, no GPU access, and an empty `xinitrc`; tests wait for initialization/configuration frames before asserting transitions. Helpers connect only to their private runtime sockets, use empty autostart/shutdown/config files, unset inherited display/DBus addresses, and stop their own processes. No sudo, install or live-session changes.

Switcher improvements use existing native thumbnail/classic configuration and theme keys, owned by the separate settings/theme implementation; no second switcher was added here.

## Limits

Clipping uses integer logical-pixel-centre coverage, not antialiasing; borders remain native logical-pixel widths rather than windeco's physical-pixel invariant. Native app-icon/title insets and shadow shape differ from windeco; native size/color shadows are an accepted approximation. Shaded FULL SSD and manually selected border-only modes without `outlineFrame` retain their existing policies. Separate OSD thumbnail/per-view capture trees do not reproduce the new client mask. No clean-chroot, physical GPU/display or fractional-scale runtime test was performed. Xwayland coverage is the isolated software-rendered Motif-hint client, not every X11 toolkit. The upstream cmocka suite was not enabled because cmocka is absent. Package targets this builder's current Arch library ABI.
