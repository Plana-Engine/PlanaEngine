import numpy as np,sys
from PIL import Image,ImageFilter
s=sys.argv[1]; K=sys.argv[2].split(",")
L=lambda t,k:np.asarray(Image.open(f"scratch/rounds/mv_r37_{t}/{s}_{k:02d}.png").convert("L")).astype("float32")
low=lambda d:np.asarray(Image.fromarray(d).resize((240,135),Image.BOX).resize((1920,1080),Image.BILINEAR))
F=range(4,24,4); R={"all":(0,0,1920,1080),"wall":(130,350,440,600),"feet":(980,740,1140,860),"char":(1010,540,1100,800),"far":(790,130,1070,560),"bins":(380,640,720,900)}
ref={k:L("ref",k) for f in F for k in(f,f+1)}
print("%-5s"%"",*["%24s"%r for r in R],"  (rms to ref / fine rms / flicker)")
for t in K:
  o=[]; E=[(L(t,f)-ref[f],L(t,f+1)-ref[f+1]) for f in F]
  for x,y,X,Y in R.values():
    a=np.sqrt(np.mean([(d[0][y:Y,x:X]**2).mean() for d in E])); b=np.sqrt(np.mean([((d[0]-low(d[0]))[y:Y,x:X]**2).mean() for d in E])); c=np.sqrt(np.mean([((d[1]-d[0])[y:Y,x:X]**2).mean() for d in E])); o.append("%6.2f /%6.2f /%6.2f"%(a,b,c))
  print("%-5s"%t,*["%24s"%q for q in o])
