# Contributing

Intide is an experimental preview; small, focused changes are easiest to review.

## Development

Requirements are listed in `packaging/arch/PKGBUILD` (build and runtime dependencies) and `packaging/DEPENDENCIES.md`.

```sh
meson setup build-labwc --prefix=/usr
meson compile -C build-labwc
meson test -C build-labwc --print-errorlogs
python3 -m unittest discover -s tests -v
cargo test --workspace
```

Tests that need a compositor, a real GPU or a GTK Broadway display skip or are excluded when those are unavailable; keep the headless suite green.

## Commits and pull requests

- Each commit is one logical change, so history stays bisectable and reviewable.
- Use conventional commit messages (`feat(scope):`, `fix(scope):`, `refactor:`, `docs:`, `build:`).
- Get an independent review (or self-review against the diff) before merging and address high-value findings.
- Do not commit built artifacts (`*.pkg.tar.zst`, `*.deb`, `*.tar.*`, `target/`, build directories); `.gitignore` covers them.

## Compositor fork

`labwc/` is a vendored fork of labwc 0.20.2 with wlroots 0.20.2 as a statically linked subproject. Changes to the fork are made in `labwc/` and exported into `packaging/arch-labwc/0001-intide.patch` for packaging; see [packaging/arch-labwc/README.md](packaging/arch-labwc/README.md) and `packaging/ubuntu/prepare-labwc.sh`. Keep fork changes GPL-2.0-compatible (the fork is GPL-2.0; no new dependencies without checking licenses).

## Packaging

When changing the shell or packaging:

- bump `pkgrel` in `packaging/arch-labwc/PKGBUILD` for compositor fork releases; update the `labwc-intide` minimum in `packaging/arch/PKGBUILD` and `packaging/ubuntu/intide/debian/control`, and the `+intideNN` suffix in the Ubuntu changelog as its scripts expect;
- add user-visible fork changes to `CHANGELOG.md`.
