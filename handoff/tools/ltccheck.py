import sys; sys.path.insert(0,"scripts/content"); import numpy as np, fit_area_light_table as F
b=open("scratch/ltc.dds","rb").read(); T=np.frombuffer(b[-64*64*8:],"<f2").reshape(64,64,4).astype(float)
for a in(0,1):
    d=np.abs(np.diff(T,axis=a)).max(2); i=np.argwhere(d>.15); print("axis",a,"jumps>.15:",len(i),i[:14].tolist())
def table(cosv,r):
    y=np.sqrt(1-cosv)*63; x=r*63; y0,x0=min(int(y),62),min(int(x),62); fy,fx=y-y0,x-x0
    return (T[y0,x0]*(1-fx)+T[y0,x0+1]*fx)*(1-fy)+(T[y0+1,x0]*(1-fx)+T[y0+1,x0+1]*fx)*fy
def poly(P):  # clipped cosine integral of polygon
    out=[]
    for i in range(len(P)):
        a,b=P[i],P[(i+1)%len(P)]
        if a[2]>0: out.append(a)
        if (a[2]>0)!=(b[2]>0): t=a[2]/(a[2]-b[2]); out.append(a+t*(b-a))
    if len(out)<3: return 0.
    q=[p/np.linalg.norm(p) for p in out]; s=0
    for i in range(len(q)):
        a,b=q[i],q[(i+1)%len(q)]; c=np.cross(a,b); n=np.linalg.norm(c)
        if n>1e-12: s+=np.arctan2(n,a@b)*c[2]/n
    return abs(s)/2/np.pi
rng=np.random.default_rng(1); R={}
for k in range(1500):
    cv=rng.uniform(.05,1); r=rng.choice([.1,.2,.35,.5,.7,.9]); V=np.array([np.sqrt(1-cv*cv),0,cv])
    # panel near the mirror direction
    mir=np.array([-V[0],0,cv]); c=mir*rng.uniform(1,4)+rng.normal(size=3)*.4; u=F.unit(rng.normal(size=3)); n=F.unit(-c+rng.normal(size=3)*.3); u=F.unit(np.cross(n,u)); w=np.cross(n,u); hx,hy=.27,.42
    P=np.array([c-u*hx-w*hy,c+u*hx-w*hy,c+u*hx+w*hy,c-u*hx+w*hy])
    g=(np.arange(160)+.5)/80-1; X,Y=np.meshgrid(g,g); pts=c+X[...,None]*u*hx+Y[...,None]*w*hy; d2=(pts**2).sum(-1); L=pts/np.sqrt(d2)[...,None]; cl=np.abs((L*n).sum(-1)); val,_=F.ggx_lobe(V[None,None],L,max(r,.045)); ref=(val*cl/d2).mean()*4*hx*hy
    gg=(np.arange(200)+.5)/200; U1,U2=[q.ravel() for q in np.meshgrid(gg,gg)]; a=r*r; ch=np.sqrt((1-U2)/(1+(a*a-1)*U2)); sh=np.sqrt(1-ch*ch); H=np.stack([sh*np.cos(2*np.pi*U1),sh*np.sin(2*np.pi*U1),ch],-1); LL=2*(H@V)[:,None]*H-V; f,p=F.ggx_lobe(V[None],LL,r); E=(f/p).mean()
    m=table(cv,r); Mi=np.array([[m[0],0,m[1]],[0,1,0],[m[2],0,m[3]]]); est=poly((Mi@P.T).T)*E
    R.setdefault(r,[]).append((ref,est,E))
for r in sorted(R):
    a=np.array(R[r]); s=a[:,0]>a[:,2]*.05; q=a[s,1]/a[s,0]; print("rough",r,"n",s.sum(),"est/ref p10 %.2f med %.2f p90 %.2f"%tuple(np.percentile(q,[10,50,90])),"mean abs err / lobe energy %.4f"%(np.abs(a[:,1]-a[:,0])/a[:,2]).mean(), "sum ratio %.3f"%(a[:,1].sum()/a[:,0].sum()))
