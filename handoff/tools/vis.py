# vis.py <scene> <mode,...> [exe]: one camera of the alley in several view modes, in rounds/v
import subprocess,sys,json
W="C:/PlanaEngine.worktrees/lightbase"; J=[]
for m in sys.argv[2].split(","):
  J.append((m,subprocess.Popen([W+"/build/windows-release/bin/"+(sys.argv[3] if len(sys.argv)>3 else "plana.exe"),"--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",f"engine://local/scenes/tmp_gap/{sys.argv[1]}.scene.json","--width","1920","--height","1080","--rpc",json.dumps({"jsonrpc":"2.0","id":1,"method":"tuning_patch","params":{"domain":"render","patch":{"screen_reflection_quality":"High","visualization_mode":m}}}),"--frames","120","--capture",f"C:/PlanaEngine.worktrees/rays/scratch/rounds/v/{sys.argv[1]}_{m}.png"],stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True,encoding="utf8",errors="replace",cwd=W)))
for m,p in J: o=p.communicate(timeout=200)[0]; print(m,p.returncode,"" if not p.returncode else o[-400:])
