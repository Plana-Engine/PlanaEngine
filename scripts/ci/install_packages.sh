#!/usr/bin/env bash
# CI only: installs Ubuntu packages on a GitHub runner, made to survive three faults that failed jobs which a rerun
# passed:
# - packages.microsoft.com answers 403 for its runner source, and `apt-get update` then exits 100 ("no longer
#   signed"). CI installs nothing from it (Ubuntu archive only), so its source files are removed first.
# - Some runners come up without the Ubuntu archive in their apt sources, so `apt-get install` fails with "Unable to
#   locate package nasm". When apt does not know the first package after the update, this adds the standard Ubuntu
#   archive (universe included) and updates the package lists again.
# - The archive that runners use sometimes sends 30 kB/s, which held a job for 45 minutes. After a time limit the rest
#   comes from the main archive.
# usage: install_packages.sh <package>...
set -euo pipefail

add_ubuntu_archive() {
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
}

# Keeps what it got when the time is over.
download() {
    local limit_sec="$1"
    shift
    sudo timeout "$limit_sec" apt-get update || return 1
    if ! apt-cache show "$1" > /dev/null 2>&1; then
        echo "::warning::apt does not know $1; adding the Ubuntu archive sources and updating again."
        add_ubuntu_archive
        sudo timeout "$limit_sec" apt-get update || return 1
    fi
    sudo timeout "$limit_sec" apt-get install --yes --no-install-recommends --download-only "$@"
}

for source in /etc/apt/sources.list.d/*; do
    if [ -f "$source" ] && grep -q 'packages\.microsoft\.com' "$source"; then
        echo "Removing apt source ${source} (packages.microsoft.com; CI installs nothing from it)."
        sudo rm -f "$source"
    fi
done
# Without it, each install rebuilds the index of the manual pages.
sudo rm -f /var/lib/man-db/auto-update

if ! download 90 "$@"; then
    echo "::warning::The packages did not come within the time limit; taking the rest from archive.ubuntu.com."
    { grep -rl 'azure\.archive\.ubuntu\.com' /etc/apt || true; } | xargs -r sudo sed -i 's/azure\.archive\.ubuntu\.com/archive.ubuntu.com/'
    download 900 "$@"
fi
sudo apt-get install --yes --no-install-recommends "$@"
