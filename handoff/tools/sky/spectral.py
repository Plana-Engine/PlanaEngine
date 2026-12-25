# spectral.py: the same sky computed at 20 wavelengths and turned into sRGB, against the engine's three wavelengths and candidates
import numpy as np
src=open('ref.py').read().replace("thr=np.ones(cs.shape+(3,))","thr=np.ones(cs.shape+(len(RS),))").split("if __name__")[0]
OZ10=np.array([1.18e-27,2.182e-28,2.818e-28,6.636e-28,1.527e-27,2.763e-27,5.52e-27,8.451e-27,1.582e-26,2.316e-26,3.669e-26,4.924e-26,7.752e-26,9.016e-26,1.48e-25,1.602e-25,2.139e-25,2.755e-25,3.091e-25,3.5e-25,4.266e-25,4.672e-25,4.398e-25,4.701e-25,5.019e-25,4.305e-25,3.74e-25,3.215e-25,2.662e-25,2.238e-25,1.852e-25,1.473e-25,1.209e-25,9.423e-26,7.455e-26,6.566e-26])
ray=lambda l:.013558*(550./l)**4
oz=lambda l:.001881*np.interp(l,360+10*np.arange(36),OZ10)/3.5e-25
def g(l,a,m,s1,s2): s=np.where(l<m,s1,s2); return a*np.exp(-.5*((l-m)*s)**2)
def cmf(l): return np.stack([g(l,.362,442,.0624,.0374)+g(l,1.056,599.8,.0264,.0323)+g(l,-.065,501.1,.049,.0382),g(l,.821,568.8,.0213,.0247)+g(l,.286,530.9,.0613,.0322),g(l,1.217,437,.0845,.0278)+g(l,.681,459,.0385,.0725)])
M=np.array([[3.2406,-1.5372,-.4986],[-.9689,1.8758,.0415],[.0557,-.2040,1.0570]])
def world(rs,ozv):
  n={}; s=src.replace("RS=np.array([.007246,.013763,.032528])","RS=np.array(%r)"%list(map(float,rs))).replace("OZ=np.array([.002452,.001787,0.])","OZ=np.array(%r)"%list(map(float,ozv))).replace("ALB=np.array([.14,.13,.12])","ALB=np.array([.13]*%d)"%len(rs)); exec(s,n); return n
V=[(s,e,a) for s in(60,10,1,-4,-7) for e,a in((90,0),(20,90),(3,20),(3,180))]
def views(n,f=lambda x:x): return np.array([f(n['sky'](6360.002,e,a,s,120)) for s,e,a in V])
def trans(n,f=lambda x:x): return np.array([f(n['T'](6360.002,np.sin(np.radians(e)),60)) for e in(60,10,2)])
L=np.arange(390,711,17.); S=1/L**5/(np.exp(1.4388e7/L/5778)-1); W=M@(cmf(L)*S); W/=W.sum(1,keepdims=True); rgb=lambda x:W@x
N=world(ray(L),oz(L)); R=views(N,rgb)*120000; RT=trans(N,rgb)
def show(name,rs,ozv):
  n=world(rs,ozv); A=views(n)*120000; print(name,np.round(rs,6),np.round(ozv,6)); print('  sunlight',trans(n).round(3).tolist())
  for v,a in zip(V,A):
    if v[1] in(90,3) : print('  ',v,a.round(2))
  E=np.abs(np.log(np.maximum(A,1e-3)/np.maximum(R,1e-3))); print('  mean log error',E.mean().round(3),'worst',E.max().round(3))
print('SPECTRAL sunlight',RT.round(3).tolist())
for v,a in zip(V,R): print('  ',v,a.round(2))
show('now',[.005802,.013558,.0331],[.00065,.001881,.000085])
# each channel's average over the wavelengths it sees
show('channel averages',W@ray(L),W@oz(L))
