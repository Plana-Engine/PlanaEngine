import json,struct,gzip,numpy as np
def glb(p):
  d=open(p,"rb").read(); n=struct.unpack("<I",d[12:16])[0]; j=json.loads(d[20:20+n]); return j,d[20+n+8:]
def qm(q):
  x,y,z,w=np.array(q)/np.linalg.norm(q); return np.array([[1-2*(y*y+z*z),2*(x*y-z*w),2*(x*z+y*w)],[2*(x*y+z*w),1-2*(x*x+z*z),2*(y*z-x*w)],[2*(x*z-y*w),2*(y*z+x*w),1-2*(x*x+y*y)]])
def rest(j):
  par={c:i for i,n in enumerate(j["nodes"]) for c in n.get("children",[])}; M={}
  def m(i):
    if i not in M:
      n=j["nodes"][i]; L=np.eye(4)
      if "matrix" in n: L=np.array(n["matrix"]).reshape(4,4).T
      else: L[:3,:3]=qm(n.get("rotation",[0,0,0,1]))*np.array(n.get("scale",[1,1,1])); L[:3,3]=n.get("translation",[0,0,0])
      M[i]=(m(par[i]) if i in par else np.eye(4))@L
    return M[i]
  for i in range(len(j["nodes"])): m(i)
  return M,par
j,_=glb("content/models/vroid_sample_a/vroid_sample_a.vrm"); M,par=rest(j); print(j["extensionsUsed"][:6])
hb={b["bone"]:b["node"] for b in j["extensions"]["VRM"]["humanoid"]["humanBones"]}
g,_=glb("content/models/mpfb2_human/mpfb2_human.glb"); MG,pg=rest(g); print([n.get("name") for n in g["nodes"]][:70])
c=json.load(gzip.open("content/models/mpfb2_human/clips/Idle.json.gz")); print(list(c["frames"][0]["rotations"]))
for k in ("hips","leftUpperLeg","leftUpperArm","leftLowerArm","leftHand","rightHand","leftMiddleProximal","leftFoot"): print(k,M[hb[k]][:3,3].round(3) if k in hb else None)
print("----")
F=np.array([-1,1,-1.])
gn={n.get("name"):i for i,n in enumerate(g["nodes"])}
mp={"hips":"pelvis","leftUpperLeg":"thigh_l","leftLowerLeg":"calf_l","leftShoulder":"clavicle_l","leftUpperArm":"upperarm_l","leftLowerArm":"lowerarm_l","leftHand":"hand_l","leftMiddleProximal":"middle_01_l","spine":"spine_01","chest":"spine_02","upperChest":"spine_03"}
mp.update({k.replace("left","right"):v[:-1]+"r" for k,v in mp.items() if k.startswith("left")})
A={k:M[n][:3,3]*F for k,n in hb.items() if k in mp}; B={k:MG[gn[v]][:3,3] for k,v in mp.items()}
for k in B:
  if k.startswith("left") or k=="hips": print(k,"vroid",A[k].round(3),"mpfb",B[k].round(3))
CH=[("hips",None),("spine","hips"),("chest","spine"),("upperChest","chest")]
for s in("left","right"): CH+=[(s+"UpperLeg","hips"),(s+"LowerLeg",s+"UpperLeg"),(s+"Shoulder","upperChest"),(s+"UpperArm",s+"Shoulder"),(s+"LowerArm",s+"UpperArm"),(s+"Hand",s+"LowerArm"),(s+"MiddleProximal",s+"Hand")]
def straight(P): # rest arm turned to a T pose, as the avatar does
  P=dict(P)
  for s,sx in(("left",1),("right",-1)):
    for a,b in((s+"UpperArm",s+"LowerArm"),(s+"LowerArm",s+"Hand"),(s+"Hand",s+"MiddleProximal")):
      pass
    q={k:P[k] for k in P}; o=P[s+"UpperArm"]
    for a,b in((s+"UpperArm",s+"LowerArm"),(s+"LowerArm",s+"Hand"),(s+"Hand",s+"MiddleProximal")):
      q[b]=q[a]+np.array([sx,0,0])*np.linalg.norm(P[b]-P[a])
    P=q
  return P
def pose(P,R,T=True):
  P=straight(P) if T else P; W={}; X={}
  for k,p in CH:
    r=qm(R[k]) if k in R else np.eye(3)
    if p is None: W[k]=r; X[k]=P[k]
    else: W[k]=W[p]@r; X[k]=X[p]+W[p]@(P[k]-P[p])
  return X
for f in(0,100,200):
  R=c["frames"][f]["rotations"]
  for n,P in(("vroid",A),("mpfb",B)):
    X=pose(P,R)
    for s in("left","right"):
      u,l=X[s+"UpperLeg"],X[s+"LowerLeg"]; d=(l-u)/np.linalg.norm(l-u)
      print(f,n,s,"hip half %.3f shoulder half %.3f"%(abs(P[s+"UpperLeg"][0]),abs(X[s+"UpperArm"][0])),"wrist x %.3f z %.3f y-over-hipjoint %.3f; knuckle x %.3f z %.3f"%(abs(X[s+"Hand"][0]),X[s+"Hand"][2]-X["hips"][2],X[s+"Hand"][1]-u[1],abs(X[s+"MiddleProximal"][0]),X[s+"MiddleProximal"][2]-X["hips"][2]))
