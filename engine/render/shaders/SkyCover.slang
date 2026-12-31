// The sky cover map is the depth of the scene seen straight from above, so it tells what lies under a roof.

// 1 where snow falls on P, 0 under a roof. Beyond the map everything counts as open.
float SampleSkyOpenness(GpuSceneGlobals Globals, float3 P, float SoftRadiusM) {
    if (Globals.HasSkyCover == 0u) {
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
        const float CoverDepth = Lighting.SkyCover
                                     .SampleLevel(Lighting.LinearClamp, Uv + Taps[Tap] *
                                         (SoftRadiusM / Globals.SkyCoverWidthM), 0.0)
                                     .r;
        const float BelowCoverM = (Clip.z - CoverDepth) * Globals.SkyCoverDepthM;
        Open += 1.0 - saturate((BelowCoverM - ToleranceM) / SoftnessM);
    }
    return lerp(1.0, Open * 0.2, saturate(FromEdge * 20.0));
}
