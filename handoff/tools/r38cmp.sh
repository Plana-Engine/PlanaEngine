# r38cmp.sh <tag> <scene>.. : reflections Off and High with the shader as it is now
cd /c/PlanaEngine.worktrees/rays; T=$1; shift
for s in "$@"; do WARM=400 python scratch/toggle.py content/local/scenes/tmp_gap/$s.scene.json 0,0,1920,1080 "${T}off={\"anti_aliasing\":\"Taa\",\"screen_reflection_quality\":\"Off\"}" "${T}high={\"screen_reflection_quality\":\"High\"}" 2>&1 | tail -1 | cut -c1-400
mkdir -p scratch/rounds/r38; for q in off high; do mv scratch/rounds/tg_$T$q.png scratch/rounds/r38/${s}_$T$q.png; done; done
