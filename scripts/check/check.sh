#!/usr/bin/env bash
# What a change must pass before a Claude cloud session may stop (.claude/hooks/on-stop.sh): the repository checks, the
# format check, and the headless-debug build and tests on Ubuntu. CI runs all of this and more on every pull request.
# From a fresh clone the first run configures through scripts/cloud/vcpkg.sh (PLANA_PACKAGES_TOKEN) and builds
# everything; later runs build only what changed. GPU tests skip without a Vulkan driver, as they do on a PC.
# clang-tidy is off, as in CI's build job: CI's clang-tidy jobs still check every pull request, and the cloud image has
# no clang-tidy 22. The compiler is the cloud setup script's: GCC 14 (GCC 13 lacks deducing this and std::expected).
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.."

scripts/ci/repository_checks.sh
scripts/check/format.sh --check
if [ ! -f build/headless-debug/CMakeCache.txt ]; then
    scripts/cloud/vcpkg.sh cmake --preset headless-debug -DPLANA_CLANG_TIDY_ON_COMPILE=OFF
fi
cmake --build --preset headless-debug
CTEST_PARALLEL_LEVEL="$(nproc)" ctest --preset headless-debug
