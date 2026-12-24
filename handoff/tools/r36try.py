# r36try.py ign|pcg seed: ScreenReflections.slang with one of the two random patterns
import sys
s=open("scratch/srefl_l.slang",encoding="utf8",newline="").read().replace("\r\n","\n"); v,seed=sys.argv[1:3]
if v=="pcg":
  i=s.index("    const float2 Offset = float2(InterleavedGradientNoise(float2(Pixel)),"); j=s.index("    return frac(Offset + float(Push.NoiseFrame)")
  s=s[:i]+"    const float2 Offset = RandomPerPixel(Pixel, 0u).xy;\n"+s[j:]
  a='#include "ScreenSpace.slang"\n'; assert s.count(a)==1; s=s.replace(a,'#include "Dither.slang"\n'+a)
if seed=="1": s=s.replace("float(Push.NoiseFrame) * float2(0.7548776662","float(Push.NoiseFrame + 1009u) * float2(0.7548776662")
open("engine/render/shaders/ScreenReflections.slang","w",encoding="utf8",newline="\n").write(s)
