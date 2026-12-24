# r31films.sh variant.. : films each variant with two random sequences, all at once; the shaders are read when an engine starts
cd /c/PlanaEngine.worktrees/rays
for v in "$@"; do for s in 0 1; do python scratch/r31try.py $v $s; bash scratch/mvcap.sh r31_$v$s plana_ghi walk_night & until [ $(ls scratch/mv_r31_$v$s 2>/dev/null | wc -l) -gt 3 ]; do sleep 1; done; done; done
cp scratch/srefl_orig.slang engine/render/shaders/ScreenReflections.slang; wait; echo done
