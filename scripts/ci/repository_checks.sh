#!/usr/bin/env bash
# Runs every cmake/Check*.cmake repository check (doc-paths-exist, architecture, content paths, local
# content refs, app icon, style names) and the string table check without configuring or building. CI's Lint job always
# runs it: a pull request that changes only docs/ and *.md files skips the C++ build, but these checks read the
# documents. So does scripts/check/check.sh. A local build has the same checks as CTest tests (label repo_checks).
set -uo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
failed=()
run_check() {
    local name="$1"
    shift
    echo "::group::$name"
    if "$@"; then
        echo "::endgroup::"
    else
        echo "::endgroup::"
        echo "::error::$name failed"
        failed+=("$name")
    fi
}
for check in "$root"/cmake/Check*.cmake; do
    run_check "$(basename "$check")" cmake "-DSOURCE_ROOT=$root" -P "$check"
done
run_check check_localization.py python3 -B "$root/scripts/check/check_localization.py" --quiet
if [ "${#failed[@]}" -gt 0 ]; then
    echo "Failed repository checks: ${failed[*]}"
    exit 1
fi
echo "All repository checks passed."
