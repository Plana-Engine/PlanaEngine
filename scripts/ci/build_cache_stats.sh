#!/usr/bin/env bash
# CI only: prints compiler and clang-tidy cache hit counts for the build that just ran, stops the sccache server so
# its cache directory is complete before actions/cache saves it, and removes the sccache entries this build did not
# use. Without that, every main push added the objects of its changed files to the restored cache until it reached
# SCCACHE_CACHE_SIZE (2 GB for each debug preset, ~10x one build), and the saved entries no longer fit the 10 GB
# Actions cache together with the vcpkg archives, which GitHub then evicted (Windows jobs rebuilt every port).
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

# sccache sets an entry's time to now when it reads or writes it (also the preprocessor cache entries), so entries
# not newer than the start marker (scripts/ci/configure_build_cache.sh) were not used by this build.
start="${PLANA_BUILD_CACHE_START:-}"
if [ -n "${SCCACHE_DIR:-}" ] && [ -d "$SCCACHE_DIR" ] && [ -n "$start" ] && [ -f "$start" ]; then
    before=$(du -sm "$SCCACHE_DIR" | cut -f1)
    find "$SCCACHE_DIR" -type f ! -newer "$start" -delete || true
    after=$(du -sm "$SCCACHE_DIR" | cut -f1)
    echo "sccache directory: ${before} MB -> ${after} MB (kept only the entries this build used)"
fi
exit 0
