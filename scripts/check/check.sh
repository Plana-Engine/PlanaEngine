#!/usr/bin/env bash
# What a change must pass before a Claude cloud session may stop (.claude/hooks/on-stop.sh). The Rust workflow runs the
# same on Linux and Windows.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.."

# The cooker needs C and C++ libraries that a fresh clone does not have.
PACKAGES=(--workspace --exclude plana_cooker)
cargo fmt --all --check
cargo clippy "${PACKAGES[@]}" --all-targets --locked -- -D warnings
cargo test "${PACKAGES[@]}" --locked
