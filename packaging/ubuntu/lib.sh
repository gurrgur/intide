# Sourced by build-local.sh, build-in-container.sh and labwc/test-prepare.sh.
# Nothing labwc-specific is maintained by hand on the Ubuntu side: its version
# and pinned sources follow packaging/arch-labwc/PKGBUILD; the fork patch is
# exported from labwc/ at build time.

# labwc_version CHECKOUT -> Debian version of labwc-intide for the current PKGBUILD.
# Upstream is <pkgver>+intide: the single fork-patch source differs from the
# published <pkgver> patch-series orig, which must never be replaced.
labwc_version() {
    (source "$1/packaging/arch-labwc/PKGBUILD"
     printf '%s+intide-%s~intide26.04.1\n' "$pkgver" "$pkgrel")
}

# The fork patch is never taken from packaging/arch-labwc: every build exports
# it from the checkout's labwc/ tree (see export_fork_patch), so local builds
# always contain the latest fork changes, committed or not.
FORK_PATCH=0001-intide.patch

# fork_files CHECKOUT -> labwc/ files of the fork as they are now: tracked
# (with local edits) and untracked-but-not-ignored, minus repo-only files.
fork_files() {
    (cd "$1" && git -c safe.directory='*' ls-files -z --cached --others --exclude-standard labwc |
        while IFS= read -r -d '' f; do
            [ -f "$f" ] && [ "$f" != labwc/subprojects/.gitignore ] && printf '%s\n' "$f"
        done)
}

# labwc_inputs CHECKOUT -> checkout-relative paths labwc-intide is built from.
# Remote archives are pinned by the PKGBUILD's sha256sums, so it covers them.
labwc_inputs() {
    (cd "$1/packaging/arch-labwc" && source ./PKGBUILD
     printf 'packaging/arch-labwc/PKGBUILD\n'
     for entry in "${source[@]}"; do
         [[ $entry == *::* || $entry == "$FORK_PATCH" ]] || printf 'packaging/arch-labwc/%s\n' "$entry"
     done)
    printf '%s\n' packaging/ubuntu/labwc packaging/ubuntu/prepare-labwc.sh packaging/ubuntu/lib.sh
    fork_files "$1"
}

# export_fork_patch CHECKOUT PRISTINE OUT: write the diff from the pristine
# labwc+wlroots tree to the checkout's fork tree (git format, no renames).
export_fork_patch() {
    local checkout=$1 pristine=$2 out=$3 tmp
    tmp=$(mktemp -d)
    mkdir "$tmp/fork"
    fork_files "$checkout" | sed 's|^labwc/||' | tr '\n' '\0' |
        (cd "$checkout/labwc" && tar --null -cf - -T -) | tar -C "$tmp/fork" -xf -
    # Private repository and config: user settings cannot change the patch.
    (export GIT_DIR=$tmp/git GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
     git init -q
     git --work-tree="$pristine" add -A -f
     base=$(git write-tree)
     git --work-tree="$tmp/fork" add -A -f
     git diff --cached --no-renames --binary "$base") > "$out"
    local rc=$?
    rm -rf "$tmp"
    [ "$rc" = 0 ] && [ -s "$out" ]
}

swayidle_inputs() {
    printf '%s\n' packaging/ubuntu/swayidle packaging/ubuntu/prepare-swayidle.sh
}

# inputs_hash CHECKOUT PATH... -> one sha256 over the contents and relative
# names of every file under PATHs (independent of where the checkout lives).
inputs_hash() {
    (cd "$1" && shift && find "$@" -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) |
        sha256sum | cut -c1-64
}

# can_reuse OUT NAME VERSION HASH: a built .deb is reused only when it was
# built from exactly these inputs; anything else rebuilds (same version or not).
can_reuse() {
    compgen -G "$1/$2_$3_*.deb" >/dev/null &&
        [ "$(cat "$1/$2_$3.inputs" 2>/dev/null)" = "$4" ]
}
