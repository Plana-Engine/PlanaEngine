import json,glob,struct,os,math
import numpy as np
from PIL import Image
# texel density of the walls: texture size over the metres one repeat covers
R="content/local/models/"
def acc(j,b,i):
  a=j["accessors"][i]; v=j["bufferViews"][a["bufferView"]]; n={"SCALAR":1,"VEC2":2,"VEC3":3,"VEC4":4}[a["type"]]; t={5123:"u2",5125:"u4",5126:"f4",5121:"u1"}[a["componentType"]]; o=v.get("byteOffset",0)+a.get("byteOffset",0); s=v.get("byteStride",0); c=np.dtype(t).itemsize*n
  if s and s!=c: return np.stack([np.frombuffer(b,t,n,o+k*s) for k in range(a["count"])])
  return np.frombuffer(b,t,a["count"]*n,o).reshape(-1,n)
for m in("modular_urban_apartments_facade","modular_factory_facade","city_alley_kit"):
  f=sorted(glob.glob(R+m+"/*.gltf"))[0]; j=json.load(open(f,encoding="utf8")); b=open(os.path.join(R,m,j["buffers"][0]["uri"]),"rb").read(); D={}
  for me in j["meshes"]:
    for p in me["primitives"]:
      if "TEXCOORD_0" not in p["attributes"]: continue
      P=acc(j,b,p["attributes"]["POSITION"]); U=acc(j,b,p["attributes"]["TEXCOORD_0"]); I=acc(j,b,p["indices"]).ravel().astype(int).reshape(-1,3); A=np.linalg.norm(np.cross(P[I[:,1]]-P[I[:,0]],P[I[:,2]]-P[I[:,0]]),axis=1); q=U[I[:,1]]-U[I[:,0]]; r=U[I[:,2]]-U[I[:,0]]; B=abs(q[:,0]*r[:,1]-q[:,1]*r[:,0]); D.setdefault(p["material"],[0,0]); D[p["material"]][0]+=A.sum(); D[p["material"]][1]+=B.sum()
  for k,(A,B) in D.items():
    mt=j["materials"][k]; t=mt.get("pbrMetallicRoughness",{}).get("baseColorTexture")
    if not t or B<=0: continue
    im=Image.open(os.path.join(R,m,j["images"][j["textures"][t["index"]]["source"]]["uri"])); mm=math.sqrt(A/B); print(m,mt["name"],im.size,"one repeat %.2f m, %d texels/m"%(mm,im.size[0]/mm))
