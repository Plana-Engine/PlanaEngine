import numpy as np
def run(cv,r,n=300):
    g=(np.arange(n)+.5)/n; u,v=[q.ravel() for q in np.meshgrid(g,g)]; a=r*r; ch=np.sqrt((1-v)/(1+(a*a-1)*v)); sh=np.sqrt(1-ch*ch)
    H=np.stack([sh*np.cos(2*np.pi*u),sh*np.sin(2*np.pi*u),ch],-1); V=np.array([np.sqrt(1-cv*cv),0,cv]); vh=H@V; L=2*vh[:,None]*H-V; nl=L[:,2]; ok=(nl>0)&(vh>0); nl=np.where(ok,nl,1); vh=np.where(ok,vh,1e-9); fc=(1-vh)**5
    k=a/2; gs=lambda x:x/(x*(1-k)+k); g1=gs(cv)*gs(nl)*vh/(ch*cv)*ok
    A2=a*a; vis=.5/(nl*np.sqrt(cv*cv*(1-A2)+A2)+cv*np.sqrt(nl*nl*(1-A2)+A2)); g2=vis*nl*4*vh/ch*ok
    return [( ((1-fc)*g).mean(),(fc*g).mean()) for g in(g1,g2)]
for r in(.1,.2,.35,.5,.7,1):
    print(r,["cos%.1f lut %.3f/%.3f exact %.3f/%.3f"%(c,*x,*y) for c in(.1,.3,.7,1.) for x,y in[run(c,r)]])
