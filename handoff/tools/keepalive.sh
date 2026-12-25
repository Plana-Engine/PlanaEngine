# Pushes one commit that holds every local tip, on top of the last one.
set -e; cd /c/PlanaEngine.worktrees/rays; git fetch -q origin claude/project-thread-jz0gra; P=$(git rev-parse FETCH_HEAD)
R=$(git for-each-ref --format='%(refname)' refs/heads/claude/next-* refs/heads/claude/graphics-lighting refs/heads/claude/graphics-quality); N=""
for t in $(git merge-base --independent $R); do git merge-base --is-ancestor $t $P || N="$N -p $t"; done
[ -n "$N" ] || { echo "nothing new"; exit; }
K=$(git commit-tree claude/next-handoff^{tree} -p $P $N -m "Keep-alive: local tips of the graphics polishing (not for a pull request)

Read handoff/HANDOFF.md first.

Co-Authored-By: Claude Opus 5.6 <noreply@anthropic.com>")
git push -q origin $K:refs/heads/claude/project-thread-jz0gra; git branch -f claude/project-thread-jz0gra $K
echo "pushed $K on $P"; git rev-list --count $R --not $(git ls-remote origin refs/heads/claude/project-thread-jz0gra | cut -f1)
