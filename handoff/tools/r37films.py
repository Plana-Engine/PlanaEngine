# r37films.py <scene> <variant..>: films of screen occlusion variants, compared with 24 slices of 24 steps
import sys,subprocess,shutil,re
import numpy as np
from PIL import Image
S="engine/render/shaders/ScreenOcclusion.slang"; O=open("scratch/so_new.slang",encoding="utf8").read()
def r(t,a,b):
  assert a in t,a; return t.replace(a,b)
sh=lambda t,v:r(t,"AveragedFrames = 16.0;",f"AveragedFrames = {v}.0;")
B=r(O,"AveragedFrames = 16.0;","AveragedFrames = 1.0;")
X="""    float Index = float(Bayer4x4[(Pixel.y & 3u) * 4u + (Pixel.x & 3u)]) + float(Push.NoiseFrame % 64u) * 16.0;
    return frac(float2(0.5, 0.5) + Index * float2(0.7548776662, 0.5698402910));"""
G=lambda s:r(B,X,s)
V={"old":B,
"ign":G("    const float2 P = float2(Pixel);\n    return frac(float2(InterleavedGradientNoise(P), InterleavedGradientNoise(P + float2(47.0, 17.0))) + float(Push.NoiseFrame) * float2(0.7548776662, 0.5698402910));"),
"tile":G("    const float2 T = float2(Pixel >> 2u);\n    float Index = float(Bayer4x4[(Pixel.y & 3u) * 4u + (Pixel.x & 3u)]);\n    return frac(float2(InterleavedGradientNoise(T), InterleavedGradientNoise(T + float2(47.0, 17.0))) + Index * float2(0.7548776662, 0.5698402910) + float(Push.NoiseFrame) * float2(0.7548776662, 0.5698402910));"),
"hash":G("    uint3 v = uint3(Pixel, 7u) * 1664525u + 1013904223u; v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y; v ^= v >> 16u; v.x += v.y * v.z; v.y += v.z * v.x;\n    return frac(float2(v.xy >> 8u) / 16777216.0 + float(Push.NoiseFrame) * float2(0.7548776662, 0.5698402910));"),
"ref":r(r(B,"uint SliceCount = Push.AoSliceCount;","uint SliceCount = 24u;"),"uint StepCount = max(Push.AoStepsPerSlice, 1u);","uint StepCount = 24u;")}
s=sys.argv[1]; K=sys.argv[2:]
try:
  for k in K:
    open(S,"w",encoding="utf8",newline="\n").write(V[k]); subprocess.run(["bash","scratch/mvcap.sh","r37_"+k,"plana",s],check=True)
finally: shutil.copy("scratch/so_new.slang",S)
