# ao37.py <scene> <x0,y0,x1,y1> [variant...]: AO variants against 24 slices of 24 steps
import subprocess,sys,shutil
from PIL import Image,ImageFilter; import numpy as np
S="engine/render/shaders/ScreenOcclusion.slang"; O=open("scratch/so_new.slang",encoding="utf8",newline="").read().replace("\r\n","\n")
a='''    float Index = float(Bayer4x4[(Pixel.y & 3u) * 4u + (Pixel.x & 3u)]) + float(Push.NoiseFrame % 64u) * 16.0;
    return frac(float2(0.5, 0.5) + Index * float2(0.7548776662, 0.5698402910));'''
n='''    const uint Index = Bayer4x4[(Pixel.y & 3u) * 4u + (Pixel.x & 3u)] & 7u;
    const float2 Even = float2(float(Index), float(reversebits(Index) >> 29u)) / 8.0;
    return frac(Even + float2(0.0625, 0.0625) + float(Push.NoiseFrame % 64u) * float2(0.7548776662 / 8.0, 0.5698402910));'''
r=lambda t,x,y:(t.count(x)>0 or sys.exit(x)) and t.replace(x,y)
sh=lambda t,v:r(t,"AveragedFrames = 16.0;",f"AveragedFrames = {v};")
one=lambda t:r(r(t,"uint SliceCount = Push.AoSliceCount;","uint SliceCount = 1u;"),"zzz","zzz") if 0 else r(t,"uint SliceCount = Push.AoSliceCount;","uint SliceCount = 1u;")
B=r(O,"AveragedFrames = 16.0;","AveragedFrames = 1.0;")
X="""    float Index = float(Bayer4x4[(Pixel.y & 3u) * 4u + (Pixel.x & 3u)]) + float(Push.NoiseFrame % 64u) * 16.0;
    return frac(float2(0.5, 0.5) + Index * float2(0.7548776662, 0.5698402910));"""
G=lambda s:r(B,X,s)
V={"old":B,
"ign":G("    const float2 P = float2(Pixel);\n    return frac(float2(InterleavedGradientNoise(P), InterleavedGradientNoise(P + float2(47.0, 17.0))) + float(Push.NoiseFrame) * float2(0.7548776662, 0.5698402910));"),
"tile":G("    const float2 T = float2(Pixel >> 2u);\n    float Index = float(Bayer4x4[(Pixel.y & 3u) * 4u + (Pixel.x & 3u)]);\n    return frac(float2(InterleavedGradientNoise(T), InterleavedGradientNoise(T + float2(47.0, 17.0))) + Index * float2(0.7548776662, 0.5698402910) + float(Push.NoiseFrame) * float2(0.7548776662, 0.5698402910));"),
"hash":G("    uint3 v = uint3(Pixel, 7u) * 1664525u + 1013904223u; v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y; v ^= v >> 16u; v.x += v.y * v.z; v.y += v.z * v.x;\n    return frac(float2(v.xy >> 8u) / 16777216.0 + float(Push.NoiseFrame) * float2(0.7548776662, 0.5698402910));"),
"ref":r(r(B,"uint SliceCount = Push.AoSliceCount;","uint SliceCount = 24u;"),"uint StepCount = max(Push.AoStepsPerSlice, 1u);","uint StepCount = 24u;")}
K=sys.argv[3:] or list(V)
try:
  for k in K:
    open(S,"w",encoding="utf8",newline="\n").write(V[k]); subprocess.run([sys.executable,"scratch/toggle.py",sys.argv[1],sys.argv[2],k+'={"anti_aliasing":"Taa","visualization_mode":"ScreenOcclusion"}'],check=True)
finally: shutil.copy("scratch/so_new.slang",S)
box=tuple(map(int,sys.argv[2].split(","))); F=lambda k:np.asarray(Image.open(f"scratch/rounds/tg_{k}.png")).astype(float)
B=lambda d:np.stack([np.asarray(Image.fromarray(d[...,c].astype("float32")).filter(ImageFilter.BoxBlur(16)) if 0 else Image.fromarray(np.clip(d[...,c]*4+128,0,255).astype("uint8")).filter(ImageFilter.GaussianBlur(24))).astype(float) for c in range(3)],2)/4-32
ref=F("ref")
for k in K:
  d=F(k)-ref; hp=d-B(d); c=hp[box[1]:box[3],box[0]:box[2]]; print("%-4s rmse %.3f bias %.3f | blotches: image %.3f crop %.3f"%(k,(d**2).mean()**.5,d.mean(),(hp**2).mean()**.5,(c**2).mean()**.5))
w=F('ref')[470:640,40:260]
for k in K:
  d=(F(k)[470:640,40:260]-w)[...,0]; print('%-4s wall rmse %.3f bias %.3f spread %.3f'%(k,(d**2).mean()**.5,d.mean(),d.std()))
P=[F(k)[box[1]:box[3],box[0]:box[2]] for k in K]; l,h=np.percentile(P[-1],1,axis=(0,1)),np.percentile(P[-1],99,axis=(0,1)); w=640; H=int(w*P[0].shape[0]/P[0].shape[1])
o=Image.new("RGB",(3*w,H*((len(K)+2)//3)))
for i,x in enumerate(P): o.paste(Image.fromarray(np.clip((x[...,:1].repeat(3,2)-l[0])/(h[0]-l[0])*255,0,255).astype("uint8")).resize((w,H),0),(i%3*w,i//3*H))
o.save("scratch/rounds/ao37.png")
