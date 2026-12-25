struct ProbeBlend {
    uint ProbeIndices[2];
    float ProbeWeights[2];
    float SkyWeight;
};

ProbeBlend ComputeProbeBlend(GpuSceneGlobals Globals, float3 P) {
    ProbeBlend Blend;
    Blend.ProbeIndices[0] = 0u;
    Blend.ProbeIndices[1] = 0u;
    Blend.ProbeWeights[0] = 0.0;
    Blend.ProbeWeights[1] = 0.0;
    Blend.SkyWeight = 1.0;
    uint Used = 0u;
    for (uint ProbeIndex = 0u; ProbeIndex < Globals.ReflectionProbeCount && Used < 2u; ++ProbeIndex) {
        GpuReflectionProbe Probe =
            ReflectionProbeBuffers[NonUniformResourceIndex(Globals.ReflectionProbeBufferBindless)][ProbeIndex];
        float3 Inside = Probe.HalfExtents.xyz - abs(P - Probe.CenterAndBlendDistance.xyz);
        float Distance = min(Inside.x, min(Inside.y, Inside.z));
        if (Distance <= 0.0) {
            continue;
        }
        float Weight = saturate(Distance / max(Probe.CenterAndBlendDistance.w, 1e-3)) * Blend.SkyWeight;
        Blend.ProbeIndices[Used] = ProbeIndex;
        Blend.ProbeWeights[Used] = Weight;
        Blend.SkyWeight -= Weight;
        ++Used;
    }
    return Blend;
}

GpuReflectionProbe LoadReflectionProbe(GpuSceneGlobals Globals, uint ProbeIndex) {
    return ReflectionProbeBuffers[NonUniformResourceIndex(Globals.ReflectionProbeBufferBindless)][ProbeIndex];
}

// The sky maps hold the sky at an intensity of one; a probe holds the light that was around it when it was captured.
float3 SampleSkyIrradiance(GpuSceneGlobals Globals, float3 Direction) {
    if (Globals.IrradianceCubeBindless == 0xFFFFFFFFu) {
        return Globals.SkyHorizonColor.rgb * (0.5 * Globals.SunColorAndIblIntensity.w);
    }
    return BindlessCubemaps[NonUniformResourceIndex(Globals.IrradianceCubeBindless)].SampleLevel(Direction, 0.0).rgb *
           Globals.SunColorAndIblIntensity.w;
}

float3 SampleBlendedIrradiance(GpuSceneGlobals Globals, ProbeBlend Blend, float3 Direction) {
    float3 Result = (Blend.SkyWeight > 0.0) ? SampleSkyIrradiance(Globals, Direction) * Blend.SkyWeight
                                            : float3(0.0, 0.0, 0.0);
    [unroll]
    for (uint Slot = 0u; Slot < 2u; ++Slot) {
        if (Blend.ProbeWeights[Slot] > 0.0) {
            GpuReflectionProbe Probe = LoadReflectionProbe(Globals, Blend.ProbeIndices[Slot]);
            float3 Irradiance = BindlessCubemaps[NonUniformResourceIndex(Probe.IrradianceCubeBindless)]
                                    .SampleLevel(Direction, 0.0)
                                    .rgb;
            Result += Irradiance * Probe.HalfExtents.w * Blend.ProbeWeights[Slot];
        }
    }
    return Result;
}

float3 BoxProjectReflection(GpuReflectionProbe Probe, float3 P, float3 R) {
    float3 BoxMin = Probe.CenterAndBlendDistance.xyz - Probe.HalfExtents.xyz;
    float3 BoxMax = Probe.CenterAndBlendDistance.xyz + Probe.HalfExtents.xyz;
    float3 SafeR = float3(abs(R.x) > 1e-5 ? R.x : 1e-5, abs(R.y) > 1e-5 ? R.y : 1e-5, abs(R.z) > 1e-5 ? R.z : 1e-5);
    float3 FarT = max((BoxMax - P) / SafeR, (BoxMin - P) / SafeR);
    float HitT = max(min(FarT.x, min(FarT.y, FarT.z)), 0.0);
    return (P + R * HitT) - Probe.CenterAndBlendDistance.xyz;
}

float3 SampleBlendedSpecular(GpuSceneGlobals Globals, ProbeBlend Blend, float3 P, float3 R, float Lod,
                             float3 SkyFallback) {
    float3 Result = float3(0.0, 0.0, 0.0);
    if (Blend.SkyWeight > 0.0) {
        float3 Sky = SkyFallback;
        if (Globals.PrefilteredCubeBindless != 0xFFFFFFFFu) {
            Sky = BindlessCubemaps[NonUniformResourceIndex(Globals.PrefilteredCubeBindless)].SampleLevel(R, Lod).rgb *
                  Globals.SunColorAndIblIntensity.w;
        }
        Result += Sky * Blend.SkyWeight;
    }
    [unroll]
    for (uint Slot = 0u; Slot < 2u; ++Slot) {
        if (Blend.ProbeWeights[Slot] > 0.0) {
            GpuReflectionProbe Probe = LoadReflectionProbe(Globals, Blend.ProbeIndices[Slot]);
            float3 Direction = BoxProjectReflection(Probe, P, R);
            float3 Radiance = BindlessCubemaps[NonUniformResourceIndex(Probe.PrefilteredCubeBindless)]
                                  .SampleLevel(Direction, Lod)
                                  .rgb;
            Result += Radiance * Probe.HalfExtents.w * Blend.ProbeWeights[Slot];
        }
    }
    return Result;
}
