from PIL import Image
import numpy as np,sys
g=lambda p,s=1:np.asarray((lambda i:i.resize((1920,1080),Image.BOX) if s>1 else i)(Image.open(p).convert("L"))).astype(float)
def hp(a,b):
  k=a[b[1]:b[3],b[0]:b[2]]; l=(k[:-2,1:-1]+k[2:,1:-1]+k[1:-1,:-2]+k[1:-1,2:])/4; return np.abs(k[1:-1,1:-1]-l).mean()
B={"road near":(1150,900,1500,1070),"road far":(1100,650,1200,760),"kerb":(1500,880,1650,930),"brick":(1550,450,1690,700),"plaster":(100,200,420,600)}
print("%-14s"%"",*["%10s"%b for b in B])
for p in sys.argv[1:]: a=g(p); print("%-14s"%p.split("/")[-1][:-4],*["%10.2f"%hp(a,b) for b in B.values()])
