#!/usr/bin/env bash
# CI only: run after `apt-get update` on a GitHub Ubuntu runner.
# Some runners come up without the Ubuntu archive in their apt sources, so `apt-get install` fails with
# "Unable to locate package ninja-build" (4 runs in 24 h on 2026-12-10; a rerun passed). When apt does not know
# ninja-build, this adds the standard Ubuntu archive (universe included) and updates the package lists again.
set -euo pipefail

if apt-cache show ninja-build > /dev/null 2>&1; then
    exit 0
fi
echo "::warning::apt does not know ninja-build; adding the Ubuntu archive sources and updating again."
. /etc/os-release
sudo tee /etc/apt/sources.list.d/plana-ubuntu-fallback.sources > /dev/null << EOF
Types: deb
URIs: http://archive.ubuntu.com/ubuntu/
Suites: ${VERSION_CODENAME} ${VERSION_CODENAME}-updates ${VERSION_CODENAME}-backports
Components: main restricted universe multiverse
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg

Types: deb
URIs: http://security.ubuntu.com/ubuntu/
Suites: ${VERSION_CODENAME}-security
Components: main restricted universe multiverse
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
EOF
sudo apt-get update
apt-cache show ninja-build > /dev/null
