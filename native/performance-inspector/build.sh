#!/bin/sh
# Offline standalone recipe. Dependencies must already be acquired by packaging.
set -eu
: "${IMGUI_SOURCE_DIR:?use Dear ImGui c1aaac65e896a45f81f47a4d68f9959e0f86c859}"
: "${IMPLOT_SOURCE_DIR:?use ImPlot 819f200639455a58b6b3d4156b70e4271aeb2d00}"
: "${BUILD_DIR:?set an out-of-tree build directory}"
pkg-config --atleast-version=3.4.20 sdl3
cmake -S "$(dirname "$0")" -B "$BUILD_DIR" -G Ninja \
  -DIMGUI_SOURCE_DIR="$IMGUI_SOURCE_DIR" -DIMPLOT_SOURCE_DIR="$IMPLOT_SOURCE_DIR" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build "$BUILD_DIR" --parallel "${JOBS:-4}"
ctest --test-dir "$BUILD_DIR" --output-on-failure
# Staging is a separate packaging action, never done by this recipe:
# DESTDIR="$pkgdir" cmake --install "$BUILD_DIR"
# Installs helper in /usr/lib/labwc and MIT/font notices in share/licenses.
# SDL3 is system-provided; its zlib notice is supplied by the system SDL3 package.
