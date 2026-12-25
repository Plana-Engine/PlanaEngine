# filmroom.py <room_dark|room_door> <name>: last 24 frames of the walk with reflections High (set by a run-time request), in rounds/th_<d>
import subprocess,os,shutil,glob,sys
d,n=sys.argv[1:3]; W="C:/PlanaEngine.worktrees/lightbase"; O="C:/PlanaEngine.worktrees/rays/scratch/"; m=f"{O}tf_{d}_{n}"; shutil.rmtree(m,ignore_errors=True)
r=subprocess.run([W+"/build/windows-release/bin/plana.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",f"engine://local/scenes/tmp_gap/{d}.scene.json","--width","1920","--height","1080","--rpc",'{"jsonrpc":"2.0","id":1,"method":"tuning_patch","params":{"domain":"render","patch":{"screen_reflection_quality":"High"}}}',"--frames","70","--write-movie",m],stdin=subprocess.DEVNULL,capture_output=True,text=True,encoding="utf8",errors="replace",timeout=280,cwd=W)
L=sorted(glob.glob(m+"/*.png"))[-25:-1]; assert r.returncode==0 and len(L)==24,(r.returncode,(r.stdout+r.stderr)[-800:])
q=f"{O}rounds/th_{d}"; os.makedirs(q,exist_ok=True)
for i,f in enumerate(L): shutil.copy(f,f"{q}/{n}_{i:02d}.png")
shutil.rmtree(m); print(d,n,"ok")
