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
RUNTIME=(plana_runtime plana_agent)

report=
if [ "${1:-}" = --coverage ]; then
    report="$2"
    shift 2
fi
part="${1:-all}"
names=()
targets=()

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
        others=("${RENDERER[@]}" "${LOOKS[@]}" "${RUNTIME[@]}")
        packages=(--workspace "${others[@]/#/--exclude=}")
        ;;
    *) echo "usage: test.sh [--coverage <lcov file>] [renderer|light|looks|levels|runtime|rest]" >&2 && exit 2 ;;
esac

if [ -n "$report" ]; then
    # shellcheck source=/dev/null
    source <(cargo llvm-cov show-env --sh)
    if [ "$part" = looks ] || [ "$part" = levels ]; then
        # These cook whole games, which takes five times as long while the lines of the cooker are counted. Its own tests
        # are in `rest`.
        crates="${__CARGO_LLVM_COV_RUSTC_WRAPPER_CRATE_NAMES:?cargo-llvm-cov names the crates that it counts elsewhere}"
        crates="$(tr , '\n' <<< "$crates" | grep --invert-match --line-regexp plana_cooker | paste --serial --delimiters=,)"
        export __CARGO_LLVM_COV_RUSTC_WRAPPER_CRATE_NAMES="$crates"
    fi
    targets=(--tests)
    # Threads that count the same line wait for each other, which doubles the time of the slowest tests.
    export RAYON_NUM_THREADS=1
fi
log="${RUNNER_TEMP:-$(mktemp -d)}/tests.log"
cargo test "${targets[@]}" "${packages[@]}" --locked --no-fail-fast -- --show-output "${names[@]}" 2>&1 | tee "$log"

if [ -n "${PLANA_SLANG_DIR:-}" ] && grep --quiet '^SKIP: ' "$log"; then
    echo "::error::Tests skipped themselves: $(grep '^SKIP: ' "$log" | sort | uniq --count)"
    exit 1
fi
if [ -n "$report" ]; then
    mkdir -p "$(dirname "$report")"
    # A program that is stopped while it writes its counts leaves a broken file. Without those counts its lines are
    # uncovered at worst.
    cargo llvm-cov report --failure-mode all --lcov --output-path "$report"
fi
