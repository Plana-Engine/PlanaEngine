// Single-tap shadows at a point with no surface (fog froxels, particle centers): no normal offset, one compare tap.
//
// Textually included after LocalLighting.slang by shaders that declare BindlessShadowArrays and LocalShadowBuffers.

// Sun shadow from the cascade that covers P (chosen by distance from the camera, 1 = lit).
float SampleSunShadowAtPoint(GpuSceneGlobals Globals, float3 P) {
    if (Globals.ShadowArrayBindless == 0xFFFFFFFFu || Globals.CascadeCount == 0u) {
        return 1.0;
    }
    float ViewDistance = length(P);
    uint CascadeIndex = Globals.CascadeCount;
    for (uint Index = 0u; Index < Globals.CascadeCount; ++Index) {
        if (ViewDistance < Globals.CascadeSplitsViewZ[Index]) {
            CascadeIndex = Index;
            break;
        }
    }
    if (CascadeIndex >= Globals.CascadeCount) {
        return 1.0;
    }
    float4 Clip = mul(Globals.CascadeViewProj[CascadeIndex], float4(P, 1.0));
    float3 Ndc = Clip.xyz / max(Clip.w, 1e-6);
    float2 Uv = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
    if (Uv.x <= 0.0 || Uv.x >= 1.0 || Uv.y <= 0.0 || Uv.y >= 1.0 || Ndc.z < 0.0 || Ndc.z >= 1.0) {
        return 1.0;
    }
    return BindlessShadowArrays[NonUniformResourceIndex(Globals.ShadowArrayBindless)]
        .SampleCmpLevelZero(float3(Uv, float(CascadeIndex)), saturate(Ndc.z - 0.0005));
}

// Single-tap spot or point light shadow from the atlas (1 = lit, lights without tiles are lit).
float SampleLocalShadowAtPoint(GpuSceneGlobals Globals, GpuLocalLight Light, float3 P) {
    uint Tile = SelectLocalShadowTile(Light, P, Globals.LocalShadowCount);
    if (Tile == 0xFFFFFFFFu) {
        return 1.0;
    }
    GpuLocalShadow Shadow = LocalShadowBuffers[NonUniformResourceIndex(Globals.LocalShadowBufferBindless)][Tile];
    float4 Clip = mul(Shadow.CameraRelativeViewProj, float4(P, 1.0));
    if (Clip.w <= 1e-5) {
        return 1.0;
    }
    float3 Ndc = Clip.xyz / Clip.w;
    float2 Uv = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
    if (Uv.x <= 0.0 || Uv.x >= 1.0 || Uv.y <= 0.0 || Uv.y >= 1.0 || Ndc.z <= 0.0 || Ndc.z >= 1.0) {
        return 1.0;
    }
    float Texel = Globals.LocalShadowAtlasTexel;
    float2 AtlasUv = clamp(Shadow.AtlasRect.xy + Uv * Shadow.AtlasRect.zw, Shadow.AtlasRect.xy + Texel,
                           Shadow.AtlasRect.xy + Shadow.AtlasRect.zw - Texel);
    return BindlessShadowArrays[NonUniformResourceIndex(Globals.LocalShadowAtlasBindless)]
        .SampleCmpLevelZero(float3(AtlasUv, 0.0), saturate(Ndc.z - 0.0002));
}
