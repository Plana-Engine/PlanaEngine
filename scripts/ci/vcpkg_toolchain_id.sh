#!/usr/bin/env bash
# CI only: prints "id=<hash>" for $GITHUB_OUTPUT, a short hash of the runner tools that go into vcpkg's binary ABI
# hashes (compiler, CMake, PowerShell on Windows, and the triplet, toolchain and ports.cmake files of the runner's
# vcpkg). ci.yml keys the vcpkg archive cache on it instead of the runner image version: a new image that keeps these
# tools shares the old image's entry instead of saving a second ~1 GB copy, and one that changes them gets a new key, so
# the rebuilt archives are saved (an exact key hit is never saved again).
# Usage: vcpkg_toolchain_id.sh <compiler command...>, e.g. `vcpkg_toolchain_id.sh c++ --version`; on Windows pass
# `msvc` to read the default MSVC toolset version of the newest Visual Studio (the dev prompt is set up later).
set -euo pipefail

tools=$(mktemp)
trap 'rm -f "$tools"' EXIT

compiler_version() {
    if [ "${1:-}" = "msvc" ]; then
        local vswhere="C:/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe"
        local install
        install=$("$vswhere" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 \
            -property installationPath | tr -d '\r')
        tr -d '\r' < "$install/VC/Auxiliary/Build/Microsoft.VCToolsVersion.default.txt"
    else
        "$@" 2>&1 | head -n 1
    fi
}

# Each version is read on its own line so a missing tool fails the step instead of hashing an empty string.
compiler=$(compiler_version "$@")
cmake_version=$(cmake --version | head -n 1)
{
    echo "compiler: $compiler"
    echo "cmake: $cmake_version"
    # vcpkg hashes the PowerShell version into every port's ABI on Windows only.
    if [ "${1:-}" = "msvc" ]; then
        pwsh_version=$(pwsh -NoProfile -Command '$PSVersionTable.PSVersion.ToString()' | tr -d '')
        echo "pwsh: $pwsh_version"
    fi
    root="${VCPKG_INSTALLATION_ROOT:-}"
    if [ -n "$root" ] && [ -d "$root/scripts" ]; then
        (cd "$root" && find scripts/ports.cmake scripts/toolchains triplets -maxdepth 1 -type f -name '*.cmake'             | LC_ALL=C sort | xargs sha256sum)
    else
        echo "vcpkg: none"
    fi
} > "$tools"

cat "$tools" >&2
echo "id=$(sha256sum "$tools" | cut -c1-16)"
