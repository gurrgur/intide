# Ubuntu 26.04 packages

Ubuntu 26.04 (resolute) ships Wayfire 0.10 and wlroots 0.19, but wfde needs
Wayfire 0.11, which needs wlroots 0.20. `build.sh` therefore builds four
source packages in an `ubuntu:26.04` container (podman or docker):

| Package | Version | Source |
|---|---|---|
| wlroots (`libwlroots-0.20`) | 0.20.2-1~wfde26.04.2 | Debian sid package + `../wlroots-wfde` cursor patch; installs next to Ubuntu's 0.19 |
| wf-config (`libwf-config1`) | 0.11.0-0wfde1 | upstream release + `wf-config/debian` |
| wayfire | 0.11.0-0wfde11 | upstream release + `wayfire/debian` + `../patches/wayfire` (replaces Ubuntu's 0.10) |
| wfde | 0.1.0+wfde42 | tracked files from this checkout, including local edits + `wfde/debian` |

```sh
cd packaging/ubuntu
./build.sh             # backports are only built once, wfde every time
./build.sh --rebuild   # rebuild the backports too
CONTAINER_NETWORK=host ./build.sh   # without a bridge network (no veth)
```

Downloads are checked against pinned SHA-256 sums and cached in `cache/`.
The `.deb`s, source packages and a flat apt repository index land in `out/`.

## Install

Copy `out/` to the Ubuntu machine, then:

```sh
echo "deb [trusted=yes] file:$PWD/out ./" | sudo tee /etc/apt/sources.list.d/wfde.list
sudo apt update
sudo apt install wfde
```

For direct installation, pass one `.deb` per package to `apt install` (wfde,
wayfire, libwf-config1, libwf-utils0t64, and libwlroots-0.20). `out/` may
contain older builds, so avoid wildcards that match multiple versions.

Independent DRM cursor updates are off by default. See
[`../wlroots-wfde/README.md`](../wlroots-wfde/README.md) for opt-in and limitations.

Wayfire 0.11 replaces Ubuntu's 0.10, so packages built for 0.10
(`wayfire-plugins-extra`, `wf-shell`, `wcm`) have to be removed first.
