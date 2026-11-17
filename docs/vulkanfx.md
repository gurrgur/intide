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
`pkg-config --print-requires wayfire` for `wlroots-vkfx`.

## Arch package defaults

`wayfire-wfde 0.11.0-3` enables VulkanFX and bundles the upstream-pinned
wlroots-vkfx source/library, headers and pkg-config metadata. No separate fork
package is needed, and stock `wlroots0.20` can remain installed for other
compositors. The fork archive is checksum-verified, Vulkan shader tools are
build dependencies, and a Vulkan driver is a runtime dependency.

`wfde 0.1.0-27` requires that compositor package and refuses to build against a
plain Wayfire pkg-config dependency. Its package build wipes the old Meson
configuration to avoid retaining stock-wlroots dependencies across an upgrade
that leaves Wayfire's upstream version unchanged. Build/install in order:

```sh
(cd packaging/arch-wayfire && makepkg -si)
(cd packaging/arch && makepkg -si)
```

If both packages are already built, install them together:

```sh
sudo pacman -U packaging/arch-wayfire/wayfire-wfde-0.11.0-3-x86_64.pkg.tar.zst \
  packaging/arch/wfde-0.1.0-27-x86_64.pkg.tar.zst
```

Rebuild any third-party Wayfire plugins against the new compositor ABI too.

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

The packaged session defaults to `WLR_RENDERER=vulkan` when compiled against
VulkanFX. No environment-file edit is needed. An inherited nonempty value or an
explicit value in `~/.config/wfde/environment` wins. To use the GLES escape hatch:

```sh
# ~/.config/wfde/environment
WLR_RENDERER=gles2
```

Start a new session after installing the packages or changing this setting.
Direct/source and Ubuntu builds against non-VulkanFX Wayfire retain a GLES
session default; the Ubuntu compositor recipe has not been converted to the
fork. This keeps those builds working without promising Vulkan effects they do
not compile. There is no silent runtime fallback if the Vulkan driver fails:
choose GLES explicitly if the new session cannot start.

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
also passed. Meson tests passed for both builds; Python suite: 125 tests,
6 existing skips.

The Arch `wayfire-wfde 0.11.0-3` and `wfde 0.1.0-27` packages were also built
without system installation. Their extracted binaries passed the all-eight-plugin
Vulkan smoke test with no stock wlroots loaded. The compositor package advertises
`WF_HAS_VULKANFX=1`; the WFDE session contains the Vulkan default, and its modules
link only `libwlroots-vkfx-0.20.so`, without a temporary-prefix RPATH. Session tests
cover unset/empty defaults and inherited/environment-file overrides.

This validates headless rendering on a real GPU, not a full DRM desktop session.
No Vulkan validation layer was installed. Other GPU drivers, HDR output,
physical multi-monitor presentation and performance parity remain unverified.
Upstream still labels its Vulkan renderer experimental.
