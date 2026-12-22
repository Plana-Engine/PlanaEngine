#!/usr/bin/env bash
# What a change must pass before a Claude cloud session may stop (.claude/hooks/on-stop.sh): the repository checks, the
# format check, the headless-debug build and tests on Ubuntu, and clang-tidy on the files the branch changes. CI runs
# all of this and more, and lints what a changed header reaches, on every pull request. From a fresh clone the first run
# configures through scripts/cloud/vcpkg.sh (PLANA_PACKAGES_TOKEN) and builds everything; later runs build only what
# changed. GPU tests skip without a Vulkan driver, as they do on a PC. The build itself compiles without clang-tidy;
# check_changed_files.py installs the pinned clang-format, clang-tidy and ruff. The compiler is the cloud setup
# script's: GCC 14 (GCC 13 lacks deducing this and std::expected).
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.."

python3 -B scripts/check/check_changed_files.py --setup-only
TOOLS="${PWD}/build/check_tools/venv/bin"

scripts/ci/repository_checks.sh
CLANG_FORMAT="${TOOLS}/clang-format" RUFF="${TOOLS}/ruff" scripts/check/format.sh --check
if [ ! -f build/headless-debug/build.ninja ]; then # a failed configure leaves a CMakeCache.txt
    scripts/cloud/vcpkg.sh cmake --preset headless-debug -DPLANA_CLANG_TIDY_ON_COMPILE=OFF
fi
cmake --build --preset headless-debug
python3 -B scripts/check/check_changed_files.py --step tidy --skip-dependents --build-directory build/headless-debug
CTEST_PARALLEL_LEVEL="$(nproc)" ctest --preset headless-debug
