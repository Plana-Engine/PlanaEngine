# dbg.sh <name> : renders room_back with the debug code in scratch/dbg.txt put before the return of ShadeHit, then restores
cd /c/PlanaEngine.worktrees/rays
python - <<'P'
s=open("scratch/rhs_orig.slang",encoding="utf8").read(); a="    return Albedo * (Direct * (1.0 / Pi) + Indirect) + Emissive;"; assert a in s
open("engine/render/shaders/RayHitShading.slang","w",encoding="utf8",newline="\n").write(s.replace(a,open("scratch/dbg.txt").read()+a))
P
timeout 60 build/windows-release/bin/plana_ghi.exe --render --no-validation --no-hot-reload --content-root $PWD/content --scene engine://local/scenes/tmp_gap/room_back.scene.json --width 1920 --height 1080 --frames 240 --capture $(cygpath -w $PWD/scratch/rounds/r35/dbg_$1.png) >scratch/err.log 2>&1 || tail -3 scratch/err.log
cp scratch/rhs_orig.slang engine/render/shaders/RayHitShading.slang
