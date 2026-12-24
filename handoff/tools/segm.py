import sys,os,numpy as np
sys.argv,names=[sys.argv[0]],sys.argv[1:]
sys.path.insert(0,"scratch"); import taam as t
from collections import defaultdict
A=defaultdict(list); lp=lambda e:t.box(e.astype(np.float64),3)/49
for d in("day","night"):
  t.D=d
  for i,f in enumerate((110,230,430)):
    r0,r1=(t.g(f"scratch/lookdev/truth/{d}_r{k}.png") for k in(f,f+1)); S=t.flow(f,r0,r1); x=t.X+(t.X-t.C[0])*S; y=t.Y+(t.Y-t.C[1])*S
    q=lambda n,k:t.g(f"scratch/seg/{n}/{d}{i}/frame_{k:06d}.png"); raw=q("raw",50); diff=np.abs(lp(raw)-lp(r0))
    ok=(np.abs(t.cub(r1,x,y)-r0)<6)&(diff<6)&(x<1900)&(y<1060)&(t.X>20)&(t.Y>20); ch=lambda a,b:np.abs(t.cub(b,x,y)-a)[ok].mean()
    # ghosting: smooth difference from the frame without history where the character is, which the stills cannot judge
    who=(diff>8); T=ch(r0,r1)
    for n in names+["raw","truth"]:
      m0,m1=(r0,r1) if n=="truth" else (q(n,50),q(n,51)); a,b=t.hp(m0)[ok],t.hp(r0)[ok]; k=float(a@b/(b@b)); u=float(np.sqrt(((a-k*b)**2).mean()/(b**2).mean()))
      A[n].append((k,u,np.abs(m0-r0)[ok].mean(),ch(m0,m1),np.abs(lp(m0)-lp(raw))[who].mean() if i==2 else np.nan))
print("name         detail  false  error  flicker  smear(char)   | detail per place: day x3, night x3")
for n,v in A.items(): m=np.nanmean(np.array(v),0); print(f"{n:12s} {m[0]:.2f}   {m[1]:.2f}   {m[2]:.2f}   {m[3]:.2f}    {m[4]:.2f}   | "+" ".join(f"{x[0]:.2f}" for x in v)+" | flicker "+" ".join(f"{x[3]:.2f}" for x in v))
