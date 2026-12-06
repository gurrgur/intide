# Ubuntu 26.04 amd64 packages

The default build produces the current **labwc-based WFDE session**:

| Package | Version | Source |
| --- | --- | --- |
| `labwc-wfde` | `0.20.2+wfde-<pkgrel>~wfde26.04.1` | pinned labwc/wlroots 0.20.2 archives + `0001-wfde.patch` exported from `labwc/` at build time, including local edits |
| `wfde` | `0.1.0+wfde51` | tracked files from this checkout, including local edits |
| `swayidle` | `1.9.1-0wfde1~26.04.1` | pinned upstream release; logind bus-processing fix missing from Ubuntu's 1.9.0 |

`labwc-wfde` is the in-tree `labwc/` fork as one patch over the pinned
archives. Every build exports that patch from `labwc/` as it is (tracked files
with local edits plus untracked, non-ignored ones), so a build always has the
latest fork changes; the committed `packaging/arch-labwc/0001-wfde.patch` is only
used by the Arch package. The fork has square frames, fractional geometry, the
native overview, keyboard focus kept while dragging and opt-in independent DRM cursor updates
(`WLR_DRM_ASYNC_CURSOR=1`). It needs no Ubuntu-side maintenance: its version
`<pkgver>+wfde-<pkgrel>~wfde26.04.1` comes from `packaging/arch-labwc/PKGBUILD`,
and the build adds the changelog entry for a new `pkgrel` itself. The orig holds
only the pinned labwc/wlroots archives (upstream `0.20.2+wfde`, distinct from the
published `0.20.2` patch-series orig); the fork patch and checks are in `debian/`. It
statically links its patched wlroots; no private wlroots shared library, headers
or pkg-config files are installed. It provides/replaces stock `labwc`.
WFDE now depends on `labwc-wfde`, not Wayfire or the previous wlroots backport.
The swayidle backport preserves WFDE's existing lock/inhibition requirements.
The old Wayfire packaging directories and existing archives are retained, but
are not built or required by this workflow.

## Build

Requires Docker or Podman on the build host. The default target is
`ubuntu:26.04`; build on amd64 for the packages documented here.

```sh
cd packaging/ubuntu
./build.sh             # build WFDE; rebuild labwc-wfde/swayidle only if their sources changed
./build.sh --rebuild   # also rebuild both dependencies from clean pinned sources anyway
```

The container installs build dependencies and runs package checks. Nothing is
installed on the host. Source archives and patches are checksum-verified;
archives are cached in `cache/`. Binary/source packages and a flat local apt
repository index are written to `out/`. Older artifacts are not deleted.
WFDE uses native source packages (`wfde_<full-version>.tar.xz`), so release
updates do not replace the shared orig referenced by historical `.dsc` files.
Increment `+wfdeN` for each changed WFDE source release; backport orig archives
are deterministic and conflicting published originals are rejected.

### Without a container

On an Ubuntu 26.04 amd64 host, `build-local.sh` runs the same steps natively and
writes to `local/{build,cache,out}` instead of `out/`:

```sh
./build-local.sh               # build; rebuild labwc-wfde/swayidle only if their sources changed
./build-local.sh --all         # install build deps, rebuild everything, install all three
./build-local.sh --install     # rebuild WFDE, install all three current versions
```

`--install-deps` and `--install` use `sudo apt-get`; apt asks before changing
anything. Log out and back in afterwards to run the new compositor. A built
labwc-wfde/swayidle is reused only when its inputs (PKGBUILD, exported patch,
Ubuntu packaging) are byte-identical, so `--all`/`--install` always pick up a
newly exported labwc release or a re-exported patch.

## Install

Copy these three files from `out/` to your **Ubuntu 26.04 amd64** machine:

- `labwc-wfde_0.20.2+wfde-<pkgrel>~wfde26.04.1_amd64.deb` (newest)
- `wfde_0.1.0+wfde51_amd64.deb`
- `swayidle_1.9.1-0wfde1~26.04.1_amd64.deb`

Log out of an existing labwc session before replacing its compositor. From the
directory containing the files, install all three together so apt resolves their
Ubuntu dependencies:

```sh
sudo apt install ./labwc-wfde_0.20.2+wfde-35~wfde26.04.1_amd64.deb \
    ./swayidle_1.9.1-0wfde1~26.04.1_amd64.deb ./wfde_0.1.0+wfde51_amd64.deb
```

`labwc-wfde` conflicts with and replaces Ubuntu's stock `labwc`; review apt's
transaction before confirming. Then select the WFDE session at the login screen.
Do not install the old Wayfire/wlroots `.deb`s merely because they remain in
`out/`. Avoid wildcard installs over all historical package versions.

Alternatively, copy the complete `out/` directory and use its local repository:

```sh
echo "deb [trusted=yes] file:$PWD/out ./" | sudo tee /etc/apt/sources.list.d/wfde.list
sudo apt update
sudo apt install wfde
```

These are locally built, unsigned packages. Builds and dependency checks in the
Ubuntu container do not certify a physical Ubuntu desktop or other Ubuntu releases.
