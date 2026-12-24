C="return clamp(Sum / (WeightSum.x * WeightSum.y), Darkest, Brightest);"
V["noring"]=[(C,"return max(Sum / (WeightSum.x * WeightSum.y), 0.0);")]
V["nearest"]=[(C,"return BindlessTextures[NonUniformResourceIndex(Push.PreviousHistoryBindless)].Load(int3(clamp(int2(floor(Uv / Push.InverseResolution)), int2(0,0), LastTexel), 0)).rgb;")]
V["noring_noclamp"]=V["noring"]+V["noclamp"]
SC=lambda k:[("Push.HistoryClampScale;\n    float3 BoxMax","%s;\n    float3 BoxMax"%k),("Mean + StdDev * Push.HistoryClampScale","Mean + StdDev * %s"%k)]
V["noring_s2"]=V["noring"]+SC(2.0)
V["half"]=[(C,"{ const float3 Raw = max(Sum / (WeightSum.x * WeightSum.y), 0.0); const float3 Room = 0.5 * (Brightest - Darkest); return clamp(Raw, Darkest - Room, Brightest + Room); }")]
V["half_s2"]=V["half"]+SC(2.0)
A2="""                X >= LanczosRadius - 1 && X <= LanczosRadius && Y >= LanczosRadius - 1 && Y <= LanczosRadius;"""
V["wide"]=[(A2,"                X >= 1 && X <= 4 && Y >= 1 && Y <= 4;")]
V["wide_s15"]=V["wide"]+SC(1.5)
V["cross"]=[(A2,"                X >= 1 && X <= 4 && Y >= 1 && Y <= 4 && ((X >= 2 && X <= 3) || (Y >= 2 && Y <= 3));")]
V["sharp"]=[]; V["specaa"]=[]; V["specaa2"]=[]; V["graze"]=[]; V["exact"]=[]; V["strength"]=[]
_A="clamp(Push.BlendFactor + saturate(MotionLength * 0.05) * Push.MotionCurrentWeight, 0.05, 0.5)"
for _w in("03","04","05","06"): V["w"+_w]=[(_A,"clamp(0.%s + saturate(MotionLength * 0.05) * Push.MotionCurrentWeight, 0.02, 0.5)"%_w)]

_T="float3 Resolved = lerp(ClampedHistory, CurrentRgb, Blend);"
_F="""[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {"""
_D="""float LoadDepth(int2 Texel) {
    const int2 LastTexel = int2(round(1.0 / Push.InverseResolution)) - 1;
    return BindlessTextures[NonUniformResourceIndex(Push.DepthBindless)].Load(int3(clamp(Texel, int2(0, 0), LastTexel), 0)).r;
}
bool HasThin(int2 Pixel) {
    static const int2 Across[4] = {int2(1, 0), int2(0, 1), int2(1, 1), int2(1, -1)};
    float Nearest = 1.0; 
    for (int Dy = -1; Dy <= 1; ++Dy) for (int Dx = -1; Dx <= 1; ++Dx) Nearest = min(Nearest, LoadDepth(Pixel + int2(Dx, Dy)));
    for (int A = 0; A < 4; ++A) {
        const float Side = min(LoadDepth(Pixel + 3 * Across[A]), LoadDepth(Pixel - 3 * Across[A]));
        if ((1.0 - Side) < (1.0 - Nearest) * 0.9) return true;
    }
    return false;
}
"""
for _w in("03","05"): V["thin"+_w]=[(_F,_D+_F),(_A,"(HasThin(int2(Input.Position.xy)) ? 0.%s : %s)"%(_w,_A))]
V["thinview"]=[(_F,_D+_F),(_T,_T+" Resolved = HasThin(int2(Input.Position.xy)) ? float3(3e4,0,0) : CurrentRgb;")]

V["real"]=[]; V["realview"]=[(_T,_T+" Resolved = IsThinSurface(NearestSurface) ? float3(3e4,0,0) : CurrentRgb;")]
