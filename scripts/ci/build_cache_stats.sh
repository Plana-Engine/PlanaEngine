#!/usr/bin/env bash
# CI only: prints compiler and clang-tidy cache hit counts for the build that just ran, then stops the sccache
# server so its cache directory is complete before actions/cache saves it.
set -uo pipefail

sccache --show-stats || true
stats="${PLANA_CLANG_TIDY_CACHE_STATS:-}"
if [ -n "$stats" ] && [ -f "$stats" ]; then
    hits=$(tr -cd 'h' < "$stats" | wc -c)
    misses=$(tr -cd 'm' < "$stats" | wc -c)
    echo "clang-tidy cache: $hits hits, $misses misses"
fi
log="${PLANA_CLANG_TIDY_CACHE_LOG:-}"
if [ -n "$log" ] && [ -f "$log" ]; then
    echo "clang-tidy cache misses (first 40):"
    head -n 40 "$log"
fi
sccache --stop-server > /dev/null 2>&1 || true
exit 0
