#!/usr/bin/env bash
# Formats every tracked file, or only checks them with --check: scripts/check/format_code.py, which takes the same
# options. CLANG_FORMAT and RUFF name other binaries than the ones on PATH.
#
#   scripts/check/format.sh [--check] [-- <files...>]
set -euo pipefail
exec "${PYTHON:-python3}" -B "$(dirname "${BASH_SOURCE[0]}")/format_code.py" "$@"
