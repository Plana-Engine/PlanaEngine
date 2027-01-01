#!/usr/bin/env bash
# CI only: runs one part of the tests, so that CI can run the parts side by side. `rest` is what no other part has, and
# `engine` is all but `games` and `tools`, so a new crate is in both.
#   test.sh [--build] [--coverage <lcov file>] <part>
#   In the merge queue: renderer|light|looks|characters|levels|effects|runtime|drawn|programs|rest on Linux,
#   games|tools|engine on Windows.
# With --build it only builds them.
# With --coverage it also writes how often each line runs, for scripts/ci/coverage.sh; the documentation tests are left
# out then.
#
# A drawing test skips itself where the Slang compiler or a Vulkan driver is missing. A job that installed them
# (PLANA_SLANG_DIR) must draw, so there a test that skips itself fails the run.
set -euo pipefail

RENDERER=(plana_render)
# `light` has these tests of the renderer, and `renderer` the others.
LIGHT=(probe_gi:: reflection_probes::)
LOOKS=(plana_playtest showcase)
# `characters`, `levels` and `effects` have these tests of them, `levels` without those of `effects`, and `looks` the others.
CHARACTERS=(characters::)
LEVELS=(levels::)
EFFECTS=(levels::effects::)
RUNTIME=(plana_runtime plana_agent)
# `drawn` has these tests of them, and `runtime` the others.
DRAWN=(drawn_assets:: graphics:: particles:: sea:: ui_pictures::)
SAMPLES=(first_person_sample template_3d third_person_sample)
PROGRAMS=(plana plana_editor "${SAMPLES[@]}")
# The crates that need the runtime or the engine library, which take long to build. The tests of the Editor need the
# cooker's program.
TOOLS=("${RUNTIME[@]}" plana plana_editor plana_cooker plana_dylib plana_launch)
# The crates whose tests play whole games.
GAMES=("${LOOKS[@]}" "${SAMPLES[@]}")

build=false
if [ "${1:-}" = --build ]; then
    build=true
    shift
fi
report=
if [ "${1:-}" = --coverage ]; then
    report="$2"
    shift 2
fi
part="$1"
names=()
targets=()

case "$part" in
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
        names=("${CHARACTERS[@]/#/--skip=}" "${LEVELS[@]/#/--skip=}")
        ;;
    characters)
        packages=("${LOOKS[@]/#/--package=}")
        names=("${CHARACTERS[@]}")
        ;;
    levels)
        packages=("${LOOKS[@]/#/--package=}")
        names=("${LEVELS[@]}" "${EFFECTS[@]/#/--skip=}")
        ;;
    effects)
        packages=("${LOOKS[@]/#/--package=}")
        names=("${EFFECTS[@]}")
        ;;
    runtime)
        packages=("${RUNTIME[@]/#/--package=}")
        names=("${DRAWN[@]/#/--skip=}")
        ;;
    drawn)
        packages=("${RUNTIME[@]/#/--package=}")
        names=("${DRAWN[@]}")
        ;;
    programs) packages=("${PROGRAMS[@]/#/--package=}") ;;
    games) packages=("${GAMES[@]/#/--package=}") ;;
    tools) packages=("${TOOLS[@]/#/--package=}") ;;
    engine)
        others=("${GAMES[@]}" "${TOOLS[@]}")
        packages=(--workspace "${others[@]/#/--exclude=}")
        ;;
    rest)
        others=("${RENDERER[@]}" "${LOOKS[@]}" "${RUNTIME[@]}" "${PROGRAMS[@]}")
        packages=(--workspace "${others[@]/#/--exclude=}")
        ;;
    *) echo "test.sh: no part $part" >&2 && exit 2 ;;
esac

if [ -n "$report" ]; then
    # shellcheck source=/dev/null
    source <(cargo llvm-cov show-env --sh)
    if [ "$part" = looks ] || [ "$part" = characters ] || [ "$part" = levels ] || [ "$part" = effects ]; then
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
if "$build"; then
    cargo test "${targets[@]}" "${packages[@]}" --locked --no-run
    exit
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
