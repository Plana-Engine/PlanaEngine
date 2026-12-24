exec(open("scratch/patch2.py",encoding="utf8").read().split('S="engine')[0])
S="engine/render/shaders/"
p=S+"AreaLights.slang"; s=open(p,encoding="utf8").read()
def cut(a,b,t):
    global s; i=s.index(a); j=s.index(b,i); s=s[:i]+t+s[j:]
cut("float3 RectCorner(","// The angle between two directions",'''struct RectCorners {
    float3 Points[4];
};

RectCorners CornersFrom(GpuLocalLight Light, float3 P) {
    float3 Center = Light.PositionAndRange.xyz - P;
    float3 Right = Light.CookieRightAndTexture.xyz * Light.RectSizeAndSource.x;
    float3 Up = cross(Light.CookieRightAndTexture.xyz, Light.DirectionAndCosOuter.xyz) * Light.RectSizeAndSource.y;
    RectCorners Corners;
    Corners.Points = { Center - Right - Up, Center + Right - Up, Center + Right + Up, Center - Right + Up };
    return Corners;
}

''')
cut("// The angle between two directions","// The share of a cosine lobe",'''// The angle between two directions times the axis it turns around. The angle over its sine is a rational fit by Stephen
// Hill ("Real-Time Area Lighting: a Journey from Research to Production", SIGGRAPH 2016 course).
float3 EdgeArc(float3 From, float3 To) {
    float Cosine = dot(From, To);
    float X = abs(Cosine);
    float Fit = (0.8543985 + (0.4965155 + 0.0145206 * X) * X) / (3.4175940 + (4.1616724 + X) * X);
    float AngleOverSine = Cosine > 0.0 ? Fit : 0.5 * rsqrt(max(1.0 - Cosine * Cosine, 1e-7)) - Fit;
    return cross(From, To) * (AngleOverSine * 2.0 * Pi);
}

''')
s=s.replace("float CoveredCosine(float3 Corners[4]) {","float CoveredCosine(RectCorners Corners, float3x3 WorldToCosine) {")
s=s.replace("        float3 From = Corners[Index];\n        float3 To = Corners[(Index + 1u) & 3u];","        float3 From = mul(WorldToCosine, Corners.Points[Index]);\n        float3 To = mul(WorldToCosine, Corners.Points[(Index + 1u) & 3u]);")
cut("    float3 A = normalize(RectCorner","    float3 Sum = (Edge",'''    const RectCorners Corners = CornersFrom(Light, P);
    float3 A = normalize(Corners.Points[0]);
    float3 B = normalize(Corners.Points[1]);
    float3 C = normalize(Corners.Points[2]);
    float3 D = normalize(Corners.Points[3]);
''')
i=s.index("float CoveredLobe("); s=s[:i]+'''float3 CoveredSpecular(uint TableBindless, RectCorners Corners, float3x3 Frame, float NdotV, float Roughness, float3 F0,
                       float F90) {
    SpecularLobes Lobes = LoadSpecularLobes(TableBindless, NdotV, Roughness);
    return F0 * (Lobes.Energy.x * CoveredCosine(Corners, mul(Lobes.F0ToCosine, Frame))) +
           F90 * (Lobes.Energy.y * CoveredCosine(Corners, mul(Lobes.F90ToCosine, Frame)));
}

float3 EvaluateRectLightPbr(uint TableBindless, GpuLocalLight Light, float3 P, PbrSurface Surface) {
    const RectCorners Corners = CornersFrom(Light, P);
    float3 L = normalize(Light.PositionAndRange.xyz - P);
    float3x3 Frame = MakeViewFrame(Surface.N, Surface.V);
    float3 F = FresnelSchlick(saturate(dot(Surface.V, normalize(Surface.V + L))), Surface.F0, Surface.F90);
    float3 Base = (1.0 - F) * Surface.DiffuseAlbedo * CoveredCosine(Corners, Frame) +
                  CoveredSpecular(TableBindless, Corners, Frame, Surface.NdotV, Surface.Roughness, Surface.F0,
                                  Surface.F90) *
                      (Surface.EnergyCompensation * Surface.HighlightShare);
    if (Surface.ClearcoatFactor > 0.0) {
        float3 Coat = CoveredSpecular(TableBindless, Corners, MakeViewFrame(Surface.ClearcoatN, Surface.V),
                                      Surface.ClearcoatNdotV, Surface.ClearcoatRoughness, float3(0.04, 0.04, 0.04),
                                      1.0);
        Base = Base * (1.0 - ClearcoatFresnel(Surface.ClearcoatNdotV, Surface.ClearcoatFactor)) +
               Coat * (Surface.ClearcoatFactor * Surface.ClearcoatHighlightShare);
    }
    return Base;
}
'''
open(p,"w",encoding="utf8",newline="\n").write(s)
p=S+"LocalLighting.slang"; s=open(p,encoding="utf8").read()
i=s.index("float3 EvaluateLocalLightsPbr("); j=s.index("float3 CombineToonLocalLight(")
s=s[:i]+'''// Leaves out of the highlight what reflections already show of the light's source mesh.
PbrSurface LeaveOutTracedHighlight(GpuLocalLight Light, float3 P, PbrSurface Surface, float ReflectedShare) {
    if (!HasSourceMesh(Light)) {
        return Surface;
    }
    if (Surface.ClearcoatFactor > 0.0) {
        float3 Mirror = reflect(-Surface.V, Surface.ClearcoatN);
        Surface.ClearcoatHighlightShare -=
            ReflectedShare * TracedHighlightShare(Light, P, Surface.ClearcoatN, Mirror, Surface.ClearcoatRoughness);
    } else {
        float3 Mirror = reflect(-Surface.V, Surface.N);
        Surface.HighlightShare -= ReflectedShare * TracedHighlightShare(Light, P, Surface.N, Mirror, Surface.Roughness);
    }
    return Surface;
}

// Rectangles have a loop of their own: inside the loop over the other lights, their code slows those lights down.
float3 EvaluateLocalLightsPbr(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 P, float3 GeomN,
                              PbrSurface Surface, float ReflectedShare) {
    float3 Sum = float3(0.0, 0.0, 0.0);
    uint2 OffsetCount = LoadLocalLightCluster(Globals, FragmentCoordinate, P);
    uint RectCount = 0u;
    for (uint Item = 0u; Item < OffsetCount.y; ++Item) {
        GpuLocalLight Light = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, OffsetCount.x + Item));
        if (IsRectLocalLight(Light)) {
            ++RectCount;
            continue;
        }
        float3 L;
        float3 Radiance;
        if (!EvaluateLocalLight(Light, P, L, Radiance) || dot(Surface.N, L) <= 0.0) {
            continue;
        }
        Radiance *= EvaluateLocalShadow(Globals, Light, P, GeomN);
        Sum += EvaluatePbrDirectLight(LeaveOutTracedHighlight(Light, P, Surface, ReflectedShare), L, Radiance);
    }
    for (uint Item = 0u; RectCount > 0u && Item < OffsetCount.y; ++Item) {
        GpuLocalLight Light = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, OffsetCount.x + Item));
        if (!IsRectLocalLight(Light)) {
            continue;
        }
        --RectCount;
        float Reach = EvaluateRangeWindow(Light, P);
        if (Reach <= 0.0 || !IsRectLit(Light, P)) {
            continue;
        }
        Reach *= EvaluateLocalShadow(Globals, Light, P, GeomN);
        if (Reach <= 0.0) {
            continue;
        }
        Sum += Light.RadianceAndType.rgb *
               (Reach * EvaluateRectLightPbr(Globals.AreaLightTableBindless, Light, P,
                                             LeaveOutTracedHighlight(Light, P, Surface, ReflectedShare)));
    }
    return Sum;
}

'''+s[j:]
s=s.replace("bool EvaluateLocalLight(GpuLocalLight Light, float3 P,",'''// Fades a light to nothing at its range.
float EvaluateRangeWindow(GpuLocalLight Light, float3 P) {
    float3 ToLight = Light.PositionAndRange.xyz - P;
    float Ratio = dot(ToLight, ToLight) / (Light.PositionAndRange.w * Light.PositionAndRange.w);
    float Window = saturate(1.0 - Ratio * Ratio);
    return Window * Window;
}

bool EvaluateLocalLight(GpuLocalLight Light, float3 P,''',1)
open(p,"w",encoding="utf8",newline="\n").write(s)
ed(p,('''    float Range = Light.PositionAndRange.w;
    float RangeSquared = Range * Range;
    if (DistanceSquared >= RangeSquared) {
''','''    float Window = EvaluateRangeWindow(Light, P);
    if (Window <= 0.0) {
'''),('''    float Ratio = DistanceSquared / RangeSquared;
    float Window = saturate(1.0 - Ratio * Ratio);
    if (IsRect''','''    if (IsRect'''),("(Size * Window * Window)","(Size * Window)"),("(Window * Window) / max(D","Window / max(D"))
