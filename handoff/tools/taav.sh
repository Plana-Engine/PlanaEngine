# usage: name json frames ; records the day walk with a tuning file, sequentially
mkdir -p content/config
echo "{\"schema_version\":1,\"values\":$2}" > content/config/render.json
rm -rf scratch/taa/$1; build/windows-release/bin/plana.exe --no-validation --no-hot-reload --content-root content --scene engine://local/scenes/tmp_gap/walk_${4:-day}.scene.json --width 1920 --height 1080 --write-movie scratch/taa/$1 --frames ${3:-122} > scratch/taa/$1.log 2>&1; grep -h "failed validation" scratch/taa/$1.log; rm -f content/config/render.json; rmdir content/config
