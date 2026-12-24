import numpy as np,sys
# floor pixels of the Floor view on a coarse grid, irradiance from the panel by 1024 shadow rays each
ys,xs=np.mgrid[380:1070:6,200:1900:6]; f=np.tan(np.radians(25)); a=np.radians(-24)
X=(xs+.5-960)/540*f; Y=(540-ys-.5)/540*f; d=np.stack([X,Y*np.cos(a)+np.sin(a),Y*np.sin(a)-np.cos(a)],-1); c=np.array([0,1.7,3.4])
t=-c[1]/d[...,1]; P=c+d*t[...,None]
def box(o,w,lo,hi):
  with np.errstate(divide="ignore",invalid="ignore"): u=(lo-o)/w; v=(hi-o)/w
  n=np.minimum(u,v).max(-1); e=np.maximum(u,v).min(-1); return (n<e)&(e>1e-4)&(n<.9999)
def ball(o,w):
  q=o-np.array([0,.8,.2]); A=(w*w).sum(-1); B=(q*w).sum(-1); C=(q*q).sum(-1)-.04; D=B*B-A*C; return (D>0)&((-B-np.sqrt(np.maximum(D,0)))/A>0)
B=[((-1.1,.3,0),(.5,.6,.5)),((1,.75,-.2),(.08,1.5,.08)),((0,.35,1.1),(1.6,.04,.04))]
def hit(o,w):
  h=ball(o,w)
  for p,s in B: h|=box(o,w,np.array(p)-np.array(s)/2,np.array(p)+np.array(s)/2)
  return h
seen=(t>0)&(np.abs(P[...,0])<5)&(P[...,2]>-1.7)&~hit(np.broadcast_to(c,P.shape),P-c)
n=32; E=np.zeros(P.shape[:2]); U=E.copy(); o=P+np.array([0,1e-4,0])
for i in range(n):
  for j in range(n):
    L=np.array([((i+.5)/n-.5)*1.2,2.4,((j+.5)/n-.5)*.8]); w=L-o; r2=(w*w).sum(-1); g=w[...,1]**2/r2**2; U+=g; E+=g*~hit(o,w)
lum=np.array([.2126,.7152,.0722]); lp=lambda x:sum(np.roll(x,(k,m),(0,1)) for k in range(-2,3) for m in range(-2,3))/25
V=E/U; pen=seen&(V>.02)&(V<.98); full=seen&(V==1)&(U>U.max()*.3)
rd=lambda n:(lambda I:lp(np.where(I<.04,np.sqrt(np.maximum(I,0)/6.25),I+.04))[ys,xs])(np.load(f"scratch/rs/{n}_Floor.npy")@lum); O=rd("open")
for name in sys.argv[1:]:
  v=rd(name)/O; print(f"{name:7s} penumbra visibility error abs {np.abs(v-V)[pen].mean():.3f} signed {(v-V)[pen].mean():+.3f} | lit area {np.abs(v-1)[full].mean():.3f}")
