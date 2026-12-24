import subprocess,os,json,shutil,glob
from PIL import Image
W=os.getcwd().replace("\\","/"); P="engine/render/shaders/PbrLit.slang"; k=open(P,"rb").read(); o=Image.new("RGB",(1640,520))
V=(("strength",open("scratch/pl_strength.slang","rb").read()),)
s=json.load(open("content/scenes/lookdev_day.scene.json",encoding="utf8"))
try:
  for i,(n,b) in enumerate(V):
    open(P,"wb").write(b); shutil.rmtree("scratch/ball",ignore_errors=True)
    r=subprocess.run([f"{W}/build/windows-release/bin/plana_ms.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene","engine://scenes/lookdev_day.scene.json","--width","640","--height","480","--frames","62","--write-movie","scratch/ball"],cwd=W,capture_output=True)
    f=sorted(glob.glob("scratch/ball/*.png"))[-1]; Image.open(f).save(f"scratch/shots/ball_{n}.png")
finally: open(P,"wb").write(k)
