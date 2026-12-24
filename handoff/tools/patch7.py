import re,subprocess
exec(open("scratch/patch2.py",encoding="utf8").read().split('S="engine')[0])
S="engine/render/shaders/"
s=open(S+"LocalLighting.slang",encoding="utf8").read()
i=s.index("// How much of a light reaches a point"); j=s.index("// How much of the highlight of a light's source"); s=s[:i]+s[j:]
old=subprocess.run(["git","show","HEAD:"+S+"LocalLighting.slang"],capture_output=True,text=True,encoding="utf8").stdout
def fn(t):
    a=t.index("bool EvaluateLocalLight(GpuLocalLight"); return a,t.index("\nfloat EvaluateLocalShadow(",a)
a,b=fn(s); c,d=fn(old); s=s[:a]+old[c:d]+s[b:]
open(S+"LocalLighting.slang","w",encoding="utf8",newline="\n").write(s)
s=open(S+"ScreenReflectionRays.slang",encoding="utf8").read()
i=s.index("// What a ray keeps of the glow"); j=s.index("ReflectionOutput TraceSceneReflection("); s=s[:i]+s[j:]
i=s.index("    const float SourceShare = "); j=s.index("    Out.Color.rgb = ShadeHit")
s=s[:i]+'''    float SourceShare = 1.0;
    if (SourceOfLight < Globals.LocalLightCount) {
        const float3 N = CameraRelativeFromViewPosition(Globals, Reflection.Normal);
        const float3 Mirror = CameraRelativeFromViewPosition(Globals, Reflection.MirrorDirection);
        SourceShare = TracedHighlightShare(LoadLocalLight(Globals, SourceOfLight), Ray.Origin, N, Mirror,
                                           Reflection.Roughness);
    }
'''+s[j:]
open(S+"ScreenReflectionRays.slang","w",encoding="utf8",newline="\n").write(s)
