#!/bin/sh
# Build Intide's Rust programs for meson and copy them to the build directory.
#   cargo-build.sh SOURCE_ROOT OUTDIR DATADIR LIBEXECDIR PROGRAM...
set -eu
source_root=$1 outdir=$2 datadir=$3 libexecdir=$4
shift 4
export INTIDE_INSTALLED_DATA_DIR="$datadir" INTIDE_INSTALLED_LIBEXEC_DIR="$libexecdir"
target_dir="$outdir/cargo"
packages=
for program do
    packages="$packages -p $program"
done
# shellcheck disable=SC2086
cargo build --release --locked --manifest-path "$source_root/Cargo.toml" --target-dir "$target_dir" $packages
for program do
    cp "$target_dir/release/$program" "$outdir/$program"
    if [ "$program" = intide-lock ]; then
        cp "$target_dir/release/libintide_lock_tides.so" "$outdir/"
    fi
done
