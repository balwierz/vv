#!/usr/bin/env bash
set -euxo pipefail

export PKG_CONFIG_PATH="${PREFIX}/lib/pkgconfig${PKG_CONFIG_PATH:+:${PKG_CONFIG_PATH}}"

# macOS: libc++ marks floating-point std::to_chars unavailable below macOS
# 13.3, above the deployment target conda builds for. The package runs
# against conda's own libc++, which provides it, so the availability
# annotations are turned off.
if [[ "${target_platform}" == osx-* ]]; then
    export CXXFLAGS="${CXXFLAGS:-} -D_LIBCPP_DISABLE_AVAILABILITY"
fi

cmake ${CMAKE_ARGS:-} -G Ninja -S . -B build \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="${PREFIX}" \
    -DCMAKE_PREFIX_PATH="${PREFIX}" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DVV_PREFER_STATIC=OFF \
    -DVV_WITH_DUCKDB=OFF \
    -DVV_BUILD_GUI=OFF
cmake --build build -j"${CPU_COUNT}"
cmake --install build
test -L "${PREFIX}/bin/vh"
