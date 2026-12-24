# roundcap.py tag: the fixed views of a polishing round
import subprocess,os,sys,glob,shutil
from PIL import Image
W=os.getcwd().replace("\\","/"); t=sys.argv[1]; E=os.environ.get("EXE","plana.exe"); O=f"scratch/rounds/{t}"; os.makedirs(O,exist_ok=True)
S={"walk_day":("engine://local/scenes/tmp_gap/walk_day.scene.json",242),"walk_night":("engine://local/scenes/tmp_gap/walk_night.scene.json",242),"face":("engine://local/scenes/tmp_gap/face.scene.json",122),"indoor":("engine://scenes/lookdev_indoor.scene.json",152),"lookday":("engine://scenes/lookdev_day.scene.json",92),"looknight":("engine://scenes/lookdev_night.scene.json",92)}
for n,(s,f) in S.items():
  D="scratch/round_tmp"; shutil.rmtree(D,ignore_errors=True)
  subprocess.run([f"{W}/build/windows-release/bin/{E}","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",s,"--width","1920","--height","1080","--frames",str(f),"--write-movie",D],cwd=W,capture_output=True)
  g=sorted(glob.glob(D+"/*.png")); print(n,len(g),flush=True)
  if g: Image.open(g[-2]).convert("RGB").save(f"{O}/{n}.png")
