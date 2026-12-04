// Clustered local lights (point / spot) for the PBR and Toon shading paths.
//
// Textually included by PbrLit.slang after its Bindless resource declarations (LocalLightBuffers,
// ClusterUintBuffers) and before ToonShading.slang. Every entry point checks Globals.LocalLightCount first, so a
// scene without local lights runs none of this code.

// Cluster of a pixel: screen tile from the fragment position, exponential depth slice from the view depth
// (matches render::ComputeLightClusterIndex).
uint ComputeLocalLightCluster(GpuSceneGlobals Globals, float2 FragmentCoordinate, float ViewDepth) {
    float2 TileUv = max(FragmentCoordinate * Globals.ViewportSizeAndInverse.zw, float2(0.0, 0.0));
    uint TileX = min(uint(TileUv.x * float(Globals.ClusterTilesX)), Globals.ClusterTilesX - 1u);
    uint TileY = min(uint(TileUv.y * float(Globals.ClusterTilesY)), Globals.ClusterTilesY - 1u);
    float SliceF = log(max(ViewDepth, 1e-4)) * Globals.ClusterZParams.x + Globals.ClusterZParams.y;
    uint Slice = uint(clamp(SliceF, 0.0, float(Globals.ClusterSlices - 1u)));
    return (Slice * Globals.ClusterTilesY + TileY) * Globals.ClusterTilesX + TileX;
}

GpuLocalLight LoadLocalLight(GpuSceneGlobals Globals, uint LightIndex) {
    return LocalLightBuffers[NonUniformResourceIndex(Globals.LocalLightBufferBindless)][LightIndex];
}

// Direction toward the light and incoming radiance at camera-relative position P. Inverse-square falloff windowed
// to zero at the light's range, times the squared smooth spot cone. Returns false when the light does not reach P.
bool EvaluateLocalLight(GpuLocalLight Light, float3 P, out float3 OutL, out float3 OutRadiance) {
    OutL = float3(0.0, 1.0, 0.0);
    OutRadiance = float3(0.0, 0.0, 0.0);
    float3 ToLight = Light.PositionAndRange.xyz - P;
    float DistanceSquared = dot(ToLight, ToLight);
    float Range = Light.PositionAndRange.w;
    float RangeSquared = Range * Range;
    if (DistanceSquared >= RangeSquared) {
        return false;
    }
    OutL = ToLight * rsqrt(max(DistanceSquared, 1e-8));
    float Ratio = DistanceSquared / RangeSquared;
    float Window = saturate(1.0 - Ratio * Ratio);
    float Attenuation = (Window * Window) / max(DistanceSquared, 0.01);
    if (Light.RadianceAndType.w > 0.5) {
        float CosAngle = dot(-OutL, Light.DirectionAndCosOuter.xyz);
        float Cone = saturate((CosAngle - Light.DirectionAndCosOuter.w) * Light.SpotParams.y);
        Attenuation *= Cone * Cone;
    }
    OutRadiance = Light.RadianceAndType.rgb * Attenuation;
    return Attenuation > 0.0;
}

// Spot light shadow from its atlas tile (3x3 PCF, normal offset of ~1.5 tile texels at the receiver distance).
// 1 = lit; lights without a tile this frame are always lit.
float EvaluateLocalShadow(GpuSceneGlobals Globals, GpuLocalLight Light, float3 P, float3 GeomN) {
    float TileF = Light.SpotParams.w;
    if (TileF < 0.0 || Globals.LocalShadowCount == 0u) {
        return 1.0;
    }
    uint Tile = uint(TileF + 0.5);
    if (Tile >= Globals.LocalShadowCount) {
        return 1.0;
    }
    GpuLocalShadow Shadow = LocalShadowBuffers[NonUniformResourceIndex(Globals.LocalShadowBufferBindless)][Tile];
    float Texel = Globals.LocalShadowAtlasTexel;
    float TileTexels = max(Shadow.AtlasRect.z / max(Texel, 1e-8), 1.0);
    float CosOuter = clamp(Light.DirectionAndCosOuter.w, 0.05, 1.0);
    float TangentOuter = sqrt(max(1.0 - CosOuter * CosOuter, 0.0)) / CosOuter;
    float Distance = length(Light.PositionAndRange.xyz - P);
    float TexelWorld = Distance * (2.0 * TangentOuter) / TileTexels;
    float3 Biased = P + GeomN * (TexelWorld * 1.5);

    float4 Clip = mul(Shadow.CameraRelativeViewProj, float4(Biased, 1.0));
    if (Clip.w <= 1e-5) {
        return 1.0;
    }
    float3 Ndc = Clip.xyz / Clip.w;
    float2 Uv = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
    if (Uv.x <= 0.0 || Uv.x >= 1.0 || Uv.y <= 0.0 || Uv.y >= 1.0 || Ndc.z <= 0.0 || Ndc.z >= 1.0) {
        return 1.0;
    }
    float2 AtlasUv = Shadow.AtlasRect.xy + Uv * Shadow.AtlasRect.zw;
    float2 TileMin = Shadow.AtlasRect.xy + Texel * 1.5;
    float2 TileMax = Shadow.AtlasRect.xy + Shadow.AtlasRect.zw - Texel * 1.5;
    float RefDepth = saturate(Ndc.z - 0.00005);

    float Sum = 0.0;
    [unroll]
    for (int Dy = -1; Dy <= 1; ++Dy) {
        [unroll]
        for (int Dx = -1; Dx <= 1; ++Dx) {
            float2 SampleUv = clamp(AtlasUv + float2(float(Dx), float(Dy)) * Texel, TileMin, TileMax);
            Sum += BindlessShadowArrays[NonUniformResourceIndex(Globals.LocalShadowAtlasBindless)]
                       .SampleCmpLevelZero(float3(SampleUv, 0.0), RefDepth);
        }
    }
    return Sum / 9.0;
}

// Offset and count of the pixel's cluster in ClusterLightIndexBindless.
uint2 LoadLocalLightCluster(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 CameraRelativePosition) {
    float ViewDepth = -mul(Globals.CameraRelativeView, float4(CameraRelativePosition, 1.0)).z;
    uint Cluster = ComputeLocalLightCluster(Globals, FragmentCoordinate, ViewDepth);
    uint OffsetSlot = Cluster * 2u;
    return uint2(ClusterUintBuffers[NonUniformResourceIndex(Globals.ClusterGridBindless)][OffsetSlot],
                 ClusterUintBuffers[NonUniformResourceIndex(Globals.ClusterGridBindless)][OffsetSlot + 1u]);
}

uint LoadClusterLightIndex(GpuSceneGlobals Globals, uint Slot) {
    return ClusterUintBuffers[NonUniformResourceIndex(Globals.ClusterLightIndexBindless)][Slot];
}

// Cook-Torrance GGX from every local light of the pixel's cluster (same BRDF as the sun term).
float3 EvaluateLocalLightsPbr(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 P, float3 N, float3 GeomN,
                              float3 V, float3 DiffuseAlbedo, float3 F0, float Roughness) {
    float3 Sum = float3(0.0, 0.0, 0.0);
    float NdotV = max(dot(N, V), 1e-4);
    uint2 OffsetCount = LoadLocalLightCluster(Globals, FragmentCoordinate, P);
    for (uint Item = 0u; Item < OffsetCount.y; ++Item) {
        GpuLocalLight Light = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, OffsetCount.x + Item));
        float3 L;
        float3 Radiance;
        if (!EvaluateLocalLight(Light, P, L, Radiance)) {
            continue;
        }
        float NdotL = saturate(dot(N, L));
        if (NdotL <= 0.0) {
            continue;
        }
        Radiance *= EvaluateLocalShadow(Globals, Light, P, GeomN);
        float3 H = normalize(V + L);
        float NdotH = saturate(dot(N, H));
        float VdotH = saturate(dot(V, H));
        float D = DistributionGgx(NdotH, Roughness);
        float Visibility = VisibilitySmithGgxCorrelated(NdotV, NdotL, Roughness);
        float3 F = FresnelSchlick(VdotH, F0);
        float3 Kd = 1.0 - F;
        Sum += (Kd * (DiffuseAlbedo / Pi) + D * Visibility * F) * Radiance * NdotL;
    }
    return Sum;
}

// Toon fill / color lights: every local light except the Toon key light adds a ramp-banded soft color term plus a
// back-light rim, so stage colors show on characters while the key light alone shapes the face shadow.
float3 EvaluateLocalLightsToon(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 P, float3 N, float3 GeomN,
                               float3 V, float3 BaseColor, uint SkipLightIndex) {
    float3 Sum = float3(0.0, 0.0, 0.0);
    float NdotV = saturate(dot(N, V));
    float RimShape = pow(1.0 - NdotV, 4.0);
    float DiffuseScale = Globals.ToonLightParams.x / Pi;
    uint2 OffsetCount = LoadLocalLightCluster(Globals, FragmentCoordinate, P);
    for (uint Item = 0u; Item < OffsetCount.y; ++Item) {
        uint LightIndex = LoadClusterLightIndex(Globals, OffsetCount.x + Item);
        if (LightIndex == SkipLightIndex) {
            continue;
        }
        GpuLocalLight Light = LoadLocalLight(Globals, LightIndex);
        float3 L;
        float3 Radiance;
        if (!EvaluateLocalLight(Light, P, L, Radiance)) {
            continue;
        }
        Radiance *= EvaluateLocalShadow(Globals, Light, P, GeomN);
        // Cap each light's exposed diffuse radiance (hue kept), like the key light + fill cap in ToonShading.
        float Peak = max(Radiance.r, max(Radiance.g, Radiance.b)) * DiffuseScale;
        if (Peak > Globals.ToonLightLimitParams.x) {
            Radiance *= Globals.ToonLightLimitParams.x / Peak;
        }
        float HalfLambert = dot(N, L) * 0.5 + 0.5;
        float Band = smoothstep(0.45, 0.65, HalfLambert);
        float Wrap = lerp(0.15, 1.0, Band) * saturate(HalfLambert * 2.0);
        float BackLight = saturate(dot(L, -V) * 0.5 + 0.5);
        float Rim = RimShape * BackLight;
        Sum += Radiance * (BaseColor * (Wrap * DiffuseScale) +
                           lerp(BaseColor, float3(1.0, 1.0, 1.0), 0.5) * (Rim * 0.35));
    }
    return Sum;
}
