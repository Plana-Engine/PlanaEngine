exec(open("scratch/armfk.py").read().split('print("----")')[0].replace("print(","(lambda *a:None)("))
def verts(j,b,M,skip=()):
  T={5126:("<f4",4),5123:("<u2",2),5121:("u1",1),5125:("<u4",4)}
  def acc(i):
    a=j["accessors"][i]; v=j["bufferViews"][a["bufferView"]]; n={"VEC3":3,"VEC4":4,"SCALAR":1}[a["type"]]; t,s=T[a["componentType"]]; o=v.get("byteOffset",0)+a.get("byteOffset",0); st=v.get("byteStride",n*s)
    return np.stack([np.frombuffer(b,t,n,o+k*st) for k in range(a["count"])]) if st!=n*s else np.frombuffer(b,t,n*a["count"],o).reshape(-1,n)
  out=[]
  for n in j["nodes"]:
    if "mesh" not in n: continue
    for p in j["meshes"][n["mesh"]]["primitives"]:
      m=j["materials"][p["material"]]["name"]; P=acc(p["attributes"]["POSITION"]); I=np.unique(acc(p["indices"])); J=acc(p["attributes"]["JOINTS_0"]).astype(int)[I]; w=acc(p["attributes"]["WEIGHTS_0"])[I]; js=np.array(j["skins"][n["skin"]]["joints"]); d=js[J[np.arange(len(I)),w.argmax(1)]]
      out.append((m,P[I],d))
  return out
j,b=glb("content/models/vroid_sample_a/vroid_sample_a.vrm"); g,bg=glb("content/models/mpfb2_human/mpfb2_human.glb")
for n,J,B,MM,hy,wy in(("vroid",j,b,M,.861,.768),("mpfb",g,bg,MG,.898,.825)):
  nm=[x.get("name","") for x in J["nodes"]]
  for m,P,d in verts(J,B,MM):
    arm=np.array([any(t in nm[k].lower() for t in("arm","hand","finger","thumb","index","middle","ring","little","pinky","clav","shoulder")) for k in d]); s=(np.abs(P[:,1]-wy)<.03)&~arm
    if s.sum()>3: print(n,m,"at wrist height: half width %.3f, z %.3f..%.3f"%(np.abs(P[s,0]).max(),P[s,2].min(),P[s,2].max()))
