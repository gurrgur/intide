# VulkanFX plugins

WFDE supports Wayfire's VulkanFX build (`-Dvulkan_effects=true`, using
`wlroots-vkfx`) as well as the regular GLES build. Build the plugins against the
same Wayfire installation that will load them. The VulkanFX option is a
**Wayfire** build option, not a WFDE option.

## Renderer and ABI

All eight plugins already draw through renderer-neutral Wayfire APIs:
`wf::render_pass_t`, textures, auxiliary buffers and render-buffer blits.
Decorations/text are uploaded from Cairo, and rounded clipping, blur pyramids,
window snapshots and scene transforms use those same APIs. There are no direct
OpenGL calls or GLES shaders in our plugins to replace with Vulkan pipelines.
`edge-clamp` and `menu-focus` have no rendering path.

WFDE now inherits the wlroots dependency exported by `wayfire.pc` instead of
independently selecting stock `wlroots-0.20` / `wlroots-0.19`. This is essential:
a VulkanFX Wayfire exports `wlroots-vkfx-0.20`; linking stock wlroots too can load
two incompatible implementations into the same compositor process. The managed
config backend and C++ tests use the same exported dependency.

Installing `wayfire-git` alone does not guarantee VulkanFX is enabled. Inspect
`WF_HAS_VULKANFX` in that installation's `wayfire/config.h`, and check
`pkg-config --print-requires wayfire` for `wlroots-vkfx`. The repository's
existing `wayfire-wfde` PKGBUILD does **not** enable VulkanFX by default.

## Build against an isolated VulkanFX installation

Build/install upstream Wayfire with `-Dvulkan_effects=true` and its matching
wlroots-vkfx. Keep it in a separate prefix when testing; no system compositor
replacement is needed. For example, after installing to `/opt/wayfire-vulkanfx`:

```sh
export PKG_CONFIG_PATH=/opt/wayfire-vulkanfx/lib/pkgconfig
export LD_LIBRARY_PATH=/opt/wayfire-vulkanfx/lib
meson setup build-vulkanfx --prefix=/usr
meson compile -C build-vulkanfx
meson test -C build-vulkanfx --print-errorlogs
```

Adjust `lib` to the prefix's actual library directory. Do not reuse a build
directory configured against another Wayfire ABI. Install both the matching
compositor and plugins together for normal use; never install plugins linked
to a disposable test prefix into an unrelated system compositor.

To select Vulkan in a WFDE session, add `WLR_RENDERER=vulkan` to
`~/.config/wfde/environment`, then start a new session. Building against VulkanFX
does not force Vulkan at runtime, and the same plugins can run with GLES.

## Rendering regressions

These tests create private headless sessions and synthetic clients, not windows
in the running desktop. Select the compositor, plugin build and renderer:

```sh
export WFDE_TEST_WAYFIRE=/opt/wayfire-vulkanfx/bin/wayfire
export WFDE_TEST_BUILD_DIR="$PWD/build-vulkanfx"
export WFDE_TEST_RENDERER=vulkan
python tests/bundled_plugins.py
python tests/kinetic_overview.py
python tests/native_task_preview.py
python tests/snapping.py
```

Keep the `PKG_CONFIG_PATH` and `LD_LIBRARY_PATH` from the build when using an
isolated prefix. The tests verify Vulkan initialization and reject loaded stock
wlroots or a mixed stock/vkfx runtime. They also check that our modules came from
the selected build directory. With the overrides unset, GLES/system-Wayfire
remains the default. `snapping.py --build-dir` still overrides the build path.

Preview pixel-alpha checks account for Vulkan's linear-light compositing and
for the fading card drawn over fading chrome. Uncompressed PNG captures keep
capture overhead small enough to sample the existing 120 ms dismissal; the
assertions and animation timings are not relaxed.

## Observed validation

Tested against upstream Wayfire `669bbe3647e798898982a2ff2cb172b6f626c12b`
and its pinned wlroots-vkfx `4c89d4b687826641b37e65441ad1cdd1eca40551`,
with VulkanFX enabled in an isolated prefix. Vulkan rendering used an AMD Radeon
780M (RADV). All four rendering regressions above passed, including native
preview lock/unmap/hotplug cleanup, snapping transactions and overview/kinetic
ownership. GLES bundled-plugin, overview/kinetic and native-preview regressions
also passed. Meson tests passed for both builds; Python suite: 120 tests,
6 existing skips.

This validates headless rendering on a real GPU, not a full DRM desktop session.
No Vulkan validation layer was installed. Other GPU drivers, HDR output,
physical multi-monitor presentation and performance parity remain unverified.
Upstream still labels its Vulkan renderer experimental.
