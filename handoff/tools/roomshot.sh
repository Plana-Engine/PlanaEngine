# roomshot.sh <exe> <tag> : the four views of the test room, tiled in rank/s.png
cd /c/PlanaEngine.worktrees/rays; for v in window door dark back; do timeout 60 build/windows-release/bin/$1.exe --render --no-validation --no-hot-reload --content-root $PWD/content --scene engine://local/scenes/tmp_gap/room_$v.scene.json --width 1920 --height 1080 --frames 240 --capture $(cygpath -w $PWD/scratch/rounds/r35/room_${v}_$2.png) >scratch/err.log 2>&1 || tail -2 scratch/err.log; done; grep -E "WARN|ERROR" scratch/err.log | head -5
python - $2 <<'P'
import sys; from PIL import Image
r=Image.new("RGB",(1932,1086))
for i,v in enumerate(("window","door","dark","back")): r.paste(Image.open(f"scratch/rounds/r35/room_{v}_{sys.argv[1]}.png").convert("RGB").resize((960,540)),((i%2)*972,i//2*546))
r.save("scratch/rounds/rank/s.png")
P
