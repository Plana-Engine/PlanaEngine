#!/usr/bin/env bash
# CI only. The Linux headless-debug tests (PLANA_ENABLE_COVERAGE=ON) run on two runners, so coverage takes two steps:
#   coverage.sh counts <build dir> <tracefile>   after ctest on each test shard: that shard's line counts of
#                                                engine/tools/games as a gcovr JSON tracefile.
#   coverage.sh report <report dir> <base commit or ''> <tracefile>...
#                                                in the coverage job: merges the shards' tracefiles.
# The report always gives the whole-engine line coverage of engine/tools/games, in total and per module
# (scripts/ci/coverage_summary.py: one line in the log, a table in the job summary, <report dir>/engine_coverage.json);
# that part never fails.
# With a base commit it also checks the change: it fails when the tests run less than
# MIN_PERCENT of the engine/tools/games lines this pull request adds or changes. Lines in files the Linux build does
# not compile (Windows-only, SDL3 window or Editor code) carry no coverage data and are not counted. A line that
# starts a PLANA_LOG_* call is not counted either: most log lines sit on error paths tests cannot reach (a Vulkan call
# failing), and they hold no logic. Lines that only moved (a file split; git --color-moved) and `return core::Fail(...)`
# statements in engine/rhi and engine/render (they run only when the driver or GPU fails) are not counted either; see
# coverage_diff.py. Every other changed line still counts. The per-file report,
# with the uncovered line numbers, goes to the job summary.
set -euo pipefail

MODE="$1"
MIN_PERCENT=80
python3 -m pip install --quiet gcovr==8.9 diff-cover==12.0.0

if [ "${MODE}" = counts ]; then
    BUILD_DIR="$2"
    TRACEFILE="$3"
    mkdir -p "$(dirname "${TRACEFILE}")"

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

    gcovr --root . \
        --filter 'engine/' --filter 'tools/' --filter 'games/' \
        --merge-lines \
        --gcov-ignore-parse-errors=negative_hits.warn_once_per_file \
        --gcov-ignore-parse-errors=suspicious_hits.warn_once_per_file \
        --exclude-lines-by-pattern '^\s*PLANA_LOG_[A-Z]+\(.*' \
        --json "${TRACEFILE}" \
        "${BUILD_DIR}"
    exit 0
fi

if [ "${MODE}" != report ]; then
    echo "usage: coverage.sh counts <build dir> <tracefile> | report <report dir> <base commit or ''> <tracefile>..." >&2
    exit 2
fi
REPORT_DIR="$2"
BASE="$3"
shift 3
if [ "$#" -eq 0 ]; then
    echo "error: no coverage tracefiles (did a headless-debug test shard fail before writing its counts?)" >&2
    exit 1
fi
mkdir -p "${REPORT_DIR}"
tracefiles=()
for tracefile in "$@"; do
    tracefiles+=(--add-tracefile "${tracefile}")
done
gcovr --root . \
    --merge-lines \
    "${tracefiles[@]}" \
    --cobertura "${REPORT_DIR}/coverage.xml" \
    --json-summary "${REPORT_DIR}/summary.json"

python3 -I -B scripts/ci/coverage_summary.py "${REPORT_DIR}/summary.json" \
    --summary "${GITHUB_STEP_SUMMARY:-/dev/null}" --json "${REPORT_DIR}/engine_coverage.json"

if [ -z "${BASE}" ]; then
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
