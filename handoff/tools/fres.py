import sys; sys.path.insert(0,"scripts/content"); import numpy as np
s=open("scratch/onept.py").read(); exec(s[:s.index("for camy")].replace("64,128,4","64,192,4"))
def polyv(P):
    out=[]
    for i in range(len(P)):
        a,b=P[i],P[(i+1)%len(P)]
        if a[2]>0: out.append(a)
        if (a[2]>0)!=(b[2]>0): t=a[2]/(a[2]-b[2]); out.append(a+t*(b-a))
    if len(out)<3: return np.zeros(3)
    q=[p/np.linalg.norm(p) for p in out]; s=np.zeros(3)
    for i in range(len(q)):
        a,b=q[i],q[(i+1)%len(q)]; c=np.cross(a,b); n=np.linalg.norm(c)
        if n>1e-12: s+=np.arctan2(n,a@b)*c/n
    return s*np.sign(s[2])
rng=np.random.default_rng(3); fr5=lambda c:(1-np.clip(c,0,1))**5
for r in(.1,.2,.35,.5,.7,1.):
  A=[]
  for k in range(400):
    cv=rng.uniform(.06,1)**1.3; cv=max(cv,.06); V=np.array([np.sqrt(1-cv*cv),0,cv]); mir=np.array([-V[0],0,cv]); sz=rng.uniform(.2,2.); c=mir*2+rng.normal(size=3)*.5; n=F.unit(-c+rng.normal(size=3)*.8); u=F.unit(np.cross(n,F.unit(rng.normal(size=3)))); w=np.cross(n,u)
    C=np.array([c+u*sz*a*.5+w*sz*b*.5 for a,b in((-1,-1),(1,-1),(1,1),(-1,1))]); g=(np.arange(140)+.5)/70-1; X,Y=np.meshgrid(g,g); p=c+(X[...,None]*u+Y[...,None]*w)*sz*.5; d2=(p**2).sum(-1); L=p/np.sqrt(d2)[...,None]
    val,_=F.ggx_lobe(V[None,None],L,r,'f0'); v9,_=F.ggx_lobe(V[None,None],L,r,'f90'); ref=((val*.04+v9)*np.abs(L@n)/d2).mean()*sz*sz
    m=look(cv,r,0); m9=look(cv,r,64); e=look(cv,r,128)[:2]; M9=np.array([[m9[0],0,m9[1]],[0,1,0],[m9[2],0,m9[3]]]); I9=polyv((M9@C.T).T)[2]/2/np.pi; Mi=np.array([[m[0],0,m[1]],[0,1,0],[m[2],0,m[3]]]); v=polyv((Mi@C.T).T); I=v[2]/2/np.pi
    split=I*(.04*e[0]+e[1])
    rep=I*.04*e[0]+I9*e[1]
    A.append((ref,split,rep,.04*e[0]+e[1]))
  A=np.array(A); print(r,"mean|err|/lobe split %.3f rep %.3f"%tuple((np.abs(A[:,i]-A[:,0])/A[:,3]).mean() for i in(1,2)),"sum ratio split %.3f rep %.3f"%tuple(A[:,i].sum()/A[:,0].sum() for i in(1,2)),[ "p5-95 %.2f-%.2f"%tuple(np.percentile((A[:,i]/A[:,0])[A[:,0]>.05*A[:,3]],[5,95])) for i in(1,2)])
