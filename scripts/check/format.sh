#!/usr/bin/env bash
# Formats every file of the repository, new ones too, or only checks them with --check:
# scripts/check/format_code.py, which takes the same options. RUFF names another binary than the one on PATH.
#
#   scripts/check/format.sh [--check] [-- <files...>]
set -euo pipefail
exec "${PYTHON:-python3}" -B "$(dirname "${BASH_SOURCE[0]}")/format_code.py" "$@"
