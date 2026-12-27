#!/usr/bin/env bash
# CI only (Linux headless-debug with PLANA_ENABLE_COVERAGE=ON, after ctest). The tests run on several runners, so:
#   coverage.sh counts <build dir> <counts file> <base commit or ''>
#                                                   the line counts of the tests that ran in this build directory; with
#                                                   a base commit only of the objects that hold code of a changed file.
#   coverage.sh report <report dir> <base commit or ''> <counts file>...
#                                                   adds the counts up and reports.
# Without a base commit the report gives the whole-engine line coverage of engine/tools/games, in total and per module
# (scripts/ci/coverage_summary.py: one line in the log, a table in the job summary, <report dir>/engine_coverage.json);
# that part never fails.
# With a base commit it checks the change instead: it fails when the tests run less than
# MIN_PERCENT of the engine/tools/games lines this pull request adds or changes. Lines in files the Linux build does
# not compile (Windows-only or SDL3 window code) carry no coverage data and are not counted. A line that
# starts a PLANA_LOG_* call is not counted either: most log lines sit on error paths tests cannot reach (a Vulkan call
# failing), and they hold no logic. Lines that only moved (a file split; git --color-moved) are not
# counted either; see coverage_diff.py. Every other changed line still counts. The per-file report,
# with the uncovered line numbers, goes to the job summary.
set -euo pipefail

usage="usage: coverage.sh counts <build dir> <counts file> <base commit or ''> | report <report dir> <base commit or ''> <counts file>..."
MODE="${1:?${usage}}"
MIN_PERCENT=80
python3 -m pip install --quiet gcovr==8.9 diff-cover==12.0.0

if [ "${MODE}" = counts ]; then
    BUILD_DIR="${2:?${usage}}"
    COUNTS="${3:?${usage}}"
    BASE="${4?${usage}}"
    mkdir -p "$(dirname "${COUNTS}")"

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

    python3 -B scripts/ci/coverage_counts.py "${BUILD_DIR}" "${COUNTS}" "${BASE}" --root . \
        --filter 'engine/' --filter 'tools/' --filter 'games/' \
        --merge-lines \
        --gcov-ignore-parse-errors=negative_hits.warn_once_per_file \
        --gcov-ignore-parse-errors=suspicious_hits.warn_once_per_file \
        --exclude-lines-by-pattern '^\s*PLANA_LOG_[A-Z]+\(.*'
    exit 0
fi

if [ "${MODE}" != report ] || [ "$#" -lt 4 ]; then
    echo "${usage}" >&2
    exit 2
fi
REPORT_DIR="$2"
BASE="$3"
shift 3
mkdir -p "${REPORT_DIR}"
gcovr --root . --merge-lines "${@/#/--add-tracefile=}" \
    --cobertura "${REPORT_DIR}/coverage.xml" \
    --json-summary "${REPORT_DIR}/summary.json"

if [ -z "${BASE}" ]; then
    python3 -I -B scripts/ci/coverage_summary.py "${REPORT_DIR}/summary.json" \
        --summary "${GITHUB_STEP_SUMMARY:-/dev/null}" --json "${REPORT_DIR}/engine_coverage.json"
    exit 0
fi

python3 scripts/ci/coverage_diff.py "${BASE}" "${REPORT_DIR}/changed.diff"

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
