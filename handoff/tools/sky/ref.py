# offline twin of Atmosphere.slang: zenith and horizon transmittance, single + multiple scattering, sky colours
import numpy as np
Rg,Rt=6360.,6460.; RS=np.array([.005802,.013558,.0331]); MS,ME=.003996,.00444; OZ=np.array([.00065,.001881,.000085])
def med(h,haze=1.):
  h=np.asarray(h)[...,None]; m=haze*np.exp(-h/1.2); r=RS*np.exp(-h/8); return r,MS*m,r+ME*m+OZ*np.maximum(0,1-abs(h-25)/15)
def dist(r,mu,R):
  d=r*r*(mu*mu-1)+R*R; s=np.sqrt(np.maximum(d,0)); a,b=-r*mu-s,-r*mu+s; return np.where(d<0,-1,np.where(a>=0,a,b))
def T(r,mu,n=40):
  r,mu=np.broadcast_arrays(np.asarray(r,float),np.asarray(mu,float)); L=np.maximum(dist(r,mu,Rt),0); od=0
  for i in range(n):
    t=(i+.5)/n*L; od=od+med(np.sqrt(r*r+t*t+2*r*mu*t)-Rg)[2]
  return np.exp(-od*L[...,None]/n)
ALB=np.array([.14,.13,.12])
def light(rr,ms):
  return T(rr,ms,24)*np.where((ms<0)&(dist(rr,ms,Rg)>=0),0,1)[...,None]
def multi_table(nh=16,nm=33,n=20,N=8):
  # psi of the paper, isotropic second order over N*N directions, then the geometric series; axes: height, sun cosine, direction
  h=((np.arange(nh)/(nh-1))**2)*99.99+.001; muS=np.linspace(-1,1,nm); r=(Rg+h)[:,None,None]; mS=muS[None,:,None]
  ct=(1-2*(np.arange(N)+.5)/N)[:,None]; ph=2*np.pi*(np.arange(N)+.5)/N; mu=np.broadcast_to(ct,(N,N)).ravel(); az=np.cos(np.broadcast_to(ph,(N,N)).ravel())
  mu=mu[None,None,:]; cs=np.broadcast_to(mu*mS+np.sqrt(1-mu*mu)*az*np.sqrt(1-mS*mS),(nh,nm,N*N)); g=np.where(mu<0,dist(r,mu,Rg),-1); hit=g>=0; L=np.where(hit,g,dist(r,mu,Rt)); L=np.broadcast_to(L,cs.shape)
  thr=np.ones(cs.shape+(3,)); L2=np.zeros_like(thr); F=np.zeros_like(thr); dt=(L/n)[...,None]
  for k in range(n):
    t=(k+.5)/n*L; rr=np.sqrt(r*r+t*t+2*r*mu*t); ms=np.clip((r*mS+t*cs)/rr,-1,1); R,M,E=med(rr-Rg); sc=R+M; a=np.exp(-E*dt)
    L2+=thr*sc*light(rr,ms)/(4*np.pi)*(1-a)/E; F+=thr*sc*(1-a)/E; thr=thr*a
  ms=np.clip((r*mS+L*cs)/Rg,-1,1); L2+=thr*light(np.full(ms.shape,Rg+1e-4),ms)*(np.maximum(ms,0)*hit)[...,None]*ALB/np.pi
  return L2.mean(2)/(1-F.mean(2))
MT=multi_table()
def psi(h,ms):
  x=np.sqrt(np.clip((h-.001)/99.99,0,1))*(MT.shape[0]-1); y=(ms+1)/2*(MT.shape[1]-1); i=np.minimum(x.astype(int),MT.shape[0]-2); j=np.minimum(y.astype(int),MT.shape[1]-2); u,v=(x-i)[...,None],(y-j)[...,None]
  return (MT[i,j]*(1-u)+MT[i+1,j]*u)*(1-v)+(MT[i,j+1]*(1-u)+MT[i+1,j+1]*u)*v
def sky(r,el,az,sun,n=200):
  mu,mS=np.sin(np.radians(el)),np.sin(np.radians(sun)); cs=mu*mS+np.sqrt(1-mu*mu)*np.sqrt(1-mS*mS)*np.cos(np.radians(az)); L=float(dist(r,mu,Rt)); g=.8
  pr=3/(16*np.pi)*(1+cs*cs); pm=3/(8*np.pi)*(1-g*g)/(2+g*g)*(1+cs*cs)/(1+g*g-2*g*cs)**1.5
  e=(np.arange(n+1)/n)**2*L; t=(e[1:]+e[:-1])/2; dt=np.diff(e)[:,None]; rr=np.sqrt(r*r+t*t+2*r*mu*t); ms=np.clip((r*mS+t*cs)/rr,-1,1); R,M,E=med(rr-Rg)
  S=(R*pr+M*pm)*light(rr,ms)+(R+M)*psi(rr-Rg,ms); od=np.cumsum(E*dt,0); thr=np.exp(-(od-E*dt)); return (thr*S*(1-np.exp(-E*dt))/E).sum(0)
if __name__=='__main__':
  for sun in(60,10,1,-4,-10,-18):
    for el,az in((90,0),(20,90),(3,20),(3,180)): print('sun %3d look el %2d az %3d nits'%(sun,el,az),(sky(Rg+.002,el,az,sun)*120000).round(3))
