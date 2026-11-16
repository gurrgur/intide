#!/bin/bash
# Usage: prepare-swayidle.sh CHECKOUT BUILD_DIR CACHE_DIR
# Produces swayidle-1.9.1/ and swayidle_1.9.1.orig.tar.xz.
set -euo pipefail
if [ "$#" != 3 ]; then
    echo "usage: $0 CHECKOUT BUILD_DIR CACHE_DIR" >&2
    exit 2
fi
checkout=$(realpath "$1")
mkdir -p "$2" "$3"
build=$(realpath "$2")
cache=$(realpath "$3")
version=1.9.1
name=swayidle_${version}.orig.tar.xz
# SHA256 published in Ubuntu's signed swayidle_1.9.1-1.dsc alongside this orig.
url=https://archive.ubuntu.com/ubuntu/pool/universe/s/swayidle/$name
sha256=865d07f98991060e2d0aadeab7e14a3655bc4223820148daa4676f4a2c89b8f8
tree=$build/swayidle-$version
orig=$build/$name
if [ -e "$tree" ]; then
    echo "source tree already exists: $tree (remove it before preparing again)" >&2
    exit 1
fi
work=$(mktemp -d "$build/.prepare-swayidle.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
input=$cache/$name
if [ ! -f "$input" ]; then
    curl -fL --retry 5 --retry-all-errors -o "$work/$name" "$url"
    printf '%s  %s\n' "$sha256" "$work/$name" | sha256sum -c
    mv "$work/$name" "$input"
fi
printf '%s  %s\n' "$sha256" "$input" | sha256sum -c
if [ -f "$orig" ] && ! cmp -s "$input" "$orig"; then
    echo "existing orig differs: $orig" >&2
    exit 1
fi
mkdir "$work/swayidle-$version"
tar -xJf "$input" -C "$work/swayidle-$version" --strip-components=1
cp -a "$checkout/packaging/ubuntu/swayidle/debian" "$work/swayidle-$version/"
cp "$input" "$work/orig.tar.xz"
mv "$work/orig.tar.xz" "$orig"
mv "$work/swayidle-$version" "$tree"
printf 'Prepared %s\nOrig: %s\n' "$tree" "$orig"
