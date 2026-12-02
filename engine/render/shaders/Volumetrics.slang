// M7 volumetric fog and light scattering.
//
// 1. InjectFroxels (compute): per froxel (screen tile x exponential view-depth slice) density from uniform + height
//    fog, in-scatter from the sun (cascade shadow), clustered local lights (spot atlas shadow) and an ambient term,
//    blended with the reprojected previous frame.
// 2. IntegrateFroxels (compute): front-to-back accumulation per froxel column -> (in-scatter, transmittance).
// 3. ApplyFragment: samples the integrated volume at the pixel's depth and adds the spot lights picked as beams,
//    by the beam method in GpuFogParams.Flags (M8 R1 compares them):
//    - Raymarch: marches each beam cone here with the shadow atlas.
//    - RaymarchHalf: MarchBeamsHalf (compute) marches at half resolution with half the steps; this pass upsamples
//      it by depth.
//    - Analytic: closed-form in-scatter along the pixel's chord through each cone, without shadows.
//    - Mesh: nothing here; BeamMeshVertex / BeamMeshFragment draw a cone per beam afterwards and add the chord's
//      closed-form in-scatter with a few shadow taps, only where the cone covers the screen.
//    Output (scatter, transmittance) is blended as dst * a + src.

import PbrCommon;

struct VolumetricPushConstants {
    uint GlobalsBufferBindless;
    uint FogParamsBindless;
    uint ScatterCurrBindless;
    uint ScatterPrevBindless;
    uint IntegratedBindless;
    uint DepthTextureBindless;
    uint BeamHalfBindless;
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
    uint Flags; // bits 0..1: beam method
    uint4 BeamLightIndices[16];
};

// Beam methods (render::SpotBeamMethod).
static const uint BeamMethodRaymarch = 0u;
static const uint BeamMethodRaymarchHalf = 1u;
static const uint BeamMethodMesh = 2u;
static const uint BeamMethodAnalytic = 3u;
// Keep in sync with BeamMeshSegments in Renderer.cpp (vertex count = segments * 6).
static const uint BeamMeshSegments = 24u;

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
                     uint Steps, float Noise) {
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
    Steps = max(Steps, 1u);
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

// View depth (meters) of the depth buffer at Uv, limited to the fog range.
float LoadViewDepth(GpuSceneGlobals Globals, GpuFogParams Fog, float2 Uv) {
    float Near = Globals.CameraParams.x;
    float Far = Globals.CameraParams.y;
    float DeviceDepth = BindlessTextures[NonUniformResourceIndex(Push.DepthTextureBindless)].SampleLevel(Uv, 0.0).r;
    float ViewDepth = (Near * Far) / max(Far - DeviceDepth * (Far - Near), 1e-6);
    return min(ViewDepth, Fog.DepthParams.y);
}

// Camera-relative unit ray of a pixel and the distance along it to the pixel's (fog-limited) depth.
void PixelRay(GpuSceneGlobals Globals, GpuFogParams Fog, float2 PixelPos, float ViewDepth, out float3 RayDir,
              out float MaxT) {
    float3 ViewDir = PixelViewDirection(Globals, PixelPos);
    MaxT = ViewDepth * length(ViewDir);
    RayDir = normalize(mul(Fog.ViewToCameraRelative, float4(ViewDir, 0.0)).xyz);
}

// Ray-marched in-scatter of every beam light along one pixel ray.
float3 MarchAllBeams(GpuSceneGlobals Globals, GpuFogParams Fog, float3 RayDir, float MaxT, uint Steps, float Noise) {
    float3 Scatter = float3(0.0, 0.0, 0.0);
    for (uint Beam = 0u; Beam < Fog.BeamCount; ++Beam) {
        uint LightIndex = Fog.BeamLightIndices[Beam >> 2u][Beam & 3u];
        if (LightIndex >= Globals.LocalLightCount) {
            continue;
        }
        Scatter += MarchSpotBeam(Globals, Fog, LoadLocalLight(Globals, LightIndex), RayDir, MaxT, Steps, Noise);
    }
    return Scatter;
}

// Interval [T0, T1] of the ray t * Dir (camera at the origin, unit Dir) inside the light's spot cone truncated at
// Range along its axis (the volume the light's range sphere can reach). The truncated cone is convex, so the
// interval is a single one.
bool SpotConeChord(GpuLocalLight Light, float3 Dir, out float T0, out float T1) {
    T0 = 0.0;
    T1 = 0.0;
    float3 Apex = Light.PositionAndRange.xyz;
    float Range = Light.PositionAndRange.w;
    float3 Axis = normalize(Light.DirectionAndCosOuter.xyz);
    float CosOuter = clamp(Light.DirectionAndCosOuter.w, 0.05, 0.9999);
    float Cos2 = CosOuter * CosOuter;
    float3 Co = -Apex;
    float Dv = dot(Dir, Axis);
    float Cov = dot(Co, Axis);
    // Axial slab 0 <= Cov + t * Dv <= Range.
    float Lo = -1e30;
    float Hi = 1e30;
    if (abs(Dv) > 1e-6) {
        float Ta = -Cov / Dv;
        float Tb = (Range - Cov) / Dv;
        Lo = min(Ta, Tb);
        Hi = max(Ta, Tb);
    } else if (Cov < 0.0 || Cov > Range) {
        return false;
    }
    // Double cone: g(t) = Qa t^2 + Qb t + Qc >= 0; the slab keeps only the forward nappe.
    float Qa = Dv * Dv - Cos2;
    float Qb = 2.0 * (Dv * Cov - dot(Dir, Co) * Cos2);
    float Qc = Cov * Cov - dot(Co, Co) * Cos2;
    if (abs(Qa) < 1e-6) {
        if (abs(Qb) < 1e-8) {
            if (Qc < 0.0) {
                return false;
            }
        } else if (Qb > 0.0) {
            Lo = max(Lo, -Qc / Qb);
        } else {
            Hi = min(Hi, -Qc / Qb);
        }
    } else {
        float Disc = Qb * Qb - 4.0 * Qa * Qc;
        if (Disc < 0.0) {
            if (Qa < 0.0) {
                return false;
            }
        } else {
            float Sq = sqrt(Disc);
            float R0 = (-Qb - Sq) / (2.0 * Qa);
            float R1 = (-Qb + Sq) / (2.0 * Qa);
            float RLo = min(R0, R1);
            float RHi = max(R0, R1);
            if (Qa < 0.0) {
                Lo = max(Lo, RLo);
                Hi = min(Hi, RHi);
            } else if (min(Hi, RLo) - Lo >= Hi - max(Lo, RHi)) {
                // Inside for t <= RLo or t >= RHi: one piece is the backward nappe, which the slab empties.
                Hi = min(Hi, RLo);
            } else {
                Lo = max(Lo, RHi);
            }
        }
    }
    T0 = Lo;
    T1 = Hi;
    return T1 > T0;
}

// Integral of 1 / |t Dir - Apex|^2 over [Ta, Tb] (unit Dir).
float InverseSquareIntegral(float3 Dir, float3 Apex, float Ta, float Tb) {
    float Tc = dot(Dir, Apex);
    float H = max(sqrt(max(dot(Apex, Apex) - Tc * Tc, 0.0)), 0.02);
    return (atan((Tb - Tc) / H) - atan((Ta - Tc) / H)) / H;
}

// Closed-form in-scatter of one spot light over [T0, T1] of the view ray: per segment the inverse-square falloff is
// integrated exactly and the rest (range window, cone, density, extinction, phase, optional shadow tap) is taken at
// one point of the segment (its middle, or Noise along it when shadowed so the taps dither for TAA).
float3 ChordSpotBeam(GpuSceneGlobals Globals, GpuFogParams Fog, GpuLocalLight Light, float3 RayDir, float T0,
                     float T1, uint Segments, bool UseShadow, float Noise) {
    float3 Apex = Light.PositionAndRange.xyz;
    float Dt = (T1 - T0) / float(Segments);
    float3 Sum = float3(0.0, 0.0, 0.0);
    for (uint Seg = 0u; Seg < Segments; ++Seg) {
        float Ta = T0 + float(Seg) * Dt;
        float Tm = Ta + Dt * (UseShadow ? Noise : 0.5);
        float3 P = RayDir * Tm;
        float3 L;
        float3 Radiance;
        if (!EvaluateLocalLight(Light, P, L, Radiance)) {
            continue;
        }
        float3 ToLight = Apex - P;
        float3 Unattenuated = Radiance * max(dot(ToLight, ToLight), 0.01);
        float Density = FogDensityAt(Fog, P);
        float Shadow = UseShadow ? SampleLocalShadowVolume(Globals, Light, P) : 1.0;
        float Weight = Density * Shadow * exp(-Density * Tm) * PhaseHenyeyGreenstein(dot(L, RayDir), Fog.HeightFog.w);
        Sum += Unattenuated * (Weight * InverseSquareIntegral(RayDir, Apex, Ta, Ta + Dt));
    }
    return Sum * (Light.SpotParams.z * Fog.LightScales.y) * Fog.AlbedoAndDensity.rgb;
}

// Analytic beams: closed-form in-scatter of every beam light along one pixel ray, without shadows.
float3 AnalyticAllBeams(GpuSceneGlobals Globals, GpuFogParams Fog, float3 RayDir, float MaxT) {
    float3 Scatter = float3(0.0, 0.0, 0.0);
    for (uint Beam = 0u; Beam < Fog.BeamCount; ++Beam) {
        uint LightIndex = Fog.BeamLightIndices[Beam >> 2u][Beam & 3u];
        if (LightIndex >= Globals.LocalLightCount) {
            continue;
        }
        GpuLocalLight Light = LoadLocalLight(Globals, LightIndex);
        float T0;
        float T1;
        if (!SpotConeChord(Light, RayDir, T0, T1)) {
            continue;
        }
        T0 = max(T0, Fog.DepthParams.x);
        T1 = min(T1, MaxT);
        if (T1 > T0) {
            Scatter += ChordSpotBeam(Globals, Fog, Light, RayDir, T0, T1, 3u, false, 0.5);
        }
    }
    return Scatter;
}

uint2 HalfBeamSize(GpuSceneGlobals Globals) {
    return (uint2(Globals.ViewportSizeAndInv.xy) + 1u) / 2u;
}

// RaymarchHalf: one ray per 2x2 pixel block (its top-left pixel), half the full-resolution steps. Writes
// float4(in-scatter, view depth) for the depth-aware upsample in ApplyFragment.
[shader("compute")]
[numthreads(8, 8, 1)]
void MarchBeamsHalf(uint3 Id : SV_DispatchThreadID) {
    GpuSceneGlobals Globals = LoadGlobals();
    GpuFogParams Fog = LoadFogParams();
    uint2 HalfSize = HalfBeamSize(Globals);
    if (Id.x >= HalfSize.x || Id.y >= HalfSize.y) {
        return;
    }
    float2 PixelPos = min(float2(Id.xy * 2u) + 0.5, Globals.ViewportSizeAndInv.xy - 0.5);
    float ViewDepth = LoadViewDepth(Globals, Fog, PixelPos * Globals.ViewportSizeAndInv.zw);
    float3 Scatter = float3(0.0, 0.0, 0.0);
    if (Globals.LocalLightCount > 0u) {
        float3 RayDir;
        float MaxT;
        PixelRay(Globals, Fog, PixelPos, ViewDepth, RayDir, MaxT);
        float Noise = InterleavedGradientNoise(float2(Id.xy), Fog.FrameIndex);
        Scatter = MarchAllBeams(Globals, Fog, RayDir, MaxT, max(Fog.BeamSteps / 2u, 4u), Noise);
    }
    if (any(isnan(Scatter)) || any(isinf(Scatter))) {
        Scatter = float3(0.0, 0.0, 0.0);
    }
    FroxelWriteBuffers[NonUniformResourceIndex(Push.BeamHalfBindless)][Id.y * HalfSize.x + Id.x] =
        float4(Scatter, ViewDepth);
}

// Bilinear upsample of the half-resolution beams, each tap weighted down by its relative depth difference so beams
// do not bleed across silhouettes.
float3 UpsampleHalfBeams(GpuSceneGlobals Globals, float2 PixelPos, float ViewDepth) {
    uint2 HalfSize = HalfBeamSize(Globals);
    float2 H = max((PixelPos - 0.5) * 0.5, float2(0.0, 0.0));
    uint2 I0 = min(uint2(floor(H)), HalfSize - 1u);
    uint2 I1 = min(I0 + 1u, HalfSize - 1u);
    float2 F = saturate(H - float2(I0));
    float3 Sum = float3(0.0, 0.0, 0.0);
    float WeightSum = 0.0;
    [unroll]
    for (uint Corner = 0u; Corner < 4u; ++Corner) {
        uint2 Sel = uint2(Corner & 1u, Corner >> 1u);
        uint2 I = uint2(Sel.x != 0u ? I1.x : I0.x, Sel.y != 0u ? I1.y : I0.y);
        float Bilinear = (Sel.x != 0u ? F.x : 1.0 - F.x) * (Sel.y != 0u ? F.y : 1.0 - F.y);
        float4 Tap = FroxelReadBuffers[NonUniformResourceIndex(Push.BeamHalfBindless)][I.y * HalfSize.x + I.x];
        float RelDiff = abs(Tap.w - ViewDepth) / max(ViewDepth, 1e-3);
        float Weight = (Bilinear + 1e-3) / (RelDiff + 0.01);
        Sum += Tap.rgb * Weight;
        WeightSum += Weight;
    }
    return Sum / max(WeightSum, 1e-6);
}

struct BeamMeshOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float3 CameraRelPos : TEXCOORD0;
    [[vk::location(1)]] nointerpolation uint Beam : TEXCOORD1;
};

// Mesh beams: instance = beam, BeamMeshSegments side triangles (apex fan) then as many cap triangles. The ring is
// the polygon circumscribing the cone's base circle, so the mesh covers every pixel whose ray meets the cone.
[shader("vertex")]
BeamMeshOutput BeamMeshVertex(uint VertexId : SV_VertexID, uint InstanceId : SV_InstanceID) {
    GpuSceneGlobals Globals = LoadGlobals();
    GpuFogParams Fog = LoadFogParams();
    BeamMeshOutput Out;
    Out.Beam = InstanceId;
    Out.CameraRelPos = float3(0.0, 0.0, 0.0);
    // Degenerate (zero-area) triangles for unused instances.
    Out.Position = float4(-2.0, -2.0, 0.5, 1.0);
    if (InstanceId >= Fog.BeamCount) {
        return Out;
    }
    uint LightIndex = Fog.BeamLightIndices[InstanceId >> 2u][InstanceId & 3u];
    if (LightIndex >= Globals.LocalLightCount) {
        return Out;
    }
    GpuLocalLight Light = LoadLocalLight(Globals, LightIndex);
    float3 Apex = Light.PositionAndRange.xyz;
    float Range = Light.PositionAndRange.w;
    float3 Axis = normalize(Light.DirectionAndCosOuter.xyz);
    float CosOuter = clamp(Light.DirectionAndCosOuter.w, 0.05, 0.9999);
    float TanOuter = sqrt(max(1.0 - CosOuter * CosOuter, 0.0)) / CosOuter;
    float Radius = Range * TanOuter / cos(Pi / float(BeamMeshSegments));
    float3 Up = (abs(Axis.y) > 0.99) ? float3(0.0, 0.0, 1.0) : float3(0.0, 1.0, 0.0);
    float3 BasisX = normalize(cross(Up, Axis));
    float3 BasisY = cross(Axis, BasisX);
    float3 BaseCenter = Apex + Axis * Range;

    uint Tri = VertexId / 3u;
    uint Corner = VertexId - Tri * 3u;
    bool Cap = Tri >= BeamMeshSegments;
    uint Segment = Cap ? Tri - BeamMeshSegments : Tri;
    float3 P;
    if (Corner == 0u) {
        P = Cap ? BaseCenter : Apex;
    } else {
        uint RingVertex = Segment + (((Corner == 1u) != Cap) ? 0u : 1u);
        float Angle = 2.0 * Pi * float(RingVertex % BeamMeshSegments) / float(BeamMeshSegments);
        P = BaseCenter + (BasisX * cos(Angle) + BasisY * sin(Angle)) * Radius;
    }
    Out.CameraRelPos = P;
    Out.Position = mul(Globals.CameraRelativeViewProj, float4(P, 1.0));
    return Out;
}

[shader("fragment")]
float4 BeamMeshFragment(BeamMeshOutput Input) : SV_Target0 {
    GpuSceneGlobals Globals = LoadGlobals();
    GpuFogParams Fog = LoadFogParams();
    uint LightIndex = Fog.BeamLightIndices[Input.Beam >> 2u][Input.Beam & 3u];
    if (Input.Beam >= Fog.BeamCount || LightIndex >= Globals.LocalLightCount) {
        discard;
    }
    GpuLocalLight Light = LoadLocalLight(Globals, LightIndex);
    float2 PixelPos = Input.Position.xy;
    float ViewDepth = LoadViewDepth(Globals, Fog, PixelPos * Globals.ViewportSizeAndInv.zw);
    float3 RayDir;
    float MaxT;
    PixelRay(Globals, Fog, PixelPos, ViewDepth, RayDir, MaxT);
    float T0;
    float T1;
    if (!SpotConeChord(Light, RayDir, T0, T1)) {
        discard;
    }
    // Both faces of the convex mesh rasterize; only the far one (past the chord's middle) adds the chord.
    if (dot(Input.CameraRelPos, RayDir) < 0.5 * (T0 + T1)) {
        discard;
    }
    T0 = max(T0, Fog.DepthParams.x);
    T1 = min(T1, MaxT);
    if (T1 <= T0) {
        discard;
    }
    float Noise = InterleavedGradientNoise(PixelPos, Fog.FrameIndex);
    float3 Scatter = ChordSpotBeam(Globals, Fog, Light, RayDir, T0, T1, 4u, true, Noise);
    if (any(isnan(Scatter)) || any(isinf(Scatter))) {
        Scatter = float3(0.0, 0.0, 0.0);
    }
    return float4(Scatter, 1.0);
}

[shader("fragment")]
float4 ApplyFragment(FullscreenOutput Input) : SV_Target0 {
    GpuSceneGlobals Globals = LoadGlobals();
    GpuFogParams Fog = LoadFogParams();

    float ViewDepth = LoadViewDepth(Globals, Fog, Input.Uv);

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
        uint Method = Fog.Flags & 3u;
        if (Method == BeamMethodRaymarchHalf) {
            Scatter += UpsampleHalfBeams(Globals, PixelPos, ViewDepth);
        } else if (Method == BeamMethodRaymarch || Method == BeamMethodAnalytic) {
            float3 RayDir;
            float MaxT;
            PixelRay(Globals, Fog, PixelPos, ViewDepth, RayDir, MaxT);
            if (Method == BeamMethodAnalytic) {
                Scatter += AnalyticAllBeams(Globals, Fog, RayDir, MaxT);
            } else {
                Scatter += MarchAllBeams(Globals, Fog, RayDir, MaxT, Fog.BeamSteps,
                                         InterleavedGradientNoise(PixelPos, Fog.FrameIndex));
            }
        }
    }
    if (any(isnan(Scatter)) || any(isinf(Scatter))) {
        Scatter = float3(0.0, 0.0, 0.0);
    }
    return float4(Scatter, Transmittance);
}
