# Ubuntu 26.04 amd64 packages

The default build produces the current **labwc-based Intide session**:

| Package | Version | Source |
| --- | --- | --- |
| `labwc-intide` | `0.20.2+intide-<pkgrel>~intide26.04.1` | pinned labwc/wlroots 0.20.2 archives + `0001-intide.patch` exported from `labwc/` at build time, including local edits |
| `intide` | `0.1.0+intide51` | tracked files from this checkout, including local edits |
| `swayidle` | `1.9.1-0intide1~26.04.1` | pinned upstream release; logind bus-processing fix missing from Ubuntu's 1.9.0 |

`labwc-intide` is the in-tree `labwc/` fork as one patch over the pinned
archives. Every build exports that patch from `labwc/` as it is (tracked files
with local edits plus untracked, non-ignored ones), so a build always has the
latest fork changes; the committed `packaging/arch-labwc/0001-intide.patch` is only
used by the Arch package. The fork has square frames, fractional geometry, the
native overview, keyboard focus kept while dragging and opt-in independent DRM cursor updates
(`WLR_DRM_ASYNC_CURSOR=1`). It needs no Ubuntu-side maintenance: its version
`<pkgver>+intide-<pkgrel>~intide26.04.1` comes from `packaging/arch-labwc/PKGBUILD`,
and the build adds the changelog entry for a new `pkgrel` itself. The orig holds
only the pinned labwc/wlroots archives (upstream `0.20.2+intide`, distinct from the
published `0.20.2` patch-series orig); the fork patch and checks are in `debian/`. It
statically links its patched wlroots; no private wlroots shared library, headers
or pkg-config files are installed. It provides/replaces stock `labwc`.
Intide depends on `labwc-intide`.
The swayidle backport preserves Intide's existing lock/inhibition requirements.

## Build

Requires Docker or Podman on the build host. The default target is
`ubuntu:26.04`; build on amd64 for the packages documented here.

```sh
cd packaging/ubuntu
./build.sh             # build Intide; rebuild labwc-intide/swayidle only if their sources changed
./build.sh --rebuild   # also rebuild both dependencies from clean pinned sources anyway
```

The container installs build dependencies and runs package checks. Nothing is
installed on the host. Source archives and patches are checksum-verified;
archives are cached in `cache/`. Binary/source packages and a flat local apt
repository index are written to `out/`. Older artifacts are not deleted.
Intide uses native source packages (`intide_<full-version>.tar.xz`), so release
updates do not replace the shared orig referenced by historical `.dsc` files.
Increment `+intideN` for each changed Intide source release; backport orig archives
are deterministic and conflicting published originals are rejected.

### Without a container

On an Ubuntu 26.04 amd64 host, `build-local.sh` runs the same steps natively and
writes to `local/{build,cache,out}` instead of `out/`:

```sh
./build-local.sh               # build; rebuild labwc-intide/swayidle only if their sources changed
./build-local.sh --all         # install build deps, rebuild everything, install all three
./build-local.sh --install     # rebuild Intide, install all three current versions
```

`--install-deps` and `--install` use `sudo apt-get`; apt asks before changing
anything. Log out and back in afterwards to run the new compositor. A built
labwc-intide/swayidle is reused only when its inputs (PKGBUILD, exported patch,
Ubuntu packaging) are byte-identical, so `--all`/`--install` always pick up a
newly exported labwc release or a re-exported patch.

## Install

Copy these three files from `out/` to your **Ubuntu 26.04 amd64** machine:

- `labwc-intide_0.20.2+intide-<pkgrel>~intide26.04.1_amd64.deb` (newest)
- `intide_0.1.0+intide51_amd64.deb`
- `swayidle_1.9.1-0intide1~26.04.1_amd64.deb`

Log out of an existing labwc session before replacing its compositor. From the
directory containing the files, install all three together so apt resolves their
Ubuntu dependencies:

```sh
sudo apt install ./labwc-intide_0.20.2+intide-35~intide26.04.1_amd64.deb \
    ./swayidle_1.9.1-0intide1~26.04.1_amd64.deb ./intide_0.1.0+intide51_amd64.deb
```

`labwc-intide` conflicts with and replaces Ubuntu's stock `labwc`; review apt's
transaction before confirming. Then select the Intide session at the login screen.
Avoid wildcard installs over all historical package versions in `out/`.

Alternatively, copy the complete `out/` directory and use its local repository:

```sh
echo "deb [trusted=yes] file:$PWD/out ./" | sudo tee /etc/apt/sources.list.d/intide.list
sudo apt update
sudo apt install intide
```

These are locally built, unsigned packages. Builds and dependency checks in the
Ubuntu container do not certify a physical Ubuntu desktop or other Ubuntu releases.
