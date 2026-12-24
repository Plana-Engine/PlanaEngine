# Stains where walls really get them: streaks from the ends of sills, drips under cornices, grime at the base.
import json,math,os,subprocess,sys,numpy as np
from PIL import Image
sys.path.insert(0,"scratch/plaster"); from maps import tileable_noise,evenly_spread
N=512; R=np.random.default_rng(7); v,u=np.mgrid[0:N,0:N]/(N-1.0); ss=lambda a,b,x:(lambda t:t*t*(3-2*t))(np.clip((x-a)/(b-a),0,1))
def column(f): # one value per column, smooth
  x=np.fft.irfft(np.fft.rfft(R.standard_normal(N))*np.r_[0,np.arange(1,N//2+1)**-f*1.0],N); return np.argsort(np.argsort(x))/(N-1.0)
def save(n,a):
  a=np.clip(a,0,1)**.62; g=evenly_spread(tileable_noise(R,1.6)); c=np.stack([.80+.2*g]*3,-1); Image.fromarray((np.dstack([c,a])*255+.5).astype(np.uint8),"RGBA").save(f"scratch/stain/{n}.png")
edge=ss(0,.05,u)*ss(0,.05,1-u)
for i in range(3): # streaks: columns of their own length, dense at both ends of the sill
  ends=np.exp(-((u-.1)/.07)**2)+np.exp(-((u-.9)/.07)**2); C=column(.75)[None,:]; F=column(.35)[None,:]; g=evenly_spread(tileable_noise(R,1.5,stretch=(1.0,5.0)))
  L=np.clip(.2+.62*C**1.5+.4*ends,.05,.98); a=(1-ss(.25*L,L,v))*(.25+.75*np.clip(.55*C+.6*ends,0,1))*(.55+.45*F)*(.6+.4*g)*edge*ss(0,.10,v+.05*(F-.5)); save(f"leak_{i}",a)
for i in range(2): # base: splash and damp, densest at the ground, ragged top
  g=evenly_spread(tileable_noise(R,1.7)); f=evenly_spread(tileable_noise(R,1.1)); h=1-v; top=.35+.5*g; a=(1-ss(.3*top,top,h))*(.55+.45*f)*ss(0,.12,u)*ss(0,.12,1-u); save(f"base_{i}",a)
for i in range(2): # beside a pipe: runs down from a joint, ragged on both sides, soft at both ends
  g=evenly_spread(tileable_noise(R,1.6,stretch=(1.0,2.5))); f=evenly_spread(tileable_noise(R,1.1,stretch=(1.0,3.0))); W=.45+.75*g; a=(1-ss(.55*W,W,np.abs(u-.5)*2.1+.12*f))*ss(0,.3,v+.18*(g-.5))*(1-ss(.55,.97,v+.2*(g-.5)))*(.5+.5*f)*ss(0,.06,v)*ss(0,.06,1-v)*edge; save(f"pipe_{i}",a)
A={}
for n in[f"pipe_{i}" for i in range(2)]+[f"leak_{i}" for i in range(3)]+[f"base_{i}" for i in range(2)]:
  r=subprocess.run([os.path.abspath("build/windows-release/bin/plana_cooker.exe"),"--input",f"scratch/stain/{n}.png","--output","scratch/stain/out","--prefix",f"engine://textures/tmp_stain/{n}","--json"],capture_output=True,text=True); assert '"ok": true' in r.stdout,r.stdout+r.stderr
import shutil,glob
m=json.load(open("scratch/plaster/man_unc.json",encoding="utf8")); o=json.load(open("scratch/stain/out/asset_manifest.json",encoding="utf8")); m["assets"].update(o["assets"]); json.dump(m,open("content/cooked/asset_manifest.json","w",encoding="utf8"),indent=2)
for f in glob.glob("scratch/stain/out/*.passet"): shutil.copy(f,"content/cooked/")
G=json.load(open("C:/PlanaEngine/content/local/models/modular_urban_apartments_facade/modular_urban_apartments_facade.gltf",encoding="utf8"))
def box(i):
  P=[G["accessors"][p["attributes"]["POSITION"]] for p in G["meshes"][i]["primitives"]]; return np.min([p["min"] for p in P],0),np.max([p["max"] for p in P],0)
BIN=open("C:/PlanaEngine/content/local/models/modular_urban_apartments_facade/modular_urban_apartments_facade.bin","rb").read()
def sill(i): # what sticks out of the wall in the lowest 15 cm
  V=[]
  for p in G["meshes"][i]["primitives"]:
    c=G["accessors"][p["attributes"]["POSITION"]]; b=G["bufferViews"][c["bufferView"]]; o=b.get("byteOffset",0)+c.get("byteOffset",0); st=b.get("byteStride",12); V.append(np.array([np.frombuffer(BIN,np.float32,3,o+k*st) for k in range(c["count"])]))
  V=np.concatenate(V); V=V[V[:,1]<V[:,1].min()+.35]; V=V[V[:,2]>V[:,2].max()-.03]; return V.min(0),V.max(0)
[print(m,*[q.round(2) for q in sill(m)]) for m in (128,131,134,135,136,137,144,145,146)]
os.makedirs("content/local/scenes/tmp_stain",exist_ok=True)
for d in("day","night"):
  s=json.load(open(f"content/local/scenes/tmp_gap/lookdev_{d}.scene.json",encoding="utf8")); r=np.random.default_rng(3); D=[]
  s["entities"]=[e for e in s["entities"] if e.get("components",{}).get("Decal",{}).get("base_color_texture_path")!="engine://decals/grime_stain"]
  def put(c,x,y,w,h,tex,op,col=(.10,.085,.065)):
    T=c["Transform"]; p=T["position"]; yaw=T.get("rotation",[0,0,0])[1]; t=math.radians(yaw)
    D.append({"name":f"Stain_{len(D)}","components":{"Decal":{"base_color_texture_path":f"engine://textures/tmp_stain/{tex}","color":list(col),"opacity":round(op,3),"roughness":.9,"roughness_blend":.6,"size_m":[round(float(w),3),round(float(h),3),.16]},"Transform":{"position":[round(float(q),3) for q in (p[0]+x*math.cos(t),p[1]+y,p[2]-x*math.sin(t))],"rotation":[0.0,(yaw+180+180)%360-180.0,0.0]}}})
  for e in s["entities"]:
    c=e.get("components",{}); k=c.get("Mesh",{}).get("mesh_asset_path","")
    if k.endswith("modular_metal_gutter/mesh_1") and c["Transform"]["position"][0]<0: # a pipe leaks at its joints
      p=c["Transform"]["position"]; h=r.uniform(1.4,2.4); put({"Transform":{"position":[-2.9,p[1],p[2]],"rotation":[0,-90,0]}},-.3,-h/2+.45,.96,h,f"pipe_{r.integers(2)}",1.0)
    if "modular_urban_apartments_facade/mesh_" not in k: continue
    a,b=box(int(k.rsplit("_",1)[1])); n=e["name"]; x=-(a[0]+b[0])/2; w=b[0]-a[0]
    if n.startswith("window"): a,b=sill(int(k.rsplit("_",1)[1])); x=-(a[0]+b[0])/2; w=b[0]-a[0]
    if n.startswith("window") and r.random()<.8: h=r.uniform(.9,1.5); put(c,x,a[1]+.03-h/2,w-.04,h,f"leak_{r.integers(3)}",r.uniform(.7,1.0))
    if n.startswith("crown"): h=r.uniform(.6,1.4); put(c,x,a[1]+.02-h/2,w*1.02,h,f"leak_{r.integers(3)}",r.uniform(.6,.95))
    if n.startswith("wall") and c["Transform"]["position"][1]<.5: h=r.uniform(1.0,1.7); put(c,x,h/2-.05,w*1.25,h,f"base_{r.integers(2)}",r.uniform(.6,.85))
  s["entities"]+=D; json.dump(s,open(f"content/local/scenes/tmp_stain/lookdev_{d}.scene.json","w",encoding="utf8"),indent=2); print(d,len(D))
