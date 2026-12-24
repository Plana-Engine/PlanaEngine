# pick.sh commits..: cherry-picks until one conflicts, and shows that conflict
for c in "$@"; do git cherry-pick $c > scratch/cp.log 2>&1 || { echo "STOP $c"; git status --short | grep -E "^(UU|AA|DU|UD|AU|UA)"; git diff | cut -c1-190 | head -${N:-220}; break; }; echo ok $c; done
