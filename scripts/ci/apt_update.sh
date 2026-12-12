#!/usr/bin/env bash
# CI only: `apt-get update` on a GitHub Ubuntu runner, made to survive two runner-image faults that failed jobs which a
# rerun passed:
# - packages.microsoft.com answers 403 for its runner source, and `apt-get update` then exits 100 ("no longer
#   signed"). CI installs nothing from it (Ubuntu archive and Mull's Cloudsmith repository only), so its source files
#   are removed first.
# - Some runners come up without the Ubuntu archive in their apt sources, so `apt-get install` fails with "Unable to
#   locate package ninja-build". When apt does not know ninja-build after the update, this adds the standard Ubuntu
#   archive (universe included) and updates the package lists again.
set -euo pipefail

for source in /etc/apt/sources.list.d/*; do
    if [ -f "$source" ] && grep -q 'packages\.microsoft\.com' "$source"; then
        echo "Removing apt source ${source} (packages.microsoft.com; CI installs nothing from it)."
        sudo rm -f "$source"
    fi
done
sudo apt-get update

if apt-cache show ninja-build > /dev/null 2>&1; then
    exit 0
fi
echo "::warning::apt does not know ninja-build; adding the Ubuntu archive sources and updating again."
. /etc/os-release
sudo tee /etc/apt/sources.list.d/plana-ubuntu-fallback.sources > /dev/null << SOURCES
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
SOURCES
sudo apt-get update
apt-cache show ninja-build > /dev/null
