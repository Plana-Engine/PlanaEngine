#!/usr/bin/env bash
# Refreshes this backup: a bundle of the local branches of the city alley work, the alley scenes and the scratch scripts.
# Restore a branch:  git fetch <this folder>/branches.bundle refs/heads/<branch>:refs/heads/<branch>
set -euo pipefail
B=/c/PlanaEngine_backup/city-alley-2026-12-22; W=/c/PlanaEngine.worktrees
cd /c/PlanaEngine
mapfile -t R < <(git for-each-ref --format='%(refname)' refs/heads/claude)
git bundle create -q "$B/new.bundle" "${R[@]}" --not 6432017792af39a8cddc3f0f1da503f102f22596
git bundle verify -q "$B/new.bundle"; mv "$B/new.bundle" "$B/branches.bundle"; git bundle list-heads "$B/branches.bundle"
mkdir -p "$B/scenes" "$B/scratch"
if [ -d $W/city-alley ]; then
  cp -r $W/city-alley/content/local/scenes/. "$B/scenes/"
  tar -C $W/city-alley/scratch --exclude=./lookdev --exclude=./pan --exclude=./motion --exclude=./cooker --exclude=./ph -cf - . | (mkdir -p "$B/scratch/city-alley" && tar -C "$B/scratch/city-alley" -xf -)
  (cd $W/city-alley && git diff) > "$B/city-alley-uncommitted.patch"
fi
for w in auto-exposure exposure-pr; do if [ -d $W/$w/scratch ]; then mkdir -p "$B/scratch/$w"; cp -r $W/$w/scratch/. "$B/scratch/$w/"; fi; done
