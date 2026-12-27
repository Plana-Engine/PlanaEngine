#!/usr/bin/env bash
# CI only: runs the tests, all of them or one part. The parts take about equally long, so that CI runs them side by
# side; a new crate is in `rest`.
#   test.sh [--coverage <lcov file>] [renderer|scenes|rest]
# With --coverage it also writes how often each line runs, for scripts/ci/coverage.sh; the documentation tests are left
# out then.
#
# A drawing test skips itself where the Slang compiler or a Vulkan driver is missing. A job that installed them
# (PLANA_SLANG_DIR) must draw, so there a test that skips itself fails the run.
set -euo pipefail

RENDERER=(plana_render)
SCENES=(plana_editor plana_playtest plana_runtime showcase)

report=
if [ "${1:-}" = --coverage ]; then
    report="$2"
    shift 2
fi
part="${1:-all}"

packages=()
# cargo-llvm-cov's own --exclude also leaves the crate out of the report.
exclude="$([ -n "$report" ] && echo --exclude-from-test || echo --exclude)"
case "$part" in
    all) packages=(--workspace) ;;
    renderer) for name in "${RENDERER[@]}"; do packages+=(--package "$name"); done ;;
    scenes) for name in "${SCENES[@]}"; do packages+=(--package "$name"); done ;;
    rest)
        packages=(--workspace)
        for name in "${RENDERER[@]}" "${SCENES[@]}"; do packages+=("$exclude" "$name"); done
        ;;
    *) echo "usage: test.sh [--coverage <lcov file>] [renderer|scenes|rest]" >&2 && exit 2 ;;
esac

if [ -n "$report" ]; then
    command=(cargo llvm-cov --no-report)
    # Threads that count the same line wait for each other, which doubles the time of the slowest tests.
    export RAYON_NUM_THREADS=1
else
    command=(cargo test)
fi
log="${RUNNER_TEMP:-$(mktemp -d)}/tests.log"
"${command[@]}" "${packages[@]}" --locked --no-fail-fast -- --show-output 2>&1 | tee "$log"

if [ -n "${PLANA_SLANG_DIR:-}" ] && grep --quiet '^SKIP: ' "$log"; then
    echo "::error::Tests skipped themselves: $(grep '^SKIP: ' "$log" | sort | uniq --count)"
    exit 1
fi
if [ -n "$report" ]; then
    mkdir -p "$(dirname "$report")"
    cargo llvm-cov report --lcov --output-path "$report"
fi
