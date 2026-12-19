# WFDE package dependencies

The package manifests are the authoritative lists: [Arch PKGBUILD](arch/PKGBUILD)
and [Ubuntu debian/control](ubuntu/wfde/debian/control). Install WFDE through
Pacman or APT so missing required dependencies block installation.

| Role | Arch Linux | Ubuntu 26.04 |
| --- | --- | --- |
| Patched compositor | `labwc-wfde` from `packaging/arch-labwc` | `labwc-wfde` from `packaging/ubuntu/labwc`; build and install the local fork |
| Qt 6 Wayland and KDE palette | `qt6-base >= 6.12` (includes Wayland), plus its QPA headers at build time; WFDE's own platform theme plugin supplies the palette | `qt6-wayland`; `qt6-base-dev` and `qt6-base-private-dev` at build time |
| WFDE Win11 widget style | `union >= 6.8` | Not in the stock archive; WFDE uses the standard Qt widget style with the managed KDE palette |
| Shell and graphical session | Python/GObject, GTK 4, GTK Layer Shell, libadwaita, D-Bus, Xwayland | Same stack; the manifest names the required GObject typelibs explicitly |
| Desktop services and helpers | NetworkManager, BlueZ, PipeWire, WirePlumber, UPower, portals, idle/lock, capture and clipboard tools | Same roles; use the Ubuntu package names in the manifest |
| Build only | Meson, Ninja, Cargo, Wayland scanner and protocols | Same tools plus Debian packaging helpers and development headers |

Power profiles, night light, media controls, Qt 5 Wayland support and other
optional integrations are listed in `optdepends` or `Recommends`/`Suggests`.
labwc-wfde statically links its patched wlroots, so neither distribution needs
a separate wlroots package.
