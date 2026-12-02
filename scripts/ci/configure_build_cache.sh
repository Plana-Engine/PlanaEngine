#!/usr/bin/env bash
# CI only: routes compiles through sccache and turns on the clang-tidy result cache (scripts/clang_tidy_cache.py),
# both in job-local directories that .github/workflows/ci.yml restores and saves with actions/cache.
set -euo pipefail

root="${RUNNER_TEMP:?RUNNER_TEMP is not set}"
# Git Bash on Windows: use "D:/a/_temp" so bash, sccache, Python, and actions/cache all read the same path.
if command -v cygpath > /dev/null 2>&1; then
    root=$(cygpath -m "$root")
fi
mkdir -p "$root/sccache" "$root/clang-tidy-cache"
{
    echo "CMAKE_CXX_COMPILER_LAUNCHER=sccache"
    echo "SCCACHE_DIR=$root/sccache"
    echo "SCCACHE_CACHE_SIZE=2G"
    echo "PLANA_CLANG_TIDY_CACHE_DIR=$root/clang-tidy-cache"
    echo "PLANA_CLANG_TIDY_CACHE_STATS=$root/clang-tidy-cache-stats.txt"
    echo "PLANA_CLANG_TIDY_CACHE_LOG=$root/clang-tidy-cache-log.txt"
} >> "${GITHUB_ENV:?GITHUB_ENV is not set}"
