#!/usr/bin/env bash
# CI only: runs every cmake/Check*.cmake repository check (doc-paths-exist, architecture, content paths, local
# content refs, app icon, style names) without configuring or building. Used when a pull request changes only
# docs/ and *.md files: the C++ build is skipped there, but these checks read the documents and must still run.
# A full build runs the same scripts as CTest tests (tests/CMakeLists.txt).
set -uo pipefail

root="$(cd "$(dirname "$0")/../.." && pwd)"
failed=()
for check in "$root"/cmake/Check*.cmake; do
    name="$(basename "$check")"
    echo "::group::$name"
    if cmake "-DSOURCE_ROOT=$root" -P "$check"; then
        echo "::endgroup::"
    else
        echo "::endgroup::"
        echo "::error::$name failed"
        failed+=("$name")
    fi
done
if [ "${#failed[@]}" -gt 0 ]; then
    echo "Failed repository checks: ${failed[*]}"
    exit 1
fi
echo "All repository checks passed."
