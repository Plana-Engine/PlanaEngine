#!/usr/bin/env bash
# Configures a build in a Claude cloud session with everything another machine already built (~95 min from nothing on a
# session's 4 cores):
#   scripts/cloud/vcpkg.sh cmake --preset headless-debug
# It downloads two archives from the public GitHub Release `cloud-build-cache`, which needs no token:
# - ports-<key>.tar.zst: the installed vcpkg ports. <key> hashes vcpkg.json and the overlay ports, so a branch that
#   changes them finds no archive and builds its ports from source (~1 hour) with vcpkg_fetch_asset.sh.
# - ccache.tar.zst: ccache's objects of main's headless-debug build. ccache compares absolute paths, so they only hit
#   for build/headless-debug in a checkout at /home/user/PlanaEngine.
# The cloud-build-cache workflow makes both by running this script and scripts/cloud/publish_build_cache.sh.
# The ports are installed here and not by CMake (VCPKG_MANIFEST_INSTALL=OFF): a new source file makes Ninja run CMake
# again in a shell without this script's compiler, and vcpkg would then delete every port and build them all again.
# After vcpkg.json changes, run this script again.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
RELEASE_URL="https://github.com/Plana-Engine/PlanaEngine/releases/download/cloud-build-cache"
VCPKG_DIR="${HOME}/vcpkg"
CACHE_DIR="${HOME}/plana-build-cache"

if [ "${1:-}" != "cmake" ]; then
    echo "usage: scripts/cloud/vcpkg.sh cmake --preset <preset> [cmake arguments]" >&2
    exit 2
fi

# Ubuntu 24.04's default GCC 13 lacks deducing this. The C library headers are listed because ccache compares their
# content: both sides need the newest version.
packages=(
    ccache ffmpeg g++-14 libc6-dev libwayland-dev libx11-dev libx11-xcb-dev libxcb1-dev libxrandr-dev linux-libc-dev
    mold nasm ninja-build pkg-config unzip zip zstd
)
if ! command -v ccache > /dev/null || ! command -v g++-14 > /dev/null || ! command -v mold > /dev/null; then
    sudo apt-get update -qq
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends "${packages[@]}"
fi

baseline="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["vcpkg-configuration"]["default-registry"]["baseline"])' "${REPO_ROOT}/vcpkg.json")"
if [ "$(git -C "${VCPKG_DIR}" rev-parse HEAD 2> /dev/null)" != "${baseline}" ]; then
    git init -q "${VCPKG_DIR}"
    git -C "${VCPKG_DIR}" fetch -q --depth 1 https://github.com/microsoft/vcpkg "${baseline}"
    git -C "${VCPKG_DIR}" checkout -q "${baseline}"
    rm -f "${VCPKG_DIR}/vcpkg"
fi

export VCPKG_ROOT="${VCPKG_DIR}" CC=gcc-14 CXX=g++-14
mkdir -p "${CACHE_DIR}"

# Shipping builds package the notice of every installed port, so they get their own, smaller set and no archive.
key="$(cd "${REPO_ROOT}" && find vcpkg.json cmake/vcpkg-overlays -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum | sha256sum | cut -c1-16)"
if [[ "$*" == *shipping* ]]; then
    ports="${CACHE_DIR}/ports-shipping-${key}"
    features=(--x-feature=cooker)
else
    ports="${CACHE_DIR}/ports-${key}"
    features=(--x-feature=cooker --x-feature=development --x-feature=tests)
    if [ ! -f "${ports}/complete" ]; then
        rm -rf "${ports}"
        echo "Downloading ports-${key}.tar.zst"
        if curl -fsSL --retry 3 "${RELEASE_URL}/ports-${key}.tar.zst" | tar -C "${CACHE_DIR}" --zstd -xf -; then
            touch "${ports}/complete"
        else
            rm -rf "${ports}"
        fi
    fi
fi
if [ ! -f "${ports}/complete" ]; then
    echo "No prebuilt ports for this vcpkg.json; building them from source (~1 hour)." >&2
    [ -x "${VCPKG_DIR}/vcpkg" ] || "${VCPKG_DIR}/bootstrap-vcpkg.sh" -disableMetrics
    X_VCPKG_ASSET_SOURCES="x-script,${REPO_ROOT}/scripts/cloud/vcpkg_fetch_asset.sh {url} {sha512} {dst}" \
        "${VCPKG_DIR}/vcpkg" install --triplet x64-linux --x-manifest-root="${REPO_ROOT}" \
        --x-install-root="${ports}" --overlay-ports="${REPO_ROOT}/cmake/vcpkg-overlays/ports" "${features[@]}"
    touch "${ports}/complete"
fi

export CCACHE_DIR="${HOME}/.cache/ccache"
if [ ! -d "${CCACHE_DIR}" ]; then
    mkdir -p "${CCACHE_DIR}"
    # The workflow replaces this file on every push to main, and it is missing for a moment while it does.
    if ! curl -fsSL --retry 5 --retry-delay 5 --retry-all-errors "${RELEASE_URL}/ccache.tar.zst" | tar -C "${CCACHE_DIR}" --zstd -xf -; then
        echo "No ccache archive; the first engine build compiles everything (~35 min)." >&2
    fi
fi
# In ccache's own file, so that a later `cmake --build` in any shell uses the same settings.
ccache --set-config compiler_check=content --set-config max_size=5G

cd "${REPO_ROOT}"
exec "$@" -DVCPKG_MANIFEST_INSTALL=OFF -DVCPKG_INSTALLED_DIR="${ports}" -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
    -DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=mold -DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=mold
