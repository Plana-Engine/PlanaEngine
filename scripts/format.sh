#!/usr/bin/env bash
# Formats (or checks) all tracked C++ sources with the repository .clang-format, the repository JSON data files
# (content/, games/) with scripts/format_json.py (canonical layout), Markdown with scripts/format_markdown.py (one
# sentence per line), and Python with ruff (pyproject.toml: `ruff format` plus `ruff check`) and
# scripts/check_python_names.py (banned abbreviations, reported, never rewritten).
#
#   scripts/format.sh            # rewrite files in place
#   scripts/format.sh --check    # exit 1 if any file is not formatted (used by CI)
#   scripts/format.sh [--check] -- <files...>   # only the given files
#
# The pinned versions are clang-format 22 (CI: 22.1.3) and ruff 0.16.9. Override the binaries with CLANG_FORMAT=...
# and RUFF=...
set -euo pipefail

REQUIRED_MAJOR=22
RUFF_VERSION=0.16.9
REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${REPO_ROOT}"

MODE=fix
FILES=()
while [ $# -gt 0 ]; do
    case "$1" in
        --check) MODE=check ;;
        --) shift; FILES=("$@"); break ;;
        *) echo "usage: $0 [--check] [-- files...]" >&2; exit 2 ;;
    esac
    shift
done

if [ -z "${CLANG_FORMAT:-}" ]; then
    if command -v "clang-format-${REQUIRED_MAJOR}" >/dev/null 2>&1; then
        CLANG_FORMAT="clang-format-${REQUIRED_MAJOR}"
    else
        CLANG_FORMAT="clang-format"
    fi
fi
if ! command -v "${CLANG_FORMAT}" >/dev/null 2>&1; then
    echo "error: ${CLANG_FORMAT} not found (install clang-format ${REQUIRED_MAJOR})" >&2
    exit 2
fi
MAJOR="$("${CLANG_FORMAT}" --version | sed -E 's/.*version ([0-9]+).*/\1/')"
if [ "${MAJOR}" != "${REQUIRED_MAJOR}" ]; then
    echo "warning: ${CLANG_FORMAT} is version ${MAJOR}, CI uses ${REQUIRED_MAJOR}; output may differ" >&2
fi

PYTHON="${PYTHON:-python3}"
JSON_MODE=()
[ "${MODE}" = check ] && JSON_MODE=(--check)
JSON_STATUS=0
if [ ${#FILES[@]} -eq 0 ]; then
    "${PYTHON}" scripts/format_json.py "${JSON_MODE[@]}" || JSON_STATUS=$?
else
    mapfile -t JSON_FILES < <(printf '%s\n' "${FILES[@]}" | grep -E '\.json$' || true)
    if [ ${#JSON_FILES[@]} -ne 0 ]; then
        "${PYTHON}" scripts/format_json.py "${JSON_MODE[@]}" -- "${JSON_FILES[@]}" || JSON_STATUS=$?
    fi
fi

MARKDOWN_STATUS=0
if [ ${#FILES[@]} -eq 0 ]; then
    "${PYTHON}" -B scripts/format_markdown.py "${JSON_MODE[@]}" || MARKDOWN_STATUS=$?
else
    mapfile -t MARKDOWN_FILES < <(printf '%s\n' "${FILES[@]}" | grep -E '\.md$' || true)
    if [ ${#MARKDOWN_FILES[@]} -ne 0 ]; then
        "${PYTHON}" -B scripts/format_markdown.py "${JSON_MODE[@]}" -- "${MARKDOWN_FILES[@]}" || MARKDOWN_STATUS=$?
    fi
fi
[ "${JSON_STATUS}" -eq 0 ] && JSON_STATUS="${MARKDOWN_STATUS}"

if [ ${#FILES[@]} -eq 0 ]; then
    mapfile -t PY_FILES < <(git ls-files -- '*.py')
else
    mapfile -t PY_FILES < <(printf '%s\n' "${FILES[@]}" | grep -E '\.py$' || true)
fi
PY_STATUS=0
if [ ${#PY_FILES[@]} -ne 0 ]; then
    RUFF="${RUFF:-ruff}"
    if ! command -v "${RUFF}" >/dev/null 2>&1; then
        echo "error: ${RUFF} not found (pip install ruff==${RUFF_VERSION})" >&2
        exit 2
    fi
    if [ "${MODE}" = check ]; then
        "${RUFF}" format --no-cache --check "${PY_FILES[@]}" || PY_STATUS=1
        "${RUFF}" check --no-cache "${PY_FILES[@]}" || PY_STATUS=1
        [ "${PY_STATUS}" -ne 0 ] && echo "error: Python is not ruff-clean (AGENTS.md rule `mechanical-formatting`). Run scripts/format.sh (or scripts/format.ps1); fix what ruff check still reports by hand." >&2
    else
        "${RUFF}" format --no-cache "${PY_FILES[@]}" || PY_STATUS=$?
        "${RUFF}" check --no-cache --fix "${PY_FILES[@]}" || PY_STATUS=$?
    fi
    # Spelled-out names (AGENTS.md rule `names`); reports only, in both modes.
    "${PYTHON}" -B scripts/check_python_names.py -- "${PY_FILES[@]}" || PY_STATUS=1
fi
[ "${JSON_STATUS}" -eq 0 ] && JSON_STATUS="${PY_STATUS}"

if [ ${#FILES[@]} -eq 0 ]; then
    mapfile -t FILES < <(git ls-files -- '*.h' '*.hpp' '*.inl' '*.cpp' '*.cc')
else
    mapfile -t FILES < <(printf '%s\n' "${FILES[@]}" | grep -E '\.(h|hpp|inl|cpp|cc)$' || true)
fi
[ ${#FILES[@]} -eq 0 ] && exit "${JSON_STATUS}"

if [ "${MODE}" = check ]; then
    BAD=()
    for F in "${FILES[@]}"; do
        if ! "${CLANG_FORMAT}" --dry-run --Werror "${F}" >/dev/null 2>&1; then
            BAD+=("${F}")
            # Show the exact fix (capped so one huge file cannot flood the log).
            diff -u --label "${F}" --label "${F} (formatted)" "${F}" <("${CLANG_FORMAT}" "${F}") | head -n 40 || true
        fi
    done
    if [ ${#BAD[@]} -ne 0 ]; then
        printf 'not formatted: %s\n' "${BAD[@]}" >&2
        echo "error: ${#BAD[@]} file(s) not clang-formatted (AGENTS.md rule `mechanical-formatting`). Run scripts/format.sh (or scripts/format.ps1)." >&2
        exit 1
    fi
    echo "clang-format: ${#FILES[@]} files OK"
else
    printf '%s\0' "${FILES[@]}" | xargs -0 "${CLANG_FORMAT}" -i
fi
exit "${JSON_STATUS}"
