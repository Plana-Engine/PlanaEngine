cd /c/PlanaEngine.worktrees/rays
for c in off on; do
 python - $c > scratch/pom/cook.log 2>&1 <<'P' || echo COOKFAIL
import sys; sys.path.insert(0,"scripts/content"); import fetch_city_alley as f
if sys.argv[1]=="off": f.WALL_RELIEF={}
f.cook_wall(f.default_cooker(),f.FACTORY,"brick",.5 if sys.argv[1]=="off" else f.WALL_DIRT[f.FACTORY,"brick"])
P
 for t in day night; do O=scratch/walkwall_${t}_$c; rm -rf $O; build/windows-release/bin/plana_d.exe --render --no-validation --no-hot-reload --content-root $PWD/content --scene engine://local/scenes/tmp_gap/walkwall_$t.scene.json --width 1920 --height 1080 --frames 330 --write-movie $O > scratch/walkwall.log 2>&1; echo $c $t $? $(ls $O | wc -l); done; done; echo DONE
