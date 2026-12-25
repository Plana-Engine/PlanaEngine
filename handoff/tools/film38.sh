# film38.sh <name> <scene> <frames> [High|Off] : the last 8 frames of a film with that reflection quality
cd /c/PlanaEngine.worktrees/rays; [ -e content/config ] && { echo "content/config exists"; exit 1; }
trap 'rm -r content/config' EXIT; mkdir content/config; echo "{\"schema_version\":1,\"values\":{\"screen_reflection_quality\":\"${4:-High}\"}}" > content/config/render.json
rm -rf scratch/mv_$1; build/windows-release/bin/plana.exe --render --no-validation --no-hot-reload --content-root $PWD/content --scene engine://local/scenes/tmp_gap/$2.scene.json --width 1920 --height 1080 --frames $3 --write-movie scratch/mv_$1 >scratch/err.log 2>&1 || tail -3 scratch/err.log
mkdir -p scratch/rounds/f38_$1; i=0; for f in $(ls scratch/mv_$1/*.png | tail -8); do cp $f scratch/rounds/f38_$1/$i.png; i=$((i+1)); done; rm -rf scratch/mv_$1
