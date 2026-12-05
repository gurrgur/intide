# Publishing WFDE on GitHub — plan

Recon base: branch `dev` @ `1c44b4f`, 227 commits, 321 tracked files, 2.8 MB
tracked tree, 30 MB `.git`, largest historical blob 259 KB. A clean clone
configures, builds and passes `meson test` 7/7; `python3 -m unittest discover
-s tests` runs 142 tests with 1 error (see Phase 2).

## What this repo ships

| Artifact | Source here | Version now |
| --- | --- | --- |
| `wfde` (shell, settings, lock, session, plugins) | `meson.build`, `wfde/`, `bin/`, `plugin/`, `data/` | 0.1.0, Arch `pkgrel=35`, Ubuntu `0.1.0+wfde42` |
| `wayfire-wfde` (Wayfire 0.11 + 4 patches) | `packaging/arch-wayfire`, `packaging/patches/wayfire` | 0.11.0-13 |
| `wlroots-wfde` (cursor patch, opt-in) | `packaging/wlroots-wfde` | 0.20.2-1 |
| Ubuntu source stack (`libwlroots-0.20`, `libwf-config1`, `wayfire`, `wfde`) | `packaging/ubuntu/*/debian`, `build.sh` | `~wfde26.04.2`, `0wfde1`, `0wfde11`, `+wfde42` |
| `labwc-wfde` (experimental branch only) | `packaging/arch-labwc` (untracked on `dev`) | 0.20.2-31 |

External, not ours: KDE Union style (`union>=6.8`), Wayfire, wlroots, GTK.

Distribution story is currently "build it yourself on Arch/Ubuntu from patched
Wayfire". That is the main reason this repo needs a real release pipeline:
nobody can `pacman -S` it yet.

## Phase 0 — decisions (owner)

1. Repo name + owner: `wfde` under a personal account or a new org?
2. Default branch: `dev` is 86 commits ahead of `main`; `main` is 102 commits
   behind with its own divergent history (`chore: checkpoint labwc experiment
   state`). Recommend: publish `dev` as default, retire/rename `main`.
3. Publish `experimental/{labwc,hyprland,kwin,shojiwm}`? They carry vendored
   trees (labwc, wlroots, shoji) and are not the product. Recommend: do not push
   them; keep local, or push as clearly-marked branches later.
4. License holder name: `gurrgur / Marcus Gursch`? Ubuntu `debian/copyright`
   says `2026 gurrgur`, `meson.build` says MIT.
5. Two commits are authored as `marcus.gursch@iris-sensing.com`. Rewrite to the
   personal address before publishing (`git filter-repo --mail-map`) or keep.
6. Public maturity claim: "preview / experimental" vs "usable daily driver".

## Phase 1 — repo hygiene (blocker: no secrets, no junk)

Nothing sensitive found: no keys/tokens, no hardcoded `/home/...` paths, no
private remotes referenced in tracked files. Only the `iris:` remote exists
locally — do not push it.

- Add root `LICENSE` (MIT). Tree is currently unlicensed as a whole; `meson.build`
  and Ubuntu `copyright` already claim MIT/Expat.
- Add `NOTICE`/attribution covering: `plugin/snapping`, `plugin/overview`,
  `plugin/config-backend` (Wayfire, MIT, © 2018 Iliya Bozhinov),
  `plugin/menu-focus/protocol/wlr-layer-shell-unstable-v1.xml` (HPND,
  © 2017 Drew DeVault), bundled plugin provenance table already in
  `docs/bundled-plugins.md`.
- No Microsoft assets are vendored (logo is Wayfire mark / brand drafts under
  `design/`). Keep the "not affiliated with Microsoft" line in the README.
- `.gitignore` additions (current file misses most binary output):
  ```
  log.txt
  *.log
  .cache/
  *.pkg.tar.zst
  *.tar.gz
  *.tar.xz
  *.zip
  packaging/*/pkg/
  packaging/*/src/
  packaging/*/work/
  packaging/arch-labwc/
  packaging/wlroots-wfde/build.log
  packaging/ubuntu/out/
  packaging/ubuntu/cache/
  ```
  Local tree currently has 255 MB `.cache/`, 176 KB `log.txt`, 281 MB
  `packaging/arch/`, 43 MB `packaging/ubuntu/out/`, ~200 `.pkg.tar.zst` under
  `packaging/arch-labwc/`, leftover `labwc/`. All of it must stay out of the
  first push.
- Decide on `AGENTS.md` (untracked): either commit (it is a generic "commit
  changes as coherent series" note) or leave untracked.
- Verify before pushing:
  ```
  git status --porcelain --untracked-files=all | wc -l   # expect 0
  git ls-files | xargs du -ch | tail -1                  # expect ~3 MB
  ```

## Phase 2 — make CI green before anyone else runs it

- `python3 -m unittest discover -s tests` fails one test
  (`tests/test_thumbnails.py`) because an earlier test in the same process loads
  `Gdk 3.0` via `gi`, so `gi.require_version("Gdk", "4.0")` raises. Isolated it
  passes. Fix the import/require order (or make the discover shim per-module);
  the README already advertises this command.
- Split tests into "headless, must pass in CI" vs "needs real compositor,
  foot/grim/Pillow, Broadway" (the ones documented in README Development). Only
  the first set gates a merge.

## Phase 3 — CI (`.github/workflows/`)

- `build.yml` on push/PR: `archlinux:latest` container → install
  `base-devel meson ninja glm python-gobject gtk4 libadwaita gtk4-layer-shell …`
  (reuse `packaging/arch/PKGBUILD` makedepends/depends rather than a second
  list), `meson setup build -Dplugin=true`, `ninja`, `meson test`.
  The plugin build needs **patched** Wayfire headers: build/install
  `packaging/arch-wayfire` first inside the job (that also proves the patch
  series still applies to the pinned Wayfire tarball).
- `python-tests.yml`: `python3 -m unittest` over the headless subset +
  `python3 -m compileall wfde`.
- `packaging.yml` (manual/tag): `makepkg` for `wayfire-wfde` + `wfde`, and
  `packaging/ubuntu/build.sh` artifacts; upload as workflow artifacts.
- Cache the `subprojects/glm` download and the wayfire build.

## Phase 4 — releases

- Tag `v0.1.0` from the published branch; attach:
  source tarball (GitHub default), `wfde-0.1.0-*.pkg.tar.zst` +
  `wayfire-wfde-0.11.0-*.pkg.tar.zst`, the `.deb` set from
  `packaging/ubuntu/out/` and an `apt`-repo index, SHA-256 sums.
- Add `CHANGELOG.md` from the existing conventional commits (git-cliff or hand
  written) — history is already `feat/fix/perf/build(scope)` clean.
- Versioning: keep `0.1.0` as the first public preview and bump minors on
  behaviour changes; the Ubuntu `+wfdeNN` and Arch `pkgrel` counters stay
  packaging-only.
- Optional reach: AUR `wayfire-wfde` + `wfde` (built from the release tarball in
  a clean chroot), and a COPR/PPA later for Ubuntu.

## Phase 5 — repo presentation

- Repo description: "Windows 10/11-style desktop environment for Wayfire 0.11 —
  GTK 4/libadwaita shell, taskbar, Start, Settings; requires a patched Wayfire".
- Topics: `wayland`, `wayfire`, `desktop-environment`, `gtk4`, `libadwaita`,
  `python`, `windows11`, `wlroots`, `linux-desktop`.
- README top: add 3–5 screenshots/GIF (taskbar + Start, Task View previews,
  Settings, lock screen). None are in the repo today — `design/` holds only SVG
  drafts. Capture from a live session, store under `docs/screenshots/`.
- Add `CONTRIBUTING.md` (build/test commands from README Development, patch
  policy for `packaging/patches/wayfire`, conventional commits), `SECURITY.md`
  (private advisories), issue templates, and a `Status` section listing the
  known limits already scattered in the README (Wayfire 0.11 Caffeine/display
  interactions, patched compositor required, new session needed after plugin
  install, Zotero/Chromium caveats).
- State the patched-compositor requirement in the first paragraph, not only in
  "Build and install".

## Publish sequence (once Phases 1–3 are done)

```sh
cd /home/marcus/Workspace/wfde
git checkout dev
git add -A                     # after .gitignore + LICENSE + NOTICE
git commit                     # "docs: add license, attribution and ignore rules"
git status --porcelain --untracked-files=all | wc -l   # 0

git remote add origin git@github.com:<owner>/wfde.git
git push -u origin dev:main    # or push dev and set it default
git push origin --tags         # after tagging v0.1.0
```

Then: set default branch, enable Actions, enable private vulnerability
reporting, enable Discussions, and only then announce (r/unixporn, r/wayland,
Wayfire forum) with the release link.
