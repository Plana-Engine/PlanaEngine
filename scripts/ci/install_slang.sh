#!/usr/bin/env bash
# CI only: unpacks the Slang compiler into a new folder and tells the later steps of the job where it is.
# usage: install_slang.sh <folder>
set -euo pipefail

VERSION=2026.24.2
if [ "$RUNNER_OS" = Windows ]; then
    name="slang-$VERSION-windows-x86_64.zip"
    sha256=fb138ece3d9d67ecd34006a19cd08e60e089e3bbe2fab6949f6ae7f09bada757
else
    name="slang-$VERSION-linux-x86_64.tar.gz"
    sha256=3f44ec49175057f46ec4391d632c0ee32088e44c84b621694f744684cf39bafc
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
