cd /c/PlanaEngine.worktrees/rays; cp scratch/pom/PbrLit_new.slang engine/render/shaders/PbrLit.slang
for c in on; do python scratch/reliefcook.py 0.0326 0.35 > scratch/pom/cook.log 2>&1 || echo COOKFAIL
 for t in day night; do O=scratch/walkwall_${t}_$c; rm -rf $O; build/windows-release/bin/plana_hi5.exe --render --no-validation --no-hot-reload --content-root $PWD/content --scene engine://local/scenes/tmp_gap/walkwall_$t.scene.json --width 1920 --height 1080 --frames 330 --write-movie $O > scratch/walkwall.log 2>&1; echo $c $t $? $(ls $O | wc -l); done; done
