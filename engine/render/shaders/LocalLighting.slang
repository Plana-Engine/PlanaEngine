// M7 clustered local lights (point / spot) for the PBR and Toon shading paths.
//
// Textually included by PbrLit.slang after its Bindless resource declarations (LocalLightBuffers,
// ClusterUintBuffers) and before ToonShading.slang. Every entry point checks Globals.LocalLightCount first, so a
// scene without local lights runs none of this code.

// Cluster of a pixel: screen tile from the fragment position, exponential depth slice from the view depth
// (matches render::ComputeLightClusterIndex).
uint ComputeLocalLightCluster(GpuSceneGlobals Globals, float2 FragCoord, float ViewDepth) {
    uint TileX = min(uint(max(FragCoord.x * Globals.ViewportSizeAndInv.z, 0.0) * float(Globals.ClusterTilesX)),
                     Globals.ClusterTilesX - 1u);
    uint TileY = min(uint(max(FragCoord.y * Globals.ViewportSizeAndInv.w, 0.0) * float(Globals.ClusterTilesY)),
                     Globals.ClusterTilesY - 1u);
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
    float DistSq = dot(ToLight, ToLight);
    float Range = Light.PositionAndRange.w;
    float RangeSq = Range * Range;
    if (DistSq >= RangeSq) {
        return false;
    }
    OutL = ToLight * rsqrt(max(DistSq, 1e-8));
    float Ratio = DistSq / RangeSq;
    float Window = saturate(1.0 - Ratio * Ratio);
    float Atten = (Window * Window) / max(DistSq, 0.01);
    if (Light.RadianceAndType.w > 0.5) {
        float CosAngle = dot(-OutL, Light.DirectionAndCosOuter.xyz);
        float Cone = saturate((CosAngle - Light.DirectionAndCosOuter.w) * Light.SpotParams.y);
        Atten *= Cone * Cone;
    }
    OutRadiance = Light.RadianceAndType.rgb * Atten;
    return Atten > 0.0;
}

// Offset and count of the pixel's cluster in ClusterLightIndexBindless.
uint2 LoadLocalLightCluster(GpuSceneGlobals Globals, float2 FragCoord, float3 CameraRelativePos) {
    float ViewDepth = -mul(Globals.CameraRelativeView, float4(CameraRelativePos, 1.0)).z;
    uint Cluster = ComputeLocalLightCluster(Globals, FragCoord, ViewDepth);
    uint OffsetSlot = Cluster * 2u;
    return uint2(ClusterUintBuffers[NonUniformResourceIndex(Globals.ClusterGridBindless)][OffsetSlot],
                 ClusterUintBuffers[NonUniformResourceIndex(Globals.ClusterGridBindless)][OffsetSlot + 1u]);
}

uint LoadClusterLightIndex(GpuSceneGlobals Globals, uint Slot) {
    return ClusterUintBuffers[NonUniformResourceIndex(Globals.ClusterLightIndexBindless)][Slot];
}

// Cook-Torrance GGX from every local light of the pixel's cluster (same BRDF as the sun term).
float3 EvaluateLocalLightsPbr(GpuSceneGlobals Globals, float2 FragCoord, float3 P, float3 N, float3 V,
                              float3 DiffuseAlbedo, float3 F0, float Roughness) {
    float3 Sum = float3(0.0, 0.0, 0.0);
    float NdotV = max(dot(N, V), 1e-4);
    uint2 OffsetCount = LoadLocalLightCluster(Globals, FragCoord, P);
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
        float3 H = normalize(V + L);
        float NdotH = saturate(dot(N, H));
        float VdotH = saturate(dot(V, H));
        float D = DistributionGgx(NdotH, Roughness);
        float Vis = VisibilitySmithGgxCorrelated(NdotV, NdotL, Roughness);
        float3 F = FresnelSchlick(VdotH, F0);
        float3 Kd = 1.0 - F;
        Sum += (Kd * (DiffuseAlbedo / Pi) + D * Vis * F) * Radiance * NdotL;
    }
    return Sum;
}

// Toon fill / color lights: every local light except the Toon key light adds a ramp-banded soft color term plus a
// back-light rim, so stage colors show on characters while the key light alone shapes the face shadow.
float3 EvaluateLocalLightsToon(GpuSceneGlobals Globals, float2 FragCoord, float3 P, float3 N, float3 V,
                               float3 BaseColor, uint SkipLightIndex) {
    float3 Sum = float3(0.0, 0.0, 0.0);
    float NdotV = saturate(dot(N, V));
    float RimShape = pow(1.0 - NdotV, 4.0);
    float DiffuseScale = Globals.ToonLightParams.x / Pi;
    uint2 OffsetCount = LoadLocalLightCluster(Globals, FragCoord, P);
    for (uint Item = 0u; Item < OffsetCount.y; ++Item) {
        uint LightIndex = LoadClusterLightIndex(Globals, OffsetCount.x + Item);
        if (LightIndex == SkipLightIndex) {
            continue;
        }
        float3 L;
        float3 Radiance;
        if (!EvaluateLocalLight(LoadLocalLight(Globals, LightIndex), P, L, Radiance)) {
            continue;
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
