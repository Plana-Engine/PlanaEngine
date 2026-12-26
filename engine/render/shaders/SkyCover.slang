// The sky cover map is the depth of the scene seen along the falling rain, so it tells what lies under a roof.

// 1 where the sky rains on P, 0 under a roof. Beyond the map everything counts as open.
float SampleSkyOpenness(GpuSceneGlobals Globals, float3 P, float SoftRadiusM) {
    if (Globals.SkyCoverBindless == 0xFFFFFFFFu) {
        return 1.0;
    }
    const float3 Clip = mul(Globals.SkyCoverViewProj, float4(P, 1.0)).xyz;
    const float2 Uv = float2(Clip.x * 0.5 + 0.5, 0.5 - Clip.y * 0.5);
    const float FromEdge = min(min(Uv.x, 1.0 - Uv.x), min(Uv.y, 1.0 - Uv.y));
    if (FromEdge <= 0.0) {
        return 1.0;
    }
    const float ToleranceM = 0.06;
    const float SoftnessM = 0.1;
    static const float2 Taps[5] = {float2(0.0, 0.0), float2(0.38, 0.92), float2(-0.92, 0.38), float2(-0.38, -0.92),
                                   float2(0.92, -0.38)};
    float Open = 0.0;
    [unroll]
    for (uint Tap = 0u; Tap < 5u; ++Tap) {
        const float CoverDepth = BindlessTextures[NonUniformResourceIndex(Globals.SkyCoverBindless)]
                                     .SampleLevel(Uv + Taps[Tap] * (SoftRadiusM / Globals.SkyCoverWidthM), 0.0)
                                     .r;
        const float BelowCoverM = (Clip.z - CoverDepth) * Globals.SkyCoverDepthM;
        Open += 1.0 - saturate((BelowCoverM - ToleranceM) / SoftnessM);
    }
    return lerp(1.0, Open * 0.2, saturate(FromEdge * 20.0));
}

// The highest thing above or below P that rain can hit, along the fall.
float3 FindRainedOnPoint(GpuSceneGlobals Globals, float3 P, float3 FallDirection) {
    const float3 Clip = mul(Globals.SkyCoverViewProj, float4(P, 1.0)).xyz;
    const float2 Uv = float2(Clip.x * 0.5 + 0.5, 0.5 - Clip.y * 0.5);
    const float CoverDepth =
        BindlessTextures[NonUniformResourceIndex(Globals.SkyCoverBindless)].SampleLevel(Uv, 0.0).r;
    return P + FallDirection * ((CoverDepth - Clip.z) * Globals.SkyCoverDepthM);
}

// How far P lies above what rain can hit there. Beyond the map everything counts as high up.
float HeightAboveRainedOn(GpuSceneGlobals Globals, float3 P) {
    static const float HighUpM = 1000.0;
    if (Globals.SkyCoverBindless == 0xFFFFFFFFu) {
        return HighUpM;
    }
    const float3 Clip = mul(Globals.SkyCoverViewProj, float4(P, 1.0)).xyz;
    const float2 Uv = float2(Clip.x * 0.5 + 0.5, 0.5 - Clip.y * 0.5);
    if (any(Uv < 0.0) || any(Uv > 1.0)) {
        return HighUpM;
    }
    const float CoverDepth =
        BindlessTextures[NonUniformResourceIndex(Globals.SkyCoverBindless)].SampleLevel(Uv, 0.0).r;
    // The map is seen along the slanted fall, and a part of that way is height.
    const float HeightShare = abs(Globals.SkyCoverViewProj[2].y) * Globals.SkyCoverDepthM;
    return (CoverDepth - Clip.z) * Globals.SkyCoverDepthM * HeightShare;
}
