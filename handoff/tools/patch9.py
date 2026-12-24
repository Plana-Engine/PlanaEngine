exec(open("scratch/patch2.py",encoding="utf8").read().split('S="engine')[0])
S="engine/render/shaders/"; p=S+"LocalLighting.slang"
s=open(p,encoding="utf8").read(); i=s.index("bool EvaluateLocalLight("); j=s.index("float EvaluateLocalShadow(",i)
s=s[:i]+'''// The light a point or a spot sends to a point in the air.
bool EvaluatePointOrSpotLight(GpuLocalLight Light, float3 P, out float3 OutL, out float3 OutRadiance) {
    OutL = float3(0.0, 1.0, 0.0);
    OutRadiance = float3(0.0, 0.0, 0.0);
    float Attenuation = EvaluateRangeWindow(Light, P);
    if (Attenuation <= 0.0) {
        return false;
    }
    float3 ToLight = Light.PositionAndRange.xyz - P;
    float DistanceSquared = dot(ToLight, ToLight);
    OutL = ToLight * rsqrt(max(DistanceSquared, 1e-8));
    Attenuation /= max(DistanceSquared, 0.01);
    if (IsSpotLocalLight(Light)) {
        float CosAngle = dot(-OutL, Light.DirectionAndCosOuter.xyz);
        float Cone = saturate((CosAngle - Light.DirectionAndCosOuter.w) * Light.SpotParams.y);
        Attenuation *= Cone * Cone;
    }
    OutRadiance = Light.RadianceAndType.rgb * Attenuation;
    if (IsSpotLocalLight(Light) && Attenuation > 0.0) {
        OutRadiance *= EvaluateSpotCookie(Light, P) * EvaluateSpotIesProfile(Light, P);
    }
    return Attenuation > 0.0;
}

// The light any light sends to a point in the air, with a rectangle taken as one direction.
bool EvaluateLocalLight(GpuLocalLight Light, float3 P, out float3 OutL, out float3 OutRadiance) {
    if (!IsRectLocalLight(Light)) {
        return EvaluatePointOrSpotLight(Light, P, OutL, OutRadiance);
    }
    float3 Irradiance = RectVectorIrradiance(Light, P);
    float Size = length(Irradiance);
    OutL = Irradiance / max(Size, 1e-8);
    OutRadiance = Light.RadianceAndType.rgb * (Size * EvaluateRangeWindow(Light, P));
    return Size > 0.0;
}

'''+s[j:]
s=s.replace("        if (!EvaluateLocalLight(Light, P, L, Radiance) || dot(Surface.N, L)","        if (!EvaluatePointOrSpotLight(Light, P, L, Radiance) || dot(Surface.N, L)")
s=s.replace("Rectangles have a loop of their own: inside the loop over the other lights, their code slows those lights down.","Rectangles have a loop of their own, because their code would slow down the loop over the other lights.")
open(p,"w",encoding="utf8",newline="\n").write(s)
ed(S+"PbrLit.slang",("    if (!EvaluateLocalLight(Light, P, LocalL, LocalRadiance)) {","    if (!EvaluatePointOrSpotLight(Light, P, LocalL, LocalRadiance)) {"))
