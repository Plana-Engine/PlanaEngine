# r39cmp.sh <tag> <scene path>.. : reflections Off and High with the ray hit shading as it is now
cd /c/PlanaEngine.worktrees/rays; T=$1; shift
for p in "$@"; do s=$(basename $p .scene.json); WARM=600 python scratch/toggle.py $p 0,0,1920,1080 "${T}off={\"screen_reflection_quality\":\"Off\"}" "${T}high={\"screen_reflection_quality\":\"High\"}" 2>&1 | tail -1 | cut -c1-300
for q in off high; do mv scratch/rounds/tg_$T$q.png scratch/rounds/r39/${s}_$T$q.png; done; done
