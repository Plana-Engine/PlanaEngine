cd /c/PlanaEngine.worktrees/rays; mkdir -p scratch/pom/gpu
for r in 1 2; do for c in off on; do
 python - $c > scratch/pom/cook.log 2>&1 <<'P' || echo COOKFAIL
import sys; sys.path.insert(0,"scripts/content"); import fetch_city_alley as f
if sys.argv[1]=="off": f.WALL_RELIEF={}
f.cook_wall(f.default_cooker(),f.FACTORY,"brick",.5 if sys.argv[1]=="off" else f.WALL_DIRT[f.FACTORY,"brick"])
P
 for d in n23 d23; do EXE=plana_d.exe python scratch/reliefgpu.py $d > scratch/pom/gpu/new_${c}_${d}_$r.txt 2>&1; echo $c $d $r $(grep "^ALL" scratch/pom/gpu/new_${c}_${d}_$r.txt); done; done; done
