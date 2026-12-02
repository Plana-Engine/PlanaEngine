// M7 volumetric fog and light scattering.
//
// 1. InjectFroxels (compute): per froxel (screen tile x exponential view-depth slice) density from uniform + height
//    fog, in-scatter from the sun (cascade shadow), clustered local lights (spot atlas shadow) and an ambient term,
//    blended with the reprojected previous frame.
// 2. IntegrateFroxels (compute): front-to-back accumulation per froxel column -> (in-scatter, transmittance).
// 3. ApplyFragment: samples the integrated volume at the pixel's depth and, for spot lights picked as beams, ray
//    marches their cone with the shadow atlas. Output (scatter, transmittance) is blended as dst * a + src.

import PbrCommon;

struct VolumetricPushConstants {
    uint GlobalsBufferBindless;
    uint FogParamsBindless;
    uint ScatterCurrBindless;
    uint ScatterPrevBindless;
    uint IntegratedBindless;
    uint DepthTextureBindless;
    uint Reserved0;
    uint Reserved1;
};

// Matches GpuFogParams in RendererGpuTypes.h.
struct GpuFogParams {
    float4x4 ViewToCameraRelative;
    float4x4 PrevViewProjFromCurrent;
    uint GridX;
    uint GridY;
    uint GridZ;
    uint TilePixels;
    float4 DepthParams;      // near, far, log(far / near), 1 / log(far / near)
    float4 AlbedoAndDensity; // scattering albedo rgb, uniform extinction per meter
    float4 HeightFog;        // density, camera-relative base y, falloff, anisotropy g
    float4 LightScales;      // sun scale, local light scale, temporal blend, history valid (0 / 1)
    float4 AmbientAndJitter; // ambient in-scatter radiance rgb, slice jitter [0, 1)
    uint BeamCount;
    uint BeamSteps;
    uint FrameIndex;
    uint Flags;
    uint4 BeamLightIndices[16];
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuFogParams> FogParamsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float4> FroxelReadBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> FroxelWriteBuffers[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];

[[vk::push_constant]] ConstantBuffer<VolumetricPushConstants> Push;

#include "LocalLighting.slang"

GpuSceneGlobals LoadGlobals() {
    return SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
}

GpuFogParams LoadFogParams() {
    return FogParamsBuffers[NonUniformResourceIndex(Push.FogParamsBindless)][0];
}

uint FroxelIndex(GpuFogParams Fog, uint X, uint Y, uint Z) {
    return (Z * Fog.GridY + Y) * Fog.GridX + X;
}

// View depth of a continuous slice coordinate (0 = near, GridZ = far).
float SliceToDepth(GpuFogParams Fog, float Slice) {
    return Fog.DepthParams.x * exp(Slice / float(Fog.GridZ) * Fog.DepthParams.z);
}

float DepthToSlice(GpuFogParams Fog, float Depth) {
    return log(max(Depth, Fog.DepthParams.x) / Fog.DepthParams.x) * Fog.DepthParams.w * float(Fog.GridZ);
}

float FogDensityAt(GpuFogParams Fog, float3 P) {
    float HeightTerm = Fog.HeightFog.x * exp(min(-(P.y - Fog.HeightFog.y) * Fog.HeightFog.z, 16.0));
    return max(Fog.AlbedoAndDensity.w + HeightTerm, 0.0);
}

float PhaseHenyeyGreenstein(float CosTheta, float G) {
    float G2 = G * G;
    float Denom = max(1.0 + G2 - 2.0 * G * CosTheta, 1e-4);
    return (1.0 - G2) / (4.0 * Pi * Denom * sqrt(Denom));
}

// View-space direction (not normalized, z = -1) of a pixel position.
float3 PixelViewDirection(GpuSceneGlobals Globals, float2 PixelPos) {
    float2 Uv = PixelPos * Globals.ViewportSizeAndInv.zw;
    float2 Ndc = float2(Uv.x * 2.0 - 1.0, 1.0 - Uv.y * 2.0);
    float TanY = Globals.CameraParams.z;
    float TanX = TanY * Globals.CameraParams.w;
    return float3(Ndc.x * TanX, Ndc.y * TanY, -1.0);
}

// Single-tap sun shadow for scattering (cascade by distance, 1 = lit).
float SampleSunShadowVolume(GpuSceneGlobals Globals, float3 P) {
    if (Globals.ShadowArrayBindless == 0xFFFFFFFFu || Globals.CascadeCount == 0u) {
        return 1.0;
    }
    float ViewDist = length(P);
    uint CascadeIdx = Globals.CascadeCount;
    for (uint Idx = 0u; Idx < Globals.CascadeCount; ++Idx) {
        if (ViewDist < Globals.CascadeSplitsViewZ[Idx]) {
            CascadeIdx = Idx;
            break;
        }
    }
    if (CascadeIdx >= Globals.CascadeCount) {
        return 1.0;
    }
    float4 Clip = mul(Globals.CascadeViewProj[CascadeIdx], float4(P, 1.0));
    float3 Ndc = Clip.xyz / max(Clip.w, 1e-6);
    float2 Uv = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
    if (Uv.x <= 0.0 || Uv.x >= 1.0 || Uv.y <= 0.0 || Uv.y >= 1.0 || Ndc.z < 0.0 || Ndc.z >= 1.0) {
        return 1.0;
    }
    return BindlessShadowArrays[NonUniformResourceIndex(Globals.ShadowArrayBindless)]
        .SampleCmpLevelZero(float3(Uv, float(CascadeIdx)), saturate(Ndc.z - 0.0005));
}

// Single-tap spot shadow from the atlas (1 = lit, lights without a tile are lit).
float SampleLocalShadowVolume(GpuSceneGlobals Globals, GpuLocalLight Light, float3 P) {
    float TileF = Light.SpotParams.w;
    if (TileF < 0.0 || Globals.LocalShadowCount == 0u) {
        return 1.0;
    }
    uint Tile = uint(TileF + 0.5);
    if (Tile >= Globals.LocalShadowCount) {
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

// Trilinear read of a froxel buffer. Coord is in froxel units with cell centers at i + 0.5.
float4 SampleFroxels(GpuFogParams Fog, uint BufferBindless, float3 Coord) {
    float3 C = Coord - 0.5;
    float3 MaxC = float3(float(Fog.GridX - 1u), float(Fog.GridY - 1u), float(Fog.GridZ - 1u));
    C = clamp(C, float3(0.0, 0.0, 0.0), MaxC);
    uint3 I0 = uint3(floor(C));
    uint3 I1 = min(I0 + 1u, uint3(Fog.GridX - 1u, Fog.GridY - 1u, Fog.GridZ - 1u));
    float3 F = C - float3(I0);
    float4 R = float4(0.0, 0.0, 0.0, 0.0);
    [unroll]
    for (uint Corner = 0u; Corner < 8u; ++Corner) {
        uint3 Sel = uint3(Corner & 1u, (Corner >> 1u) & 1u, (Corner >> 2u) & 1u);
        uint3 I = uint3(Sel.x != 0u ? I1.x : I0.x, Sel.y != 0u ? I1.y : I0.y, Sel.z != 0u ? I1.z : I0.z);
        float3 W3 = float3(Sel.x != 0u ? F.x : 1.0 - F.x, Sel.y != 0u ? F.y : 1.0 - F.y,
                           Sel.z != 0u ? F.z : 1.0 - F.z);
        R += FroxelReadBuffers[NonUniformResourceIndex(BufferBindless)][FroxelIndex(Fog, I.x, I.y, I.z)] *
             (W3.x * W3.y * W3.z);
    }
    return R;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void InjectFroxels(uint3 Id : SV_DispatchThreadID) {
    GpuFogParams Fog = LoadFogParams();
    if (Id.x >= Fog.GridX || Id.y >= Fog.GridY || Id.z >= Fog.GridZ) {
        return;
    }
    GpuSceneGlobals Globals = LoadGlobals();

    float2 PixelPos = min((float2(Id.xy) + 0.5) * float(Fog.TilePixels), Globals.ViewportSizeAndInv.xy - 0.5);
    float Depth = SliceToDepth(Fog, float(Id.z) + Fog.AmbientAndJitter.w);
    float3 ViewPos = PixelViewDirection(Globals, PixelPos) * Depth;
    float3 P = mul(Fog.ViewToCameraRelative, float4(ViewPos, 1.0)).xyz;
    float3 RayDir = normalize(P);
    float G = Fog.HeightFog.w;

    float Density = FogDensityAt(Fog, P);
    float3 Lighting = Fog.AmbientAndJitter.rgb;

    // Sun.
    float3 SunL = normalize(Globals.SunDirectionAndIntensity.xyz);
    float SunScale = Fog.LightScales.x * Globals.SunDirectionAndIntensity.w;
    if (SunScale > 0.0) {
        float3 SunRadiance = Globals.SunColorAndIblIntensity.rgb * SunScale;
        Lighting += SunRadiance * PhaseHenyeyGreenstein(dot(SunL, RayDir), G) * SampleSunShadowVolume(Globals, P);
    }

    // Clustered local lights (spot lights drawn as ray-marched beams are skipped here).
    if (Globals.LocalLightCount > 0u && Fog.LightScales.y > 0.0) {
        uint Cluster = ComputeLocalLightCluster(Globals, PixelPos, Depth);
        uint OffsetSlot = Cluster * 2u;
        uint Offset = ClusterUintBuffers[NonUniformResourceIndex(Globals.ClusterGridBindless)][OffsetSlot];
        uint Count = ClusterUintBuffers[NonUniformResourceIndex(Globals.ClusterGridBindless)][OffsetSlot + 1u];
        for (uint Item = 0u; Item < Count; ++Item) {
            GpuLocalLight Light = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, Offset + Item));
            if (Light.RadianceAndType.w > 1.5 || Light.SpotParams.z <= 0.0) {
                continue;
            }
            float3 L;
            float3 Radiance;
            if (!EvaluateLocalLight(Light, P, L, Radiance)) {
                continue;
            }
            Radiance *= Light.SpotParams.z * Fog.LightScales.y * SampleLocalShadowVolume(Globals, Light, P);
            Lighting += Radiance * PhaseHenyeyGreenstein(dot(L, RayDir), G);
        }
    }

    float4 Current = float4(Lighting * Fog.AlbedoAndDensity.rgb * Density, Density);

    // Temporal reuse: previous frame's value at the same world position.
    float Blend = Fog.LightScales.z;
    if (Fog.LightScales.w > 0.5 && Blend > 0.0) {
        float4 PrevClip = mul(Fog.PrevViewProjFromCurrent, float4(P, 1.0));
        if (PrevClip.w > 1e-4) {
            float2 PrevNdc = PrevClip.xy / PrevClip.w;
            float2 PrevUv = float2(PrevNdc.x * 0.5 + 0.5, 0.5 - PrevNdc.y * 0.5);
            if (all(PrevUv >= 0.0) && all(PrevUv <= 1.0)) {
                float2 PrevPixel = PrevUv * Globals.ViewportSizeAndInv.xy;
                float3 PrevCoord = float3(PrevPixel / float(Fog.TilePixels), DepthToSlice(Fog, PrevClip.w));
                if (PrevCoord.z <= float(Fog.GridZ)) {
                    float4 History = SampleFroxels(Fog, Push.ScatterPrevBindless, PrevCoord);
                    if (all(isfinite(History))) {
                        Current = lerp(Current, History, Blend);
                    }
                }
            }
        }
    }

    FroxelWriteBuffers[NonUniformResourceIndex(Push.ScatterCurrBindless)][FroxelIndex(Fog, Id.x, Id.y, Id.z)] =
        Current;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void IntegrateFroxels(uint3 Id : SV_DispatchThreadID) {
    GpuFogParams Fog = LoadFogParams();
    if (Id.x >= Fog.GridX || Id.y >= Fog.GridY) {
        return;
    }
    float3 Accum = float3(0.0, 0.0, 0.0);
    float Transmittance = 1.0;
    float PrevDepth = SliceToDepth(Fog, 0.0);
    for (uint Z = 0u; Z < Fog.GridZ; ++Z) {
        uint Index = FroxelIndex(Fog, Id.x, Id.y, Z);
        float4 Value = FroxelReadBuffers[NonUniformResourceIndex(Push.ScatterCurrBindless)][Index];
        float NextDepth = SliceToDepth(Fog, float(Z + 1u));
        float Thickness = NextDepth - PrevDepth;
        PrevDepth = NextDepth;
        float Sigma = max(Value.w, 1e-6);
        float SliceT = exp(-Sigma * Thickness);
        // Energy-conserving in-scatter over the slice (Hillaire 2015).
        float3 Scatter = (Value.rgb - Value.rgb * SliceT) / Sigma;
        Accum += Transmittance * Scatter;
        Transmittance *= SliceT;
        FroxelWriteBuffers[NonUniformResourceIndex(Push.IntegratedBindless)][Index] = float4(Accum, Transmittance);
    }
}

struct FullscreenOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
};

[shader("vertex")]
FullscreenOutput ApplyVertex(uint VertexId : SV_VertexID) {
    FullscreenOutput Out;
    Out.Uv = float2((VertexId << 1u) & 2u, VertexId & 2u);
    Out.Position = float4(Out.Uv * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

float InterleavedGradientNoise(float2 Pixel, uint Frame) {
    float2 P = Pixel + 5.588238 * float(Frame % 64u);
    return frac(52.9829189 * frac(dot(P, float2(0.06711056, 0.00583715))));
}

// Ray-marched in-scatter of one spot light along the view ray (0, MaxT], through its range sphere.
float3 MarchSpotBeam(GpuSceneGlobals Globals, GpuFogParams Fog, GpuLocalLight Light, float3 RayDir, float MaxT,
                     float Noise) {
    float3 Center = Light.PositionAndRange.xyz;
    float Range = Light.PositionAndRange.w;
    float B = dot(Center, RayDir);
    float C = dot(Center, Center) - Range * Range;
    float Disc = B * B - C;
    if (Disc <= 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    float Sq = sqrt(Disc);
    float T0 = max(B - Sq, Fog.DepthParams.x);
    float T1 = min(B + Sq, MaxT);
    if (T1 <= T0) {
        return float3(0.0, 0.0, 0.0);
    }
    uint Steps = max(Fog.BeamSteps, 1u);
    float Dt = (T1 - T0) / float(Steps);
    float3 Sum = float3(0.0, 0.0, 0.0);
    for (uint Step = 0u; Step < Steps; ++Step) {
        float T = T0 + (float(Step) + Noise) * Dt;
        float3 P = RayDir * T;
        float3 L;
        float3 Radiance;
        if (!EvaluateLocalLight(Light, P, L, Radiance)) {
            continue;
        }
        float Density = FogDensityAt(Fog, P);
        float Shadow = SampleLocalShadowVolume(Globals, Light, P);
        Sum += Radiance * (Density * Shadow * exp(-Density * T) * PhaseHenyeyGreenstein(dot(L, RayDir), Fog.HeightFog.w));
    }
    return Sum * (Dt * Light.SpotParams.z * Fog.LightScales.y) * Fog.AlbedoAndDensity.rgb;
}

[shader("fragment")]
float4 ApplyFragment(FullscreenOutput Input) : SV_Target0 {
    GpuSceneGlobals Globals = LoadGlobals();
    GpuFogParams Fog = LoadFogParams();

    float Near = Globals.CameraParams.x;
    float Far = Globals.CameraParams.y;
    float DeviceDepth =
        BindlessTextures[NonUniformResourceIndex(Push.DepthTextureBindless)].SampleLevel(Input.Uv, 0.0).r;
    float ViewDepth = (Near * Far) / max(Far - DeviceDepth * (Far - Near), 1e-6);
    ViewDepth = min(ViewDepth, Fog.DepthParams.y);

    float2 PixelPos = Input.Position.xy;
    float Slice = clamp(DepthToSlice(Fog, ViewDepth), 0.0, float(Fog.GridZ));
    // Integrated value z holds the column up to slice boundary z + 1.
    float2 Xy = PixelPos / float(Fog.TilePixels);
    float4 Volume;
    if (Slice < 1.0) {
        float4 First = SampleFroxels(Fog, Push.IntegratedBindless, float3(Xy, 0.5));
        Volume = lerp(float4(0.0, 0.0, 0.0, 1.0), First, Slice);
    } else {
        Volume = SampleFroxels(Fog, Push.IntegratedBindless, float3(Xy, Slice - 0.5));
    }
    float3 Scatter = max(Volume.rgb, float3(0.0, 0.0, 0.0));
    float Transmittance = saturate(Volume.a);

    if (Fog.BeamCount > 0u && Globals.LocalLightCount > 0u) {
        float3 ViewDir = PixelViewDirection(Globals, PixelPos);
        float MaxT = ViewDepth * length(ViewDir);
        float3 RayDir = normalize(mul(Fog.ViewToCameraRelative, float4(ViewDir, 0.0)).xyz);
        float Noise = InterleavedGradientNoise(PixelPos, Fog.FrameIndex);
        for (uint Beam = 0u; Beam < Fog.BeamCount; ++Beam) {
            uint LightIndex = Fog.BeamLightIndices[Beam >> 2u][Beam & 3u];
            if (LightIndex >= Globals.LocalLightCount) {
                continue;
            }
            Scatter += MarchSpotBeam(Globals, Fog, LoadLocalLight(Globals, LightIndex), RayDir, MaxT, Noise);
        }
    }
    if (any(isnan(Scatter)) || any(isinf(Scatter))) {
        Scatter = float3(0.0, 0.0, 0.0);
    }
    return float4(Scatter, Transmittance);
}
