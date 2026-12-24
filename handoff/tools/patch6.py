import re
exec(open("scratch/patch2.py",encoding="utf8").read().split('S="engine')[0])
S="engine/render/shaders/"; R="engine/render/"
s=open(S+"GpuTypes.slang",encoding="utf8").read()
s,n=re.subn(r"    // What the material's nits are multiplied by, and the glowing area[^\n]*\n[^\n]*\n    Vec4 EmissionScaleAndSourceArea = [^\n]*\n","    // What the material's nits are multiplied by.\n    Vec3 EmissionScale = {1.0f, 1.0f, 1.0f};\n    // Index of the light that shines from this mesh.\n    u32 SourceOfLight = 0xFFFFFFFFu;\n",s); assert n==1
open(S+"GpuTypes.slang","w",encoding="utf8",newline="\n").write(s)
ed(S+"PbrLit.slang",("Instance.EmissionScaleAndSourceArea.rgb","Instance.EmissionScale",2))
ed(S+"RayHitShading.slang",("Instance.EmissionScaleAndSourceArea.rgb","Instance.EmissionScale"))
s=open(S+"PbrCommon.slang",encoding="utf8").read()
i=s.index("// How much of a glowing mesh's"); j=s.index("public bool IsRectLocalLight(",i); s=s[:i]+s[j:]
open(S+"PbrCommon.slang","w",encoding="utf8",newline="\n").write(s)
ed(S+"LocalLighting.slang",("bool EvaluateLocalLight(GpuLocalLight Light, float3 P,",'''// How much of a light reaches a point through its range and its cone, before the distance.
float EvaluateLightReach(GpuLocalLight Light, float3 ToLight) {
    float Range = Light.PositionAndRange.w;
    float DistanceSquared = dot(ToLight, ToLight);
    float Ratio = DistanceSquared / (Range * Range);
    float Window = saturate(1.0 - Ratio * Ratio);
    float Reach = Window * Window;
    if (IsSpotLocalLight(Light)) {
        float CosAngle = dot(-ToLight * rsqrt(max(DistanceSquared, 1e-8)), Light.DirectionAndCosOuter.xyz);
        float Cone = saturate((CosAngle - Light.DirectionAndCosOuter.w) * Light.SpotParams.y);
        Reach *= Cone * Cone;
    }
    return Reach;
}

// How much of the highlight of a light's source mesh is left to reflection rays; the light adds the rest. A ray finds a
// large source on a smooth surface and misses a small one on a rough surface, so the two are weighed against each other
// (balance heuristic, Veach 1997): the density of the reflection rays toward the part of the source nearest the mirror
// direction, times the solid angle of the source, whose visible area is a quarter of its surface on average.
float TracedHighlightShare(GpuLocalLight Light, float3 P, float3 N, float3 Mirror, float Roughness) {
    float Area = Light.RectSizeAndSource.w;
    float3 ToLight = Light.PositionAndRange.xyz - P;
    float Radius = IsRectLocalLight(Light) ? length(Light.RectSizeAndSource.xy) : sqrt(Area / (4.0 * Pi));
    float3 CenterToRay = max(dot(ToLight, Mirror), 0.0) * Mirror - ToLight;
    float3 Nearest = ToLight + CenterToRay * saturate(Radius / max(length(CenterToRay), 1e-4));
    float NdotV = max(dot(N, Mirror), 1e-2);
    float3 V = 2.0 * dot(N, Mirror) * N - Mirror;
    float3 H = normalize(normalize(Nearest) + V);
    float Alpha = max(Roughness * Roughness, 1e-3);
    float AlphaSquared = Alpha * Alpha;
    float Masking = 2.0 * NdotV / (NdotV + sqrt(AlphaSquared + (1.0 - AlphaSquared) * NdotV * NdotV));
    float RayDensity = Masking * DistributionGgx(saturate(dot(N, H)), Roughness) / (4.0 * NdotV);
    float Expected = RayDensity * Area * 0.25 / max(dot(ToLight, ToLight), 1e-4);
    return Expected / (1.0 + Expected);
}

bool EvaluateLocalLight(GpuLocalLight Light, float3 P,'''),
('''            float Distance = length(Light.PositionAndRange.xyz - P);
            if (Surface.ClearcoatFactor > 0.0) {
                Surface.ClearcoatHighlightShare -=
                    ReflectedShare * TracedHighlightShare(Light.RectSizeAndSource.w, Distance,
                                                          Surface.ClearcoatRoughness, Surface.ClearcoatNdotV);
            } else {
                Surface.HighlightShare -= ReflectedShare * TracedHighlightShare(Light.RectSizeAndSource.w, Distance,
                                                                                Surface.Roughness, Surface.NdotV);
            }
''','''            if (Surface.ClearcoatFactor > 0.0) {
                float3 Mirror = reflect(-Surface.V, Surface.ClearcoatN);
                Surface.ClearcoatHighlightShare -=
                    ReflectedShare *
                    TracedHighlightShare(Light, P, Surface.ClearcoatN, Mirror, Surface.ClearcoatRoughness);
            } else {
                float3 Mirror = reflect(-Surface.V, Surface.N);
                Surface.HighlightShare -=
                    ReflectedShare * TracedHighlightShare(Light, P, Surface.N, Mirror, Surface.Roughness);
            }
'''),
('''    float Range = Light.PositionAndRange.w;
    float RangeSquared = Range * Range;
    if (DistanceSquared >= RangeSquared) {
        return false;
    }
    OutL = ToLight * rsqrt(max(DistanceSquared, 1e-8));
    float Ratio = DistanceSquared / RangeSquared;
    float Window = saturate(1.0 - Ratio * Ratio);
''','''    float Reach = EvaluateLightReach(Light, ToLight);
    if (Reach <= 0.0) {
        return false;
    }
    OutL = ToLight * rsqrt(max(DistanceSquared, 1e-8));
'''),
("(Size * Window * Window)","(Size * Reach)"),
('''    float Attenuation = (Window * Window) / max(DistanceSquared, 0.01);
    if (IsSpotLocalLight(Light)) {
        float CosAngle = dot(-OutL, Light.DirectionAndCosOuter.xyz);
        float Cone = saturate((CosAngle - Light.DirectionAndCosOuter.w) * Light.SpotParams.y);
        Attenuation *= Cone * Cone;
    }
    OutRadiance = Light.RadianceAndType.rgb * Attenuation;
    if (IsSpotLocalLight(Light) && Attenuation > 0.0) {
        OutRadiance *= EvaluateSpotCookie(Light, P) * EvaluateSpotIesProfile(Light, P);
    }
    return Attenuation > 0.0;''','''    OutRadiance = Light.RadianceAndType.rgb * (Reach / max(DistanceSquared, 0.01));
    if (IsSpotLocalLight(Light)) {
        OutRadiance *= EvaluateSpotCookie(Light, P) * EvaluateSpotIesProfile(Light, P);
    }
    return true;'''))
ed(S+"ScreenReflections.slang",("    float NdotV;\n};","    float3 Normal;\n};"),("    Ray.NdotV = 1.0;\n","    Ray.Normal = float3(0.0, 0.0, -1.0);\n"),("    Ray.NdotV = dot(N, V);\n","    Ray.Normal = N;\n"))
ed(S+"ScreenReflectionRays.slang",('''    const float SourceArea = InstanceBuffers[NonUniformResourceIndex(Globals.InstanceBufferBindless)][InstanceIndex]
                                 .EmissionScaleAndSourceArea.w;
    const float SourceShare = TracedHighlightShare(SourceArea, Out.HitDistance, Reflection.Roughness, Reflection.NdotV);
''','''    const uint SourceOfLight =
        InstanceBuffers[NonUniformResourceIndex(Globals.InstanceBufferBindless)][InstanceIndex].SourceOfLight;
    const float SourceShare = SourceOfLight < Globals.LocalLightCount
                                  ? ReflectedSourceShare(LoadLocalLight(Globals, SourceOfLight), Ray.Origin,
                                                         Globals, Reflection)
                                  : 1.0;
'''),("ReflectionOutput TraceSceneReflection(",'''// What a ray keeps of the glow of a light's source mesh: all that the light itself does not add as a highlight.
float ReflectedSourceShare(GpuLocalLight Light, float3 P, GpuSceneGlobals Globals, ReflectionRay Reflection) {
    const float3 N = CameraRelativeFromViewPosition(Globals, Reflection.Normal);
    const float3 Mirror = CameraRelativeFromViewPosition(Globals, Reflection.MirrorDirection);
    float Reach = EvaluateLightReach(Light, Light.PositionAndRange.xyz - P);
    if (IsRectLocalLight(Light) && !IsRectLit(Light, P)) {
        Reach = 0.0;
    }
    return 1.0 - Reach * (1.0 - TracedHighlightShare(Light, P, N, Mirror, Reflection.Roughness));
}

ReflectionOutput TraceSceneReflection('''))
ed(R+"include/plana/render/RenderScene.h",("    // What the materials' nits are multiplied by. Not 1 for the mesh a light shines from, which also has a glowing area.\n    core::Vec3 EmissionScale{1.0f, 1.0f, 1.0f};\n    f32 LightSourceAreaM2 = 0.0f;\n","    // What the materials' nits are multiplied by.\n    core::Vec3 EmissionScale{1.0f, 1.0f, 1.0f};\n    // Index in RenderScene::LocalLights of the light that shines from this mesh.\n    std::optional<u32> SourceOfLight;\n"))
ed(R+"src/RendererScene.cpp",("        Instance.EmissionScaleAndSourceArea = core::Vec4{Object.EmissionScale, Object.LightSourceAreaM2};\n        if (Object.LightSourceAreaM2 > 0.0f) {\n","        Instance.EmissionScale = Object.EmissionScale;\n        if (Object.SourceOfLight) {\n            Instance.SourceOfLight = *Object.SourceOfLight;\n"))
ed("tests/render/TestGpuStructLayout.cpp",("GpuInstanceData, EmissionScaleAndSourceArea),\n","GpuInstanceData, EmissionScale),\n            PLANA_CPP_FIELD(GpuInstanceData, SourceOfLight),\n"))
ed("engine/render_extract/src/RenderExtract.cpp",("    f32 AreaM2 = 0.0f;\n    // The color of","    f32 AreaM2 = 0.0f;\n    // Index of the light in RenderScene::LocalLights.\n    u32 LightIndex = 0;\n    // The color of"),
("        .AreaM2 = Glow.AreaM2 * Scale * Scale,\n","        .AreaM2 = Glow.AreaM2 * Scale * Scale,\n        .LightIndex = static_cast<u32>(Context.Scene.LocalLights.size()),\n"),
("Object.LightSourceAreaM2 = Found->second.AreaM2;","Object.SourceOfLight = Found->second.LightIndex;"))
