# keeps only the loss from resampling history: the scene moves a fractional amount per frame, each new frame is exact
import numpy as np
from PIL import Image
r=np.asarray(Image.open("scratch/lookdev/gapref/day_r120.png").convert("L")).astype(np.float32)[300:812,200:712]
fy=np.fft.fftfreq(512)[:,None]; fx=np.fft.fftfreq(512)[None]
F=np.fft.fft2(r)
truth=lambda t,v:np.fft.ifft2(F*np.exp(-2j*np.pi*(fx*v[0]*t+fy*v[1]*t))).real
def bic(f,a): 
  c=lambda x:(a+2)*x**3-(a+3)*x**2+1; o=lambda x:a*(x**3-5*x**2+8*x-4)
  return {-1:o(1+f),0:c(f),1:c(1-f),2:o(2-f)}
def lan(f,n):
  L=lambda x:np.sinc(x)*np.sinc(x/n); w={i:L(i-f) for i in range(-n+1,n+1)}; s=sum(w.values()); return {k:v/s for k,v in w.items()}
def shift(h,v,K):
  for ax,d in((1,v[0]),(0,v[1])):
    i=int(np.floor(-d)); f=-d-i; h=sum(w*np.roll(h,-(i+k),ax) for k,w in K(f).items())
  return h
hp=lambda x:4*x-np.roll(x,1,0)-np.roll(x,-1,0)-np.roll(x,1,1)-np.roll(x,-1,1)
for name,K in(("catmull-rom",lambda f:bic(f,-.5)),("bicubic -0.75",lambda f:bic(f,-.75)),("lanczos2",lambda f:lan(f,2)),("lanczos3",lambda f:lan(f,3)),("lanczos4",lambda f:lan(f,4))):
  o=[]
  for A in(.3,.1,1/16):
    G=[]
    for v in((2.3,.7),(.5,.5),(.25,.1)):
      h=truth(0,v)
      for t in range(1,60): h=(1-A)*shift(h,v,K)+A*truth(t,v)
      a,b=hp(h).ravel(),hp(truth(59,v)).ravel(); G.append(float(a@b/(b@b)))
    o.append("%.2f/%.2f/%.2f"%tuple(G))
  print(f"{name:14s} new-frame share .30: {o[0]}  .10: {o[1]}  .06: {o[2]}")
