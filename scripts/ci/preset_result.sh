#!/usr/bin/env bash
# CI only: the result of one preset's matrix jobs, for its required check "Windows (<preset>)" or "Linux (<preset>)".
# Usage: preset_result.sh "<job name prefix>"   (e.g. "Linux (headless-debug) ", with the trailing space)
# Needs GH_TOKEN, GH_REPO, GITHUB_RUN_ID and MATRIX_RESULT (needs.<matrix job>.result).
# Fails when the matrix was cancelled or skipped, when no job of the preset is found, or when any of them did not
# succeed; prints each job of the preset with its result, and for each failed job the log lines that name the cause.
set -euo pipefail

PREFIX="$1"
case "${MATRIX_RESULT}" in
    success | failure) ;;
    *)
        echo "::error::The matrix jobs ended as '${MATRIX_RESULT}'."
        exit 1
        ;;
esac

for ATTEMPT in 1 2 3 4 5 6 7 8 9 10 11 12; do
    JOBS=$(gh api "repos/${GH_REPO}/actions/runs/${GITHUB_RUN_ID}/jobs?filter=latest&per_page=100" \
        --jq ".jobs[] | select(.name | startswith(\"${PREFIX}\")) | \"\\(.conclusion) \\(.name)\"")
    if ! echo "${JOBS}" | grep -q '^null '; then
        break
    fi
    echo "A job of this preset has no conclusion yet (attempt ${ATTEMPT}); waiting."
    sleep 10
done
if [ -z "${JOBS}" ]; then
    echo "::error::No job named '${PREFIX}...' in this run."
    exit 1
fi
echo "${JOBS}"
if echo "${JOBS}" | grep -qv '^success '; then
    # Reporting only: for each failed job, the lines of its log that name the cause (an error, a failed test, a
    # sanitizer report, an uncovered changed line, a package that could not be installed), in this check's log and
    # as annotations. A log that cannot be read still leaves this check failed.
    CAUSE_PATTERN='(: |\) ?: )(fatal )?error|^error:|: FAILED:|^SUMMARY: [A-Za-z]+Sanitizer|Missing lines'
    CAUSE_PATTERN+='|\((Failed|Timeout|SEGFAULT|Exception|Subprocess aborted|Child aborted)\)'
    CAUSE_PATTERN+='|Unable to locate package|Could not resolve host|No space left on device'
    FAILED=$(gh api "repos/${GH_REPO}/actions/runs/${GITHUB_RUN_ID}/jobs?filter=latest&per_page=100" \
        --jq ".jobs[] | select((.name | startswith(\"${PREFIX}\")) and .conclusion == \"failure\") | \"\\(.id)\\t\\(.name)\"" \
        || true)
    while IFS=$'\t' read -r JOB_ID JOB_NAME; do
        [ -n "${JOB_ID}" ] || continue
        CAUSES=$(gh api "repos/${GH_REPO}/actions/jobs/${JOB_ID}/logs" | sed -E 's/^[0-9-]+T[0-9:.]+Z ?//' \
            | grep -E -A3 --no-group-separator "${CAUSE_PATTERN}" \
            | grep -vE '^##\[|__run_co_compile|^\s*[0-9]+/[0-9]+ Test|\(Skipped\)' | awk '!seen[$0]++' | head -n 40 || true)
        TITLE=$(sed -e 's/%/%25/g' -e 's/:/%3A/g' -e 's/,/%2C/g' <<< "${JOB_NAME}")
        echo "::group::What failed in ${JOB_NAME}"
        echo "::stop-commands::preset-result-quote"
        echo "${CAUSES:-No line names the cause; read the job log.}"
        echo "::preset-result-quote::"
        echo "::endgroup::"
        grep -E "${CAUSE_PATTERN}" <<< "${CAUSES}" | head -n 10 | sed 's/%/%25/g' \
            | while IFS= read -r LINE; do echo "::error title=${TITLE}::${LINE}"; done || true
    done <<< "${FAILED}"
    echo "::error::A job of this preset did not succeed: read the failing '${PREFIX}...' job above."
    exit 1
fi
