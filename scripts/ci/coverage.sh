#!/usr/bin/env bash
# CI only (Linux headless-debug with PLANA_ENABLE_COVERAGE=ON, after ctest). Always reports the whole-engine line
# coverage of engine/tools/games, in total and per module (scripts/ci/coverage_summary.py: one line in the log, a table
# in the job summary, ${BUILD_DIR}/coverage/engine_coverage.json); that part never fails.
# With a base commit it also checks the change: it fails when the tests run less than
# MIN_PERCENT of the engine/tools/games lines this pull request adds or changes. Lines in files the Linux build does
# not compile (Windows-only, SDL3 window or DevTools code) carry no coverage data and are not counted. A line that
# starts a PLANA_LOG_* call is not counted either: most log lines sit on error paths tests cannot reach (a Vulkan call
# failing), and they hold no logic. Lines that only moved (a file split; git --color-moved, see
# diff_without_moved_lines.py) are not counted either. Every other changed line still counts. The per-file report,
# with the uncovered line numbers, goes to the job summary.
#
# usage: scripts/ci/coverage.sh <build dir> [<base commit>]
set -euo pipefail

BUILD_DIR="$1"
BASE="${2:-}"
MIN_PERCENT=80
REPORT_DIR="${BUILD_DIR}/coverage"

mkdir -p "${REPORT_DIR}"

# sccache does not hash an object's output path, so an object cached before its target was renamed or split (e.g.
# plana_tests -> plana_tests_objects) still writes its counts (.gcda) under the old object directory, which holds no
# notes file (.gcno). gcovr stops at such a file. It carries nothing gcov can read, so remove it: that object's lines
# then have no counts and are never reported as covered.
orphans=0
while IFS= read -r -d '' counts; do
    if [ ! -f "${counts%.gcda}.gcno" ]; then
        echo "Removing counts without a notes file: ${counts}"
        rm -f "${counts}"
        orphans=$((orphans + 1))
    fi
done < <(find "${BUILD_DIR}" -name '*.gcda' -print0)
echo "Removed ${orphans} counts files without a notes file."
python3 -m pip install --quiet gcovr==8.9 diff-cover==12.0.0

# --gcov-ignore-parse-errors: gcov sometimes reports negative hit counts for lines run by several test processes at
# once, and hit counts above gcovr's "suspicious" threshold for tight loops run very often (Uuid.h parsing); either
# line is still counted as run. --merge-lines: a template's line is one line, run when any instance runs it (without it
# the report lists the line once per instance and diff-cover counts an instance that never runs it as missed).
gcovr --root . \
    --filter 'engine/' --filter 'tools/' --filter 'games/' \
    --merge-lines \
    --gcov-ignore-parse-errors=negative_hits.warn_once_per_file \
    --gcov-ignore-parse-errors=suspicious_hits.warn_once_per_file \
    --exclude-lines-by-pattern '^\s*PLANA_LOG_[A-Z]+\(.*' \
    --cobertura "${REPORT_DIR}/coverage.xml" \
    --json-summary "${REPORT_DIR}/summary.json" \
    "${BUILD_DIR}"

python3 -I -B scripts/ci/coverage_summary.py "${REPORT_DIR}/summary.json" \
    --summary "${GITHUB_STEP_SUMMARY:-/dev/null}" --json "${REPORT_DIR}/engine_coverage.json"

if [ -z "${BASE}" ]; then
    exit 0
fi

python3 scripts/ci/diff_without_moved_lines.py "${BASE}" "${REPORT_DIR}/changed.diff"

status=0
diff-cover "${REPORT_DIR}/coverage.xml" \
    --diff-file="${REPORT_DIR}/changed.diff" \
    --fail-under="${MIN_PERCENT}" \
    --format "markdown:${REPORT_DIR}/changed_lines.md" || status=$?

if [ -n "${GITHUB_STEP_SUMMARY:-}" ] && [ -f "${REPORT_DIR}/changed_lines.md" ]; then
    {
        echo "## Changed-line coverage (minimum ${MIN_PERCENT}%)"
        cat "${REPORT_DIR}/changed_lines.md"
    } >> "${GITHUB_STEP_SUMMARY}"
fi
if [ "${status}" -ne 0 ]; then
    echo "error: tests run less than ${MIN_PERCENT}% of the changed engine/tools/games lines (list above)." >&2
    echo "Add or extend a Catch2 test that runs them (AGENTS.md rule tests-with-every-change)." >&2
fi
exit "${status}"
