# Commits scratch/ho/HANDOFF.md, the texts of the backup folder and given tools onto claude/next-handoff without a checkout.
set -e; cd /c/PlanaEngine.worktrees/rays; B=/c/PlanaEngine_backup/city-alley-2026-12-22; export GIT_INDEX_FILE=$PWD/scratch/ho/index; git read-tree claude/next-handoff
put(){ git update-index --add --cacheinfo 100644,$(git hash-object -w "$1"),"$2"; }
put scratch/ho/HANDOFF.md handoff/HANDOFF.md; put $B/merge_todo.md handoff/merge_todo.md; put scratch/gappage/index.html handoff/page/index.html
for x in a b c; do put $B/pr_bundle_${x}_ko.md handoff/pr/pr_bundle_${x}_ko.md; done
for t in "$@"; do put scratch/$t handoff/tools/$t; done
C=$(git commit-tree $(git write-tree) -p claude/next-handoff -m "Update the handoff notes

Co-Authored-By: Claude Opus 5.6 <noreply@anthropic.com>"); git update-ref refs/heads/claude/next-handoff $C; rm $GIT_INDEX_FILE; git show --stat --format=%h $C | tail -12
