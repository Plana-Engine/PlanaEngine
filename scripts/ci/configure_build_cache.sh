#!/usr/bin/env bash
# CI only: routes compiles through sccache and turns on the clang-tidy result cache (scripts/check/clang_tidy_cache.py),
# both in job-local directories that .github/workflows/ci.yml restores and saves with actions/cache.
set -euo pipefail

root="${RUNNER_TEMP:?RUNNER_TEMP is not set}"
# Git Bash on Windows: use "D:/a/_temp" so bash, sccache, Python, and actions/cache all read the same path.
if command -v cygpath > /dev/null 2>&1; then
    root=$(cygpath -m "$root")
fi
mkdir -p "$root/sccache" "$root/clang-tidy-cache"
# Made before the build cache is restored: restored files keep their older times, and sccache sets the time of every
# entry it reads or writes to now, so after the build the entries newer than this file are the ones the build used
# (scripts/ci/build_cache_stats.sh keeps only those).
touch "$root/build-cache-start"
{
    echo "CMAKE_CXX_COMPILER_LAUNCHER=sccache"
    echo "SCCACHE_DIR=$root/sccache"
    echo "SCCACHE_CACHE_SIZE=2G"
    echo "PLANA_BUILD_CACHE_START=$root/build-cache-start"
    echo "PLANA_CLANG_TIDY_CACHE_DIR=$root/clang-tidy-cache"
    echo "PLANA_CLANG_TIDY_CACHE_STATS=$root/clang-tidy-cache-stats.txt"
    echo "PLANA_CLANG_TIDY_CACHE_LOG=$root/clang-tidy-cache-log.txt"
} >> "${GITHUB_ENV:?GITHUB_ENV is not set}"
