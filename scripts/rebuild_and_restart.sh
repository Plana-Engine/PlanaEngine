#!/usr/bin/env sh
# Rebuild and restart for the DevTools AI chat (Linux; Windows uses rebuild_and_restart.ps1). The engine starts
# this script, quits, and the script waits for it to exit, rebuilds the executables, and starts the engine again in
# the same scene, where the chat reads the build result and continues the conversation.
# Usage: sh scripts/rebuild_and_restart.sh <plan.json>  (written by plana::agent::WriteAiChatRestartPlan)
# PLANA_REBUILD_COMMAND overrides the build command (tests use it to skip a real build).
set -u
PLAN="$1"

plan_value() {
    python3 -c 'import json, sys
value = json.load(open(sys.argv[1], encoding="utf-8"))[sys.argv[2]]
print("\n".join(value) if isinstance(value, list) else value)' "${PLAN}" "$1"
}

WAIT_PID="$(plan_value wait_process_id)"
BUILD_DIR="$(plan_value build_directory)"
EXECUTABLE="$(plan_value executable)"
LOG_PATH="$(plan_value log_path)"
RESULT_PATH="$(plan_value result_path)"

# 1. Wait for the engine to exit, so its executables can be relinked.
if [ "${WAIT_PID}" -gt 0 ] 2>/dev/null; then
    WAITED=0
    while kill -0 "${WAIT_PID}" 2>/dev/null && [ "${WAITED}" -lt 600 ]; do
        sleep 0.1
        WAITED=$((WAITED + 1))
    done
fi

# 2. Build the targets from the plan.
if [ -n "${PLANA_REBUILD_COMMAND:-}" ]; then
    sh -c "${PLANA_REBUILD_COMMAND}" >"${LOG_PATH}" 2>&1
    EXIT_CODE=$?
else
    set -- --build "${BUILD_DIR}"
    TARGETS="$(plan_value targets)"
    if [ -n "${TARGETS}" ]; then
        set -- "$@" --target
        for TARGET in ${TARGETS}; do
            set -- "$@" "${TARGET}"
        done
    fi
    cmake "$@" >"${LOG_PATH}" 2>&1
    EXIT_CODE=$?
fi

# 3. Leave the result for the restarted engine, then start it (the previous executable after a failed build).
printf '{"build_exit_code": %d}\n' "${EXIT_CODE}" >"${RESULT_PATH}"
if [ -x "${EXECUTABLE}" ]; then
    python3 -c 'import json, os, subprocess, sys
plan = json.load(open(sys.argv[1], encoding="utf-8"))
subprocess.Popen([plan["executable"]] + plan["arguments"], cwd=plan["working_directory"] or None,
                 stdin=subprocess.DEVNULL, start_new_session=True)' "${PLAN}"
else
    echo "Executable '${EXECUTABLE}' is missing after the build; start the engine by hand." >&2
fi
