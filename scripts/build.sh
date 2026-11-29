#!/usr/bin/env bash
set -euo pipefail

PRESET="${1:-headless-debug}"
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

cd "${REPO_ROOT}"
cmake --workflow --preset "${PRESET}"
