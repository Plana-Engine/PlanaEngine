#!/usr/bin/env bash
# CI only: the result of one preset's matrix jobs, for its required check "Windows (<preset>)" or "Linux (<preset>)".
# Usage: preset_result.sh "<job name prefix>"   (e.g. "Linux (headless-debug) ", with the trailing space)
# Needs GH_TOKEN, GH_REPO, GITHUB_RUN_ID and MATRIX_RESULT (needs.<matrix job>.result).
# Fails when the matrix was cancelled or skipped, when no job of the preset is found, or when any of them did not
# succeed; prints each job of the preset with its result, and for each failed job what made it fail
# (scripts/ci/failure_summary.py).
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
    # Name what failed in each failed job (scripts/ci/failure_summary.py): annotations on this check, its log and its
    # job summary. Reporting only: a log that cannot be read or summarized still leaves this check failed.
    FAILED=$(gh api "repos/${GH_REPO}/actions/runs/${GITHUB_RUN_ID}/jobs?filter=latest&per_page=100" \
        --jq ".jobs[] | select((.name | startswith(\"${PREFIX}\")) and .conclusion == \"failure\") | \"\\(.id)\\t\\(.html_url)\\t\\(.name)\"" \
        || true)
    LOG_FILE=$(mktemp)
    while IFS=$'\t' read -r JOB_ID JOB_URL JOB_NAME; do
        [ -n "${JOB_ID}" ] || continue
        if gh api "repos/${GH_REPO}/actions/jobs/${JOB_ID}/logs" > "${LOG_FILE}"; then
            python3 -B scripts/ci/failure_summary.py "${LOG_FILE}" "${JOB_NAME}" "${JOB_URL}" || true
        else
            echo "Could not read the log of '${JOB_NAME}' (${JOB_URL})."
        fi
    done <<< "${FAILED}"
    rm -f "${LOG_FILE}"
    echo "::error::A job of this preset did not succeed: read the failing '${PREFIX}...' job above."
    exit 1
fi
