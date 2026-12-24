import struct,io,numpy as np
from PIL import Image
d=open("content/cooked/d2c1124a-2963-4572-5209-82f898cb220d.passet","rb").read()
tot=sum(max(1,(512>>k)//4)**2*16 for k in range(10)); off=len(d)-tot; print("header",off)
def dds(w,b): return b"DDS "+struct.pack("<7I44x",124,0x81007,w,w,len(b),0,1)+struct.pack("<8I",32,4,0x30315844,0,0,0,0,0)+struct.pack("<5I",0x1000,0,0,0,0)+struct.pack("<5I",98,3,0,1,0)+b
lin=lambda c:np.where(c<=.04045,c/12.92,((c+.055)/1.055)**2.4); enc=lambda l:np.where(l<=.0031308,l*12.92,1.055*l**(1/2.4)-.055)
src=np.asarray(Image.open("scratch/plaster/layer_noise.png")).astype(float)/255; src=np.dstack([lin(src[...,:3]),src[...,3]])
o=off
for k in range(5):
  w=512>>k; n=(w//4)**2*16; a=np.asarray(Image.open(io.BytesIO(dds(w,d[o:o+n]))).convert("RGBA")).astype(float)/255; o+=n; a=np.dstack([lin(a[...,:3]),a[...,3]])
  r=src if k==0 else r.reshape(w,2,w,2,4).mean((1,3))
  g=np.abs(np.diff(a,axis=1)); G=np.abs(np.diff(r,axis=1)); e=np.arange(w-1)%4==3
  print("mip",k,"rmse",np.sqrt(((a-r)**2).mean((0,1))).round(3),"step at block edge/inside: bc7",(g[:,e].mean((0,1))/g[:,~e].mean((0,1))).round(2),"source",(G[:,e].mean((0,1))/G[:,~e].mean((0,1))).round(2),"std",r.std((0,1)).round(2))
  if k in(0,1,2):
    np.save(f"scratch/bc_{k}.npy",np.stack([a,r]))
