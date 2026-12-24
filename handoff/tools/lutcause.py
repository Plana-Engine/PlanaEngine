import numpy as np
def ham(n):
    i=np.arange(n); r=np.zeros(n); f=.5; k=i.copy()
    while k.any(): r+=f*(k&1); k>>=1; f/=2
    return (i+.5)/n,r
def integ(c,r,g,n=65536):
    u,v=ham(n); a=r*r; ph=2*np.pi*u; ct=np.sqrt((1-v)/(1+(a*a-1)*v)); st=np.sqrt(1-ct*ct)
    H=np.stack([st*np.cos(ph),st*np.sin(ph),ct],-1); V=np.array([np.sqrt(1-c*c),0,c]); vh=H@V; L=2*vh[:,None]*H-V; nl=np.clip(L[:,2],0,1); vh=np.clip(vh,0,1); ok=nl>0
    lam=lambda x:(-1+np.sqrt(1+a*a*(1-x*x)/np.maximum(x*x,1e-12)))/2
    if g=="engine": k=r*r/2; G=c/(c*(1-k)+k)*nl/(nl*(1-k)+k)
    elif g=="uncorr": G=1/(1+lam(c))/(1+lam(np.maximum(nl,1e-6)))
    else: G=1/(1+lam(c)+lam(np.maximum(nl,1e-6)))
    w=np.where(ok,G*vh/np.maximum(ct*c,1e-9),0); f=(1-vh)**5; return np.array([((1-f)*w).mean(),(f*w).mean()])
print("rough cos | engine G | uncorrelated Smith | correlated Smith (what direct light uses) | engine/corr dielectric F0=.04, metal F0=.8")
for r in(.1,.2,.35,.5,.7,1.):
  for c in(.1,.3,.6,1.):
    e,u,x=[integ(c,r,g) for g in("engine","uncorr","corr")]
    f=lambda t,F:F*t[0]+t[1]*1+0*F
    # split-sum: F0*scale+bias
    d=lambda F:(F*(e[0]+0)+e[1])/(F*x[0]+x[1])
    print(r,c,e.round(3),u.round(3),x.round(3),"%.2f %.2f"%(d(.04),d(.8)))
e=integ(.1,.5,"engine"); print("samples 65536 vs 1024 vs 256:",e.round(4),integ(.1,.5,"engine",1024).round(4),integ(.1,.5,"engine",256).round(4))
