#!/usr/bin/env bash
# CI only: runs the tests, all of them or one part, so that CI can run the parts side by side. A new crate is in
# `rest`.
#   test.sh [--coverage <lcov file>] [renderer|light|looks|levels|runtime|rest]
# With --coverage it also writes how often each line runs, for scripts/ci/coverage.sh; the documentation tests are left
# out then.
#
# A drawing test skips itself where the Slang compiler or a Vulkan driver is missing. A job that installed them
# (PLANA_SLANG_DIR) must draw, so there a test that skips itself fails the run.
set -euo pipefail

RENDERER=(plana_render)
# `light` has these tests of the renderer, and `renderer` the others.
LIGHT=(fog:: light_clusters:: lighting:: local_shadows:: probe_gi:: rays:: reflection_probes:: reflections:: sky::
    sky_texture:: traced_shadows::)
LOOKS=(plana_playtest showcase)
# `levels` has these tests of them, and `looks` the others.
LEVELS=(levels::)
RUNTIME=(plana_runtime)

report=
if [ "${1:-}" = --coverage ]; then
    report="$2"
    shift 2
fi
part="${1:-all}"
names=()

case "$part" in
    all) packages=(--workspace) ;;
    renderer)
        packages=("${RENDERER[@]/#/--package=}")
        names=("${LIGHT[@]/#/--skip=}")
        ;;
    light)
        packages=("${RENDERER[@]/#/--package=}")
        names=("${LIGHT[@]}")
        ;;
    looks)
        packages=("${LOOKS[@]/#/--package=}")
        names=("${LEVELS[@]/#/--skip=}")
        ;;
    levels)
        packages=("${LOOKS[@]/#/--package=}")
        names=("${LEVELS[@]}")
        ;;
    runtime) packages=("${RUNTIME[@]/#/--package=}") ;;
    rest)
        # cargo-llvm-cov's own --exclude also leaves the crate out of the report.
        exclude="$([ -n "$report" ] && echo --exclude-from-test || echo --exclude)"
        others=("${RENDERER[@]}" "${LOOKS[@]}" "${RUNTIME[@]}")
        packages=(--workspace "${others[@]/#/$exclude=}")
        ;;
    *) echo "usage: test.sh [--coverage <lcov file>] [renderer|light|looks|levels|runtime|rest]" >&2 && exit 2 ;;
esac

if [ -n "$report" ]; then
    command=(cargo llvm-cov --no-report)
    # Threads that count the same line wait for each other, which doubles the time of the slowest tests.
    export RAYON_NUM_THREADS=1
else
    command=(cargo test)
fi
log="${RUNNER_TEMP:-$(mktemp -d)}/tests.log"
"${command[@]}" "${packages[@]}" --locked --no-fail-fast -- --show-output "${names[@]}" 2>&1 | tee "$log"

if [ -n "${PLANA_SLANG_DIR:-}" ] && grep --quiet '^SKIP: ' "$log"; then
    echo "::error::Tests skipped themselves: $(grep '^SKIP: ' "$log" | sort | uniq --count)"
    exit 1
fi
if [ -n "$report" ]; then
    mkdir -p "$(dirname "$report")"
    cargo llvm-cov report --lcov --output-path "$report"
fi
