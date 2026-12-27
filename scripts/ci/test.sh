#!/usr/bin/env bash
# CI only: runs every test. With --coverage it also counts the lines that run, for scripts/ci/coverage.sh; the
# documentation tests are left out then.
#
# A drawing test skips itself where the Slang compiler or a Vulkan driver is missing. A job that installed them
# (PLANA_SLANG_DIR) must draw, so there a test that skips itself fails the run.
set -euo pipefail

if [ "${1:-}" = --coverage ]; then
    command=(cargo llvm-cov --no-report)
    # Threads that count the same line wait for each other, which doubles the time of the slowest tests.
    export RAYON_NUM_THREADS=1
else
    command=(cargo test)
fi
log="${RUNNER_TEMP:-$(mktemp -d)}/tests.log"
"${command[@]}" --workspace --locked --no-fail-fast -- --show-output 2>&1 | tee "$log"

if [ -n "${PLANA_SLANG_DIR:-}" ] && grep --quiet '^SKIP: ' "$log"; then
    echo "::error::Tests skipped themselves: $(grep '^SKIP: ' "$log" | sort | uniq --count)"
    exit 1
fi
