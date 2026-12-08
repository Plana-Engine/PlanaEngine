#!/usr/bin/env bash
# Fast pre-push check for machines that cannot build the engine (cloud sessions: vcpkg source downloads are blocked
# there, so a full build only runs in CI). Checks the files changed against the base branch:
#   1. clang-format / canonical JSON / one-sentence-per-line Markdown / ruff (scripts/format.sh --check on those files)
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
# First run installs clang-format 22.1.3, clang-tidy 22.1.8 and ruff 0.16.9 (same pins as CI) into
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
VENV="${TOOLS_DIR}/venv"
CLANG_FORMAT_VERSION=22.1.3
RUFF_VERSION=0.16.9
CLANG_TIDY_VERSION=22.1.8
mkdir -p "${TOOLS_DIR}/include"

# ---- Tools and headers ------------------------------------------------------------------------------------------
if ! "${VENV}/bin/clang-format" --version 2>/dev/null | grep -q "version ${CLANG_FORMAT_VERSION}" ||
    ! "${VENV}/bin/clang-tidy" --version 2>/dev/null | grep -q "version ${CLANG_TIDY_VERSION}" ||
    ! "${VENV}/bin/ruff" --version 2>/dev/null | grep -q "ruff ${RUFF_VERSION}"; then
    echo "quick_check: installing clang-format ${CLANG_FORMAT_VERSION}, clang-tidy ${CLANG_TIDY_VERSION}, ruff ${RUFF_VERSION}"
    python3 -m venv "${VENV}"
    "${VENV}/bin/python" -m pip install --quiet "clang-format==${CLANG_FORMAT_VERSION}" \
        "clang-tidy==${CLANG_TIDY_VERSION}" "ruff==${RUFF_VERSION}"
fi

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

TIDY_CONFIG="${TOOLS_DIR}/clang-tidy-with-custom-checks.yaml"
{ cat .clang-tidy; echo; cat cmake/ClangTidyCustomChecks.yaml; } >"${TIDY_CONFIG}"

if [ "${SETUP_ONLY}" = 1 ]; then
    echo "quick_check: tools ready in ${TOOLS_DIR}"
    exit 0
fi

# ---- Files to check ---------------------------------------------------------------------------------------------
if [ ${#FILES[@]} -eq 0 ]; then
    mapfile -t FILES < <(
        {
            git diff --name-only --diff-filter=ACMR "${BASE}...HEAD"
            git diff --name-only --diff-filter=ACMR HEAD
            git ls-files --others --exclude-standard
        } | sort -u
    )
fi
FORMAT_FILES=()
TIDY_FILES=()
for File in "${FILES[@]}"; do
    [ -f "${File}" ] || continue
    case "${File}" in
        *.cpp | *.h)
            FORMAT_FILES+=("${File}")
            case "${File}" in
                engine/* | tools/* | tests/* | games/*) TIDY_FILES+=("${File}") ;;
            esac
            ;;
        content/*.json | games/*.json | *.py | *.md) FORMAT_FILES+=("${File}") ;;
    esac
done
if [ ${#FORMAT_FILES[@]} -eq 0 ]; then
    echo "quick_check: no changed C++, JSON data, Markdown or Python files"
    exit 0
fi

FAILED=0

# ---- 1. Formatting ----------------------------------------------------------------------------------------------
echo "quick_check: format (${#FORMAT_FILES[@]} files)"
if ! CLANG_FORMAT="${VENV}/bin/clang-format" RUFF="${VENV}/bin/ruff" scripts/format.sh --check -- "${FORMAT_FILES[@]}"; then
    echo "quick_check: FAIL format: run scripts/format.sh -- <files> (CLANG_FORMAT=${VENV}/bin/clang-format RUFF=${VENV}/bin/ruff)"
    FAILED=1
fi

# ---- 2. clang-tidy (also a syntax check) ------------------------------------------------------------------------
INCLUDE_ARGS=()
for Dir in engine/*/include tools/*/include games/*/include engine/*/src tools/*/src tests/support games; do
    [ -d "${Dir}" ] && INCLUDE_ARGS+=("-I${Dir}")
done
INCLUDE_ARGS+=("-isystem${TOOLS_DIR}/include" "-isystem${TOOLS_DIR}/jolt" "-isystem/usr/include/opus")
COMPILE_ARGS=(
    -std=c++20
    -DPLANA_HEADLESS_ONLY=1
    -DPLANA_HAS_COOKER=1
    -DGLM_FORCE_RADIANS
    -DGLM_FORCE_DEPTH_ZERO_TO_ONE
    -DGLM_ENABLE_EXPERIMENTAL
    -DJPH_DOUBLE_PRECISION
    -DJPH_DEBUG_RENDERER
    -DMA_NO_RESOURCE_MANAGER
    -DMA_NO_ENCODING
    -DMA_NO_DEVICE_IO
    "-DPLANA_TEST_GOLDEN_DIR=\"tests/golden\""
    "-DPLANA_TEST_CONTENT_DIR=\"content\""
    "-DPLANA_TEST_SCENE_DIR=\"tests/scenes\""
    "-DPLANA_TEST_MOTION_BASELINE_PATH=\"tests/games/third_person_sample/motion_quality_baseline.json\""
    "-DPLANA_TEST_STAGED_CONTENT_DIR=\"content\""
    "-DPLANA_SHADER_SOURCE_DIR=\"engine/render/shaders\""
    "${INCLUDE_ARGS[@]}"
)
SKIPPED=0
for File in "${TIDY_FILES[@]}"; do
    Extra=()
    [[ "${File}" == *.h ]] && Extra=(-x c++-header)
    Output="$("${VENV}/bin/clang-tidy" --quiet --experimental-custom-checks --checks="custom-*" \
        --config-file="${TIDY_CONFIG}" \
        "${File}" -- "${Extra[@]}" "${COMPILE_ARGS[@]}" 2>&1)" && Status=0 || Status=$?
    # Catch2 3.x from apt trips this inside its own comparison macros; CI's vcpkg Catch2 does not.
    # Here-strings, not pipes: with pipefail, `printf | grep -q` fails when grep exits early on a long output.
    Output="$(grep -v "bugprone-chained-comparison" <<<"${Output}" || true)"
    if grep -q "file not found" <<<"${Output}"; then
        Header="$(grep -m1 "file not found" <<<"${Output}" | sed -E "s/.*'([^']+)' file not found.*/\1/")"
        echo "  SKIP ${File} (needs ${Header}, not installed here; CI checks it)"
        SKIPPED=$((SKIPPED + 1))
    elif [ "${Status}" -ne 0 ] && grep -qE "(error|warning):" <<<"${Output}"; then
        echo "  FAIL ${File}"
        grep -E "(error|warning):" <<<"${Output}" | sed 's/^/    /'
        FAILED=1
    else
        echo "  ok   ${File}"
    fi
done

if [ "${FAILED}" -ne 0 ]; then
    echo "quick_check: FAILED"
    exit 1
fi
echo "quick_check: passed (${#TIDY_FILES[@]} C++ files, ${SKIPPED} skipped for missing third-party headers)"
