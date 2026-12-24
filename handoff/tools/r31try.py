# r31try.py variant seed: writes ScreenReflections.slang from the original with one change
import sys
s=open("scratch/srefl_orig.slang",encoding="utf8",newline="").read(); v,seed=sys.argv[1:3]
def r(a,b):
  global s; assert s.count(a)==1,a; s=s.replace(a,b)
if v.startswith("tail"): r("float R = sqrt(Xi.x);",f"float R = sqrt(Xi.x * {v[4:]});")
if seed=="1": r("float(Push.NoiseFrame) * float2(0.7548776662","float(Push.NoiseFrame + 1009u) * float2(0.7548776662")
open("engine/render/shaders/ScreenReflections.slang","w",encoding="utf8",newline="").write(s)
