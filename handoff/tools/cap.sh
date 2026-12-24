# cap.sh frames scene...: the last frame of each scene, drawn as the game draws it, into scratch/rounds/rank (3 at a time)
cd /c/PlanaEngine.worktrees/rays; F=$1; shift
cap(){ rm -rf scratch/mv_$1; build/windows-release/bin/${EXE:-plana_hi4}.exe --render --no-validation --no-hot-reload --content-root $PWD/content --scene engine://local/scenes/tmp_gap/$1.scene.json --width 1920 --height 1080 --frames $F --write-movie scratch/mv_$1 > scratch/$1.log 2>&1; cp $(ls scratch/mv_$1/*.png | tail -1) scratch/rounds/rank/$1.png; rm -rf scratch/mv_$1; }
N=0; for s in "$@"; do cap $s & N=$((N+1)); [ $((N%3)) = 0 ] && wait; done; wait
