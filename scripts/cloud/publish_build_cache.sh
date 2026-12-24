#!/usr/bin/env bash
# Only for .github/workflows/cloud-build-cache.yml: uploads what scripts/cloud/vcpkg.sh and the headless-debug build
# after it left behind to the GitHub Release `cloud-build-cache`. <build start> is a Unix time taken before the build;
# compiler cache entries the build did not use are left out.
# Usage: publish_build_cache.sh <build start>
set -euo pipefail

build_start="$1"
release=cloud-build-cache
work="$(mktemp -d)"

gh release view "${release}" > /dev/null 2>&1 || gh release create "${release}" --prerelease --latest=false \
    --title "Cloud build cache" --notes "Files for scripts/cloud/vcpkg.sh. Not a release of the engine."

ports="$(sed -n 's/^VCPKG_INSTALLED_DIR:[A-Z]*=//p' build/headless-debug/CMakeCache.txt)"
archive="$(basename "${ports}").tar.zst"
published="$(gh release view "${release}" --json assets --jq '.assets[].name')"
if ! grep -qx "${archive}" <<< "${published}"; then
    tar -C "$(dirname "${ports}")" --exclude=complete -cf - "$(basename "${ports}")" | zstd -q -T0 -10 -o "${work}/${archive}"
    gh release upload "${release}" "${work}/${archive}"
fi

ccache --evict-older-than "$(($(date +%s) - build_start))s"
tar -C "${HOME}/.cache/ccache" -cf - . | zstd -q -T0 -3 -o "${work}/ccache.tar.zst"
gh release upload "${release}" "${work}/ccache.tar.zst" --clobber
ls -l "${work}"
