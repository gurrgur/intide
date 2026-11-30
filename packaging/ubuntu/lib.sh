# Sourced by build-local.sh, build-in-container.sh and labwc/test-prepare.sh.
# Nothing labwc-specific is maintained by hand on the Ubuntu side: its version
# and rebuild decisions follow packaging/arch-labwc/PKGBUILD.

# labwc_version CHECKOUT -> Debian version of labwc-wfde for the current PKGBUILD.
# Upstream is <pkgver>+wfde: the single fork-patch source differs from the
# published <pkgver> patch-series orig, which must never be replaced.
labwc_version() {
    (source "$1/packaging/arch-labwc/PKGBUILD"
     printf '%s+wfde-%s~wfde26.04.1\n' "$pkgver" "$pkgrel")
}

# labwc_inputs CHECKOUT -> checkout-relative paths labwc-wfde is built from.
# Remote archives are pinned by the PKGBUILD's sha256sums, so it covers them.
labwc_inputs() {
    (cd "$1/packaging/arch-labwc" && source ./PKGBUILD
     printf 'packaging/arch-labwc/PKGBUILD\n'
     for entry in "${source[@]}"; do
         [[ $entry == *::* ]] || printf 'packaging/arch-labwc/%s\n' "$entry"
     done)
    printf '%s\n' packaging/ubuntu/labwc packaging/ubuntu/prepare-labwc.sh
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
