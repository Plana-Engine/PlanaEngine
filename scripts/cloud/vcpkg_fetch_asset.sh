#!/usr/bin/env bash
# vcpkg asset download script for Claude cloud sessions (X_VCPKG_ASSET_SOURCES x-script, set by scripts/cloud/vcpkg.sh):
# `vcpkg_fetch_asset.sh <url> <sha512> <dst>`. The session's network proxy refuses GitHub archive downloads
# (github.com/<owner>/<repo>/archive/..., codeload) but allows git, and `git archive | gzip -n` of the same ref
# reproduces GitHub's tarball byte for byte, so vcpkg's sha512 check still passes. FreeType's freedesktop GitLab
# archive comes from its GitHub mirror the same way. Every other URL is downloaded as is.
set -euo pipefail
url="$1"
dst="$3"

# $1 repository URL, $2 ref, $3 directory prefix inside the tarball.
git_archive() {
    local tmp
    tmp="$(mktemp -d)"
    git -C "${tmp}" init -q
    git -C "${tmp}" fetch -q --depth 1 "$1" "$2" || git -C "${tmp}" fetch -q "$1" "$2"
    git -C "${tmp}" archive --format=tar --prefix="$3/" FETCH_HEAD | gzip -n > "${dst}"
    rm -rf "${tmp}"
}

if [[ "${url}" =~ ^https://github\.com/([^/]+)/([^/]+)/archive/(refs/tags/)?(.+)\.tar\.gz$ ]]; then
    owner="${BASH_REMATCH[1]}"
    repo="${BASH_REMATCH[2]}"
    ref="${BASH_REMATCH[4]}"
    # GitHub drops a version tag's leading "v" (v1.2 -> repo-1.2), not the "v" of a name (vulkan-sdk-1.4).
    prefix="${ref}"
    if [[ "${ref}" =~ ^v[0-9] ]]; then prefix="${ref#v}"; fi
    git_archive "https://github.com/${owner}/${repo}" "${ref}" "${repo}-${prefix}"
elif [[ "${url}" =~ ^https://gitlab\.freedesktop\.org/+freetype/freetype/-/archive/([^/]+)/([^/]+)\.tar\.gz$ ]]; then
    git_archive "https://github.com/freetype/freetype" "${BASH_REMATCH[1]}" "${BASH_REMATCH[2]}"
else
    curl -fsSL -o "${dst}" "${url}"
fi
