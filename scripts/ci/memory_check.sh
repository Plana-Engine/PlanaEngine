#!/usr/bin/env bash
# CI only: runs the tests of the crates with `unsafe` code under AddressSanitizer, which finds reads and writes outside
# of an allocation or after it was freed, and memory that nobody frees. Linux only: the parts for Windows are not run.
#   memory_check.sh <nightly toolchain>
set -euo pipefail

toolchain="$1"
target=x86_64-unknown-linux-gnu
# These replace the flags of .cargo/config.toml. crash-handler takes over the start of threads from the sanitizer
# unless it knows of it.
export RUSTFLAGS="-Zsanitizer=address --cfg sanitizer_compat"
# The tests that build a game do so with the compiler and the flags of everybody.
stable=$(rustup show active-toolchain | cut --delimiter=' ' --fields=1)
export CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_RUNNER="env --unset=RUSTFLAGS RUSTUP_TOOLCHAIN=$stable"
# Without a screen: the X11 libraries leak.
unset DISPLAY

run() {
    cargo "+$toolchain" test --locked --no-fail-fast --target "$target" --target-dir target/memory_check \
        --lib --test all "$@"
}

result=0
# The skipped test breaks the heap on purpose, and the sanitizer ends it before the engine writes its report.
run --package plana_platform -- --skip a_broken_heap_is_reported || result=1
drawing=(--package plana_rhi --package plana_runtime)
run "${drawing[@]}" -- video:: || result=1
# The Vulkan driver on the CPU leaks, and cannot be named in a suppression because it is unloaded by then. Game
# libraries need the shared engine library, which this build does not have.
ASAN_OPTIONS=detect_leaks=0 run "${drawing[@]}" -- --skip video:: --skip game_library:: || result=1
exit "$result"
