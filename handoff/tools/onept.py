import sys; sys.path.insert(0,"scripts/content"); import numpy as np, fit_area_light_table as F
b=open("engine/render/shaders/AreaLightGgx.dds","rb").read(); T=np.frombuffer(b[148:],"<f2").reshape(64,128,4).astype(float)
src=open("scratch/ltccheck.py").read(); exec(src[src.index("def poly"):src.index("rng=")])
def look(cv,r,o):
    y=np.sqrt(1-cv)*63; x=r*63; y0,x0=min(int(y),62),min(int(x),62); fy,fx=y-y0,x-x0; t=T[:,o:o+64]
    return (t[y0,x0]*(1-fx)+t[y0,x0+1]*fx)*(1-fy)+(t[y0+1,x0]*(1-fx)+t[y0+1,x0+1]*fx)*fy
for camy in(.35,1.1):
  for r in(.2,.35,.5,.7,1.):
    o=[]
    for z in(-1.2,-.5,.3,1.2,2.2):
      P=np.array([.2,0,z]); V=F.unit(np.array([0,camy,3.2])-P); ax=F.unit(V*[1,0,1]); fr=np.stack([ax,np.cross([0,1,0],ax),[0,1,0]]); v=fr@V
      C=np.array([[sx*.6,.75+sy*.4,-1.6] for sx,sy in((-1,-1),(1,-1),(1,1),(-1,1))])-P
      g=(np.arange(200)+.5)/100-1; X,Y=np.meshgrid(g,g); pts=np.stack([X*.6,.75+Y*.4,0*X-1.6],-1)-P; d2=(pts**2).sum(-1); L=(pts/np.sqrt(d2)[...,None])@fr.T
      val,_=F.ggx_lobe(v[None,None],L,r); ref=(val*np.abs(pts[...,2])/d2**1.5).mean()*4*.24
      m=look(v[2],r,0); E=look(v[2],r,64)[:2].sum(); Mi=np.array([[m[0],0,m[1]],[0,1,0],[m[2],0,m[3]]]); est=poly((Mi@(fr@C.T)).T)*E; o.append("c%.2f %.4f/%.4f=%.2f"%(v[2],est,ref,est/ref))
    print(camy,r,o)
