#!/usr/bin/env bash
# CI only, after scripts/ci/test.sh --coverage.
#   coverage.sh <report dir> <base commit or ''>
# Without a base commit it reports the line coverage of the whole engine, in total and per module
# (scripts/ci/coverage_summary.py: one line in the log, a table in the job summary, <report dir>/engine_coverage.json);
# that never fails.
# With a base commit it checks the change instead: it fails when the tests run less than MIN_PERCENT of the lines in
# engine/, tools/ and games/ that the change adds or edits. scripts/ci/coverage_diff.py leaves out lines that only
# moved and calls of the log macros. Lines that Linux does not compile carry no counts. The report per file, with the
# numbers of the lines that no test runs, goes to the job summary.
set -euo pipefail

usage="usage: coverage.sh <report dir> <base commit or ''>"
REPORT_DIR="${1:?${usage}}"
BASE="${2?${usage}}"
MIN_PERCENT=80
mkdir -p "${REPORT_DIR}"

if [ -z "${BASE}" ]; then
    cargo llvm-cov report --json --summary-only --output-path "${REPORT_DIR}/summary.json"
    python3 -I -B scripts/ci/coverage_summary.py "${REPORT_DIR}/summary.json" \
        --summary "${GITHUB_STEP_SUMMARY:-/dev/null}" --json "${REPORT_DIR}/engine_coverage.json"
    exit 0
fi

python3 -m pip install --quiet diff-cover==12.0.0
cargo llvm-cov report --cobertura --output-path "${REPORT_DIR}/coverage.xml"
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
    echo "Add or extend a test that runs them (AGENTS.md rule tests-with-every-change)." >&2
fi
exit "${status}"
