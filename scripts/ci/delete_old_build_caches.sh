#!/usr/bin/env bash
# CI only: after a main push saved build cache entry <keep>, deletes the older entries whose key starts with
# <prefix>, so superseded compiler caches do not crowd the vcpkg archives out of the 10 GB Actions cache.
# ci.yml passes a prefix that includes the runner image version, so entries of another image (still in use while
# GitHub rolls a new image out) are kept; GitHub evicts them after 7 days without use.
# Needs GH_TOKEN with actions: write and GH_REPO.
set -euo pipefail

prefix="${1:?usage: delete_old_build_caches.sh <prefix> <keep>}"
keep="${2:?usage: delete_old_build_caches.sh <prefix> <keep>}"

entries=$(gh cache list --key "$prefix" --limit 100 --json id,key,createdAt)
kept_at=$(jq -r --arg keep "$keep" '.[] | select(.key == $keep) | .createdAt' <<< "$entries")
if [ -z "$kept_at" ]; then
    echo "Cache entry $keep not found; deleting nothing."
    exit 0
fi
# Only entries created before ours: a newer main push may already have saved its own.
jq -r --arg keep "$keep" --arg at "$kept_at" '.[] | select(.key != $keep and .createdAt < $at) | "\(.id) \(.key)"' \
    <<< "$entries" | while read -r id key; do
    echo "Deleting $key"
    gh cache delete "$id" || echo "::warning::Could not delete cache entry $key"
done
