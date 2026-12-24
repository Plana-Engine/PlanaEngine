cd /c/PlanaEngine.worktrees/rays; F=engine/render/shaders/PbrLit.slang; mkdir -p scratch/pom/gpu
for r in 1 2; do for c in base off on; do
 [ $c = base ] && cp scratch/pom/PbrLit_base.slang $F || cp scratch/pom/PbrLit_new.slang $F
 D=-1; [ $c = on ] && D=0.0326; python scratch/reliefcook.py $D > scratch/pom/cook.log 2>&1 || echo COOKFAIL
 for d in n23 d23; do EXE=plana_hi5.exe python scratch/reliefgpu.py $d > scratch/pom/gpu/${c}_${d}_$r.txt 2>&1; echo $c $d $r $?; grep "^ALL" scratch/pom/gpu/${c}_${d}_$r.txt; done; done; done
cp scratch/pom/PbrLit_new.slang $F; echo DONE
