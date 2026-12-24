# r36films.sh <scene> : films both random patterns with two sequences each, one after another
cd /c/PlanaEngine.worktrees/rays
for v in ign pcg; do for s in 0 1; do python scratch/r36try.py $v $s; bash scratch/mvcap.sh r36_$v$s plana_ghi $1; done; done
cp scratch/srefl_l.slang engine/render/shaders/ScreenReflections.slang
