#!/usr/bin/env bash
# Fast pre-push check for machines that cannot build the engine (cloud sessions: vcpkg source downloads are blocked
# there, so a full build only runs in CI). Checks the files changed against the base branch:
#   1. clang-format / canonical JSON / ruff on those files
#   2. clang-tidy with the project config and its custom checks (AGENTS.md naming, `auto`, games/* bans), which
#      also parses every changed C++ file, so compile errors in plain C++ show up here too
# Files whose third-party headers are not installed here (Vulkan, SDL3, fastgltf, ...) are reported as SKIP: CI
# still checks them. A full build and the test suite still run only in CI or on a PC.
#
#   scripts/quick_check.sh                    # changed vs origin/main, plus uncommitted and untracked files
#   scripts/quick_check.sh --base <ref>       # compare against another ref
#   scripts/quick_check.sh -- <files...>      # only the given files
#   scripts/quick_check.sh --setup-only       # install the pinned tools and headers, check nothing
#
# First run installs clang-format, clang-tidy and ruff (same pins as CI, kept in scripts/check_changed_files.py) into
# build/quick_check/venv, the apt headers (glm, nlohmann-json, Catch2, Opus) when sudo works, and Jolt / miniaudio
# / magic_enum headers into build/quick_check/. Later runs reuse them.
set -euo pipefail
export PYTHONDONTWRITEBYTECODE=1

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${REPO_ROOT}"
# Leftovers (finished worktrees, idle build folders under build/, old captures; AGENTS.md rule `workflow`): one
# warning line at the end of every run, whatever the result.
trap 'python3 -B scripts/clean_build.py --warn 2>/dev/null || true' EXIT

BASE=origin/main
SETUP_ONLY=0
FILES=()
while [ $# -gt 0 ]; do
    case "$1" in
        --base) BASE="$2"; shift ;;
        --setup-only) SETUP_ONLY=1 ;;
        --) shift; FILES=("$@"); break ;;
        *) echo "usage: $0 [--base <ref>] [--setup-only] [-- files...]" >&2; exit 2 ;;
    esac
    shift
done

TOOLS_DIR="${REPO_ROOT}/build/quick_check"
mkdir -p "${TOOLS_DIR}/include"

# ---- Tools and headers ------------------------------------------------------------------------------------------
# clang-format, clang-tidy and ruff (pins as CI) go into build/quick_check/venv; the format and clang-tidy steps live in
# scripts/check_changed_files.py, which scripts/pre_pr_check.ps1 runs on a PC too.
python3 -B scripts/check_changed_files.py --setup-only

APT_HEADERS=(
    "/usr/include/glm/glm.hpp:libglm-dev"
    "/usr/include/nlohmann/json.hpp:nlohmann-json3-dev"
    "/usr/include/catch2/catch_test_macros.hpp:catch2"
    "/usr/include/opus/opus.h:libopus-dev"
)
MISSING_PACKAGES=()
for Entry in "${APT_HEADERS[@]}"; do
    [ -f "${Entry%%:*}" ] || MISSING_PACKAGES+=("${Entry##*:}")
done
if [ ${#MISSING_PACKAGES[@]} -gt 0 ]; then
    if sudo -n true 2>/dev/null; then
        echo "quick_check: installing ${MISSING_PACKAGES[*]}"
        sudo -n apt-get update -qq >/dev/null
        sudo -n apt-get install -y -qq "${MISSING_PACKAGES[@]}" >/dev/null
    else
        echo "quick_check: warning: missing ${MISSING_PACKAGES[*]} (no sudo); files needing them will SKIP" >&2
    fi
fi

if [ ! -d "${TOOLS_DIR}/jolt/Jolt" ]; then
    echo "quick_check: fetching Jolt headers"
    git clone --quiet --depth 1 https://github.com/jrouwe/JoltPhysics "${TOOLS_DIR}/jolt" ||
        echo "quick_check: warning: Jolt headers unavailable; physics files will SKIP" >&2
fi
# glm and magic_enum sit under plana/core/detail like the vcpkg overlay ports install them
# (cmake/vcpkg-overlays/ports/glm, magic-enum), so only core/Math.h and core/EnumNames.h can include them.
DETAIL_INCLUDE_DIR="${TOOLS_DIR}/include/plana/core/detail"
mkdir -p "${DETAIL_INCLUDE_DIR}"
if [ ! -f "${DETAIL_INCLUDE_DIR}/glm/glm.hpp" ] && [ -f /usr/include/glm/glm.hpp ]; then
    cp -r /usr/include/glm "${DETAIL_INCLUDE_DIR}/"
fi
if [ ! -f "${DETAIL_INCLUDE_DIR}/magic_enum/magic_enum.hpp" ]; then
    echo "quick_check: fetching magic_enum headers"
    git clone --quiet --depth 1 https://github.com/Neargye/magic_enum "${TOOLS_DIR}/magic_enum_source" &&
        cp -r "${TOOLS_DIR}/magic_enum_source/include/magic_enum" "${DETAIL_INCLUDE_DIR}/" ||
        echo "quick_check: warning: magic_enum headers unavailable; files using core::EnumNames will SKIP" >&2
fi
if [ ! -f "${TOOLS_DIR}/include/miniaudio.h" ]; then
    curl -fsSL -o "${TOOLS_DIR}/include/miniaudio.h" \
        https://raw.githubusercontent.com/mackron/miniaudio/master/miniaudio.h ||
        echo "quick_check: warning: miniaudio.h unavailable; audio backend files will SKIP" >&2
fi

if [ "${SETUP_ONLY}" = 1 ]; then
    echo "quick_check: tools and headers ready in ${TOOLS_DIR}"
    exit 0
fi

# ---- Format and clang-tidy (also a syntax check) of the changed files ----------------------------------------
python3 -B scripts/check_changed_files.py --step format --step tidy --base "${BASE}" -- "${FILES[@]}"
