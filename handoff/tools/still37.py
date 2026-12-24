# still37.py <variant..>: the last frames of a film of a still view, as a player sees it (a capture averages only 8)
import subprocess,shutil,glob,os,sys
import numpy as np
from PIL import Image
S="engine/render/shaders/ScreenOcclusion.slang"; O=open(S,encoding="utf8",newline="").read()
q=open("scratch/r37films.py",encoding="utf8").read(); q=q[q.index('X="""'):q.index("s=sys.argv[1]")]
r=lambda t,x,y:(t.count(x)>0 or sys.exit("missing "+x)) and t.replace(x,y)
B=O.replace("\r\n","\n").replace("uint SliceCount = max(Push.AoSliceCount, 1u);","uint SliceCount = Push.AoSliceCount;"); exec(q.replace("sh(O","(lambda *a:B)(O"))
C={}
try:
  for k in sys.argv[1:]:
    open(S,"w",encoding="utf8",newline="\n").write(V[k]); d="scratch/mv_still"; shutil.rmtree(d,ignore_errors=True)
    subprocess.run([os.path.abspath("build/windows-release/bin/plana.exe"),"--render","--no-validation","--no-hot-reload","--content-root",os.path.abspath("content"),"--scene","engine://scenes/lookdev_materials.scene.json","--width","1920","--height","1080","--frames","150","--write-movie",d],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    f=sorted(glob.glob(d+"/*.png")); C[k]=[np.asarray(Image.open(x).convert("L")).astype(float)[400:725,0:400] for x in f[-10:-1]]; shutil.rmtree(d)
finally: open(S,"w",encoding="utf8",newline="").write(O)
w=C["ref"]; lo,hi=np.percentile(w[-1],2),np.percentile(w[-1],98); out=[]
for k,c in C.items():
  D=[(a-b)[70:240,40:260] for a,b in zip(c,w)]; print("%-5s rmse %.3f spread %.3f flicker %.3f"%(k,np.mean([(x**2).mean()**.5 for x in D]),np.mean([x.std() for x in D]),np.mean([(c[i+1]-c[i])[70:240,40:260].std() for i in range(8)])))
  out.append(Image.fromarray(np.clip((c[-1]-lo)/(hi-lo)*255,0,255).astype("uint8")).resize((800,650),0))
o=Image.new("L",(1600,650*((len(out)+1)//2)))
for i,x in enumerate(out): o.paste(x,(i%2*800,i//2*650))
o.save("scratch/rounds/still37.png")
