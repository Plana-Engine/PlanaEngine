#!/usr/bin/env bash
# What a change must pass before a Claude cloud session may stop (.claude/hooks/on-stop.sh). The Rust workflow runs the
# same on Linux and Windows.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.."

cargo fmt --all --check
cargo clippy --workspace --all-targets --locked -- -D warnings
cargo test --workspace --locked
