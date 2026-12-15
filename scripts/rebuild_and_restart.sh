#!/usr/bin/env sh
# Rebuild and restart for the DevTools AI chat (Linux; Windows uses rebuild_and_restart.ps1). The engine starts
# this script, quits, and the script waits for it to exit, rebuilds the executables, and starts the engine again
# where the game was (Fast Restart), where the chat reads the build result and continues the conversation.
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

# 1. Wait for the engine to exit, so its executables can be relinked. One that has not exited after a minute is
# stopped: it already quit, and a second engine would start beside it. The times go to the top of the log.
WAIT_LINE=""
ENGINE_STOPPED=false
if [ "${WAIT_PID}" -gt 0 ] 2>/dev/null; then
    WAITED=0
    while kill -0 "${WAIT_PID}" 2>/dev/null && [ "${WAITED}" -lt 600 ]; do
        sleep 0.1
        WAITED=$((WAITED + 1))
    done
    if kill -0 "${WAIT_PID}" 2>/dev/null; then
        kill -9 "${WAIT_PID}" 2>/dev/null
        ENGINE_STOPPED=true
        WAIT_LINE="Engine (process ${WAIT_PID}) had not exited after 60 s; stopped it."
    else
        WAIT_LINE="Engine (process ${WAIT_PID}) exited after $((WAITED / 10)) s."
    fi
fi

now_ms() {
    python3 -c 'import time; print(int(time.time() * 1000))'
}

# 2. Build the targets from the plan.
if [ -n "${WAIT_LINE}" ]; then
    printf '%s\n' "${WAIT_LINE}" >"${LOG_PATH}"
else
    : >"${LOG_PATH}"
fi
BUILD_START_MS="$(now_ms)"
if [ -n "${PLANA_REBUILD_COMMAND:-}" ]; then
    sh -c "${PLANA_REBUILD_COMMAND}" >>"${LOG_PATH}" 2>&1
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
    cmake "$@" >>"${LOG_PATH}" 2>&1
    EXIT_CODE=$?
fi

# 3. Leave the result for the restarted engine (with the build time and when it starts, for the times the chat shows),
# then start it (the previous executable after a failed build).
LAUNCHED_MS="$(now_ms)"
BUILD_MS=$((LAUNCHED_MS - BUILD_START_MS))
printf '{"build_exit_code": %d, "engine_stopped": %s, "build_sec": %d.%03d, "launched_unix_ms": %s}\n' \
    "${EXIT_CODE}" "${ENGINE_STOPPED}" "$((BUILD_MS / 1000))" "$((BUILD_MS % 1000))" "${LAUNCHED_MS}" >"${RESULT_PATH}"
if [ -x "${EXECUTABLE}" ]; then
    python3 -c 'import json, os, subprocess, sys
plan = json.load(open(sys.argv[1], encoding="utf-8"))
subprocess.Popen([plan["executable"]] + plan["arguments"], cwd=plan["working_directory"] or None,
                 stdin=subprocess.DEVNULL, start_new_session=True)' "${PLAN}"
else
    echo "Executable '${EXECUTABLE}' is missing after the build; start the engine by hand." >&2
fi
