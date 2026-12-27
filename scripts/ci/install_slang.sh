#!/usr/bin/env bash
# CI only: unpacks the Slang compiler into a new folder and tells the later steps of the job where it is.
# usage: install_slang.sh <folder>
set -euo pipefail

VERSION=2026.12
if [ "$RUNNER_OS" = Windows ]; then
    name="slang-$VERSION-windows-x86_64.zip"
    sha256=6a2f63174bac4edb994b196f18024c27c4900395fd955b876ecd7a0492347dec
else
    name="slang-$VERSION-linux-x86_64.tar.gz"
    sha256=2409ecc7b6710783e05fd59792558c275c637e3e3c37fb5054fcfc858e570d82
fi
mkdir -p "$1"
folder="$(cd "$1" && pwd)"
curl -fsSL --retry 5 -o "$folder/$name" \
    "https://github.com/shader-slang/slang/releases/download/v$VERSION/$name"
echo "$sha256  $folder/$name" | sha256sum --check
cd "$folder"
if [ "$RUNNER_OS" = Windows ]; then
    7z x -y "$name" > /dev/null
    folder="$(cygpath -w "$folder")"
else
    tar -xzf "$name"
fi
echo "PLANA_SLANG_DIR=$folder" >> "$GITHUB_ENV"
