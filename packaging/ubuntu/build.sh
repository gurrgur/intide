#!/bin/sh
# Builds wfde .debs for Ubuntu 26.04 in a container from this source checkout:
#   cd packaging/ubuntu && ./build.sh            # reuse already built backports
#   ./build.sh --rebuild                         # rebuild wlroots/wf-config/wayfire too
# Packages and a local apt repository end up in packaging/ubuntu/out.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../.." && pwd)
engine=${CONTAINER_ENGINE:-$(command -v podman || command -v docker || true)}
image=${UBUNTU_IMAGE:-ubuntu:26.04}

if [ -z "$engine" ]; then
    echo "build.sh: podman or docker is required" >&2
    exit 1
fi

mkdir -p "$here/out" "$here/cache"
exec "$engine" run --rm \
    -v "$src:/src:ro" \
    -v "$here/out:/out" \
    -v "$here/cache:/cache" \
    -e HOST_UID="$(id -u)" -e HOST_GID="$(id -g)" \
    "$image" bash /src/packaging/ubuntu/build-in-container.sh "$@"
