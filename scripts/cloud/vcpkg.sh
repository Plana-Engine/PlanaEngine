#!/usr/bin/env bash
# Runs a command (normally `cmake --preset headless-debug`) with vcpkg set up to take prebuilt ports from the GitHub
# Packages NuGet feed instead of building them (~40 min on a cloud session's 4 cores):
#   scripts/cloud/vcpkg.sh cmake --preset headless-debug
# Claude cloud sessions run it with the default read-only cache. The vcpkg-cloud-cache workflow runs it with
# PLANA_VCPKG_CACHE=readwrite on an ubuntu-24.04 runner and uploads what it builds. Both sides get the same vcpkg
# checkout (the vcpkg.json baseline) and GCC 14 (Ubuntu 24.04's default GCC 13 lacks deducing this), so the ports' ABI
# hashes match; a port that misses the cache is built locally, its sources fetched by scripts/cloud/vcpkg_fetch_asset.sh.
# Needs network access to nuget.pkg.github.com and dist.nuget.org, and a token that can read the organization's
# packages: PLANA_PACKAGES_TOKEN (a classic personal access token with read:packages, set in the cloud environment;
# the session's own GitHub token cannot read GitHub Packages), else GITHUB_TOKEN (CI).
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
FEED="https://nuget.pkg.github.com/Plana-Engine/index.json"
MODE="${PLANA_VCPKG_CACHE:-read}"
VCPKG_DIR="${HOME}/vcpkg"

missing=()
command -v mono > /dev/null || missing+=(mono-complete)
command -v ninja > /dev/null || missing+=(ninja-build)
command -v g++-14 > /dev/null || missing+=(g++-14)
command -v nasm > /dev/null || missing+=(nasm)
command -v ffmpeg > /dev/null || missing+=(ffmpeg)
dpkg -s libxrandr-dev libwayland-dev libx11-xcb-dev > /dev/null 2>&1 || missing+=(libxcb1-dev libx11-dev libx11-xcb-dev libxrandr-dev libwayland-dev)
if [ "${#missing[@]}" -gt 0 ]; then
    if [ -n "${GITHUB_ACTIONS:-}" ]; then "${REPO_ROOT}/scripts/ci/apt_update.sh"; else sudo apt-get update -qq; fi
    sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends pkg-config zip unzip "${missing[@]}"
fi

baseline="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["vcpkg-configuration"]["default-registry"]["baseline"])' "${REPO_ROOT}/vcpkg.json")"
if [ ! -d "${VCPKG_DIR}/.git" ]; then
    git clone -q https://github.com/microsoft/vcpkg "${VCPKG_DIR}"
fi
if [ "$(git -C "${VCPKG_DIR}" rev-parse HEAD)" != "${baseline}" ]; then
    git -C "${VCPKG_DIR}" fetch -q origin "${baseline}"
    git -C "${VCPKG_DIR}" checkout -q "${baseline}"
    rm -f "${VCPKG_DIR}/vcpkg"
fi
[ -x "${VCPKG_DIR}/vcpkg" ] || "${VCPKG_DIR}/bootstrap-vcpkg.sh" -disableMetrics

token="${PLANA_PACKAGES_TOKEN:-${GITHUB_TOKEN:-}}"
if [ -z "${token}" ]; then
    echo "scripts/cloud/vcpkg.sh: set PLANA_PACKAGES_TOKEN (read:packages) to use the cache; building every port instead." >&2
fi
nuget="$("${VCPKG_DIR}/vcpkg" fetch nuget | tail -n 1)"
mono "${nuget}" sources remove -Name plana-vcpkg > /dev/null 2>&1 || true
if [ -n "${token}" ]; then
    mono "${nuget}" sources add -Name plana-vcpkg -Source "${FEED}" -Username x -Password "${token}" -StorePasswordInClearText > /dev/null
    export VCPKG_BINARY_SOURCES="clear;nuget,${FEED},${MODE}"
else
    export VCPKG_BINARY_SOURCES="clear"
fi
if [ "${MODE}" = "readwrite" ]; then
    mono "${nuget}" setapikey "${token}" -Source "${FEED}" > /dev/null
fi

export VCPKG_ROOT="${VCPKG_DIR}"
export VCPKG_NUGET_REPOSITORY="https://github.com/Plana-Engine/PlanaEngine"
export X_VCPKG_ASSET_SOURCES="x-script,${REPO_ROOT}/scripts/cloud/vcpkg_fetch_asset.sh {url} {sha512} {dst}"
export CC=gcc-14 CXX=g++-14
cd "${REPO_ROOT}"
exec "$@"
