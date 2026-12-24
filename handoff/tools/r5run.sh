set -e
cd /c/PlanaEngine.worktrees/rays
cmd //c "start /belownormal /b /wait powershell -ExecutionPolicy Bypass -File scripts/dev/build.ps1 -Preset windows-release -SkipTests" > scratch/b.log 2>&1 || true
if grep -E "error C|error LNK|build stopped" scratch/b.log; then exit 1; fi
cp build/windows-release/bin/plana.exe build/windows-release/bin/plana_mp.exe
git add engine/render/src/Renderer.cpp engine/render/src/RendererInitialize.cpp engine/render/src/RendererScene.cpp engine/render/src/RendererState.h engine/rhi/include/plana/rhi/RhiTypes.h engine/rhi/src/DeviceResources.cpp
git commit -q -m "Sample materials from a finer mip under temporal anti-aliasing

Without a bias the grain of the road kept less than half of the detail
that an 8K render has.

Co-Authored-By: Claude Opus 5.6 <noreply@anthropic.com>"
git log --oneline -1
bash scratch/mvcap.sh mpday plana_mp; bash scratch/mvcap.sh mpnight plana_mp walk_night
python -B scratch/flickm.py mv_mpday walk_day | head -1; python -B scratch/flickm.py mv_mpnight walk_night | head -1
python -B scratch/detail.py scratch/rounds/mv/lock3.png scratch/rounds/mv/mpday.png scratch/rounds/mv/nlock3.png scratch/rounds/mv/mpnight.png
MSYS_NO_PATHCONV=1 wsl -d plana-linux -- nice -n 10 bash /mnt/c/PlanaEngine.worktrees/auto-exposure/scratch/gold.sh $(git rev-parse HEAD)
