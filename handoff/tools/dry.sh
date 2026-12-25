# dry.sh <base> <commit...>: which cherry-picks would conflict, in git objects only (no checkout). A conflict keeps "ours".
C=$1; shift; n=0
for c in "$@"; do
 O=$(git merge-tree --write-tree --name-only --merge-base=$c^ $C $c 2>/dev/null); s=$?; T=$(echo "$O"|head -1)
 if [ $s -ne 0 ]; then n=$((n+1)); echo "  $(git log -1 --format='%h %s' $c | cut -c1-90)"; echo "$O" | sed -n '2,/^$/p' | sed '/^$/d;s/^/      /'
  T=$(git merge-tree --write-tree -X ours --merge-base=$c^ $C $c 2>/dev/null | head -1); fi
 C=$(git commit-tree $T -p $C -m x)
done; echo "conflicting picks: $n, end $C"
