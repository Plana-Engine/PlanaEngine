#!/usr/bin/env bash
# CI only: catches a vcpkg cache key that misses one of the inputs of vcpkg's ABI hashes (scripts/ci/vcpkg_toolchain_id.sh).
# Such a key hits exactly while vcpkg still rebuilds ports, and an exact hit is never saved again, so every later run
# would rebuild them. `count <dir>` prints "count=<archives>" right after the restore; `check <dir> <count>` (run only
# after an exact hit) warns when the build added archives since.
set -euo pipefail

mode="${1:?usage: check_vcpkg_cache_key.sh count <dir> | check <dir> <count>}"
dir="${2:?usage: check_vcpkg_cache_key.sh count <dir> | check <dir> <count>}"

count_archives() {
    if [ -d "$dir" ]; then
        find "$dir" -type f -name '*.zip' | wc -l | tr -d ' '
    else
        echo 0
    fi
}

case "$mode" in
    count)
        echo "count=$(count_archives)"
        ;;
    check)
        before="${3:?usage: check_vcpkg_cache_key.sh check <dir> <count>}"
        after=$(count_archives)
        if [ "$after" -gt "$before" ]; then
            echo "::warning::vcpkg built $((after - before)) port archives after an exact cache hit: the cache key misses an input of their ABI hashes (scripts/ci/vcpkg_toolchain_id.sh), so every run rebuilds them until vcpkg.json changes. Add that input to the toolchain id."
        else
            echo "vcpkg reused all $before cached archives."
        fi
        ;;
    *)
        echo "unknown mode $mode" >&2
        exit 2
        ;;
esac
