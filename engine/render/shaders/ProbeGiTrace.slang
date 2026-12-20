// Realtime probe GI, step 1: trace RaysPerProbe rays from each probe updated this frame (ray queries against the
// scene's top-level acceleration structure) and record what each ray sees.
//
// A ray that hits a front face records the light leaving that point toward the probe: emissive, the sun and the
// local lights (each tested with a shadow ray) and the GI already stored around the hit point (so light keeps
// bouncing from frame to frame), all diffuse. A ray that hits a back face is inside a wall: it records a short
// negative distance and no light, which both the visibility test and the probe relocation read. A ray that hits
// nothing records the sky.

import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> GiUintBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> GiRayWriteBuffers[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];
[[vk::binding(4, 0)]] RaytracingAccelerationStructure SceneAccelerationStructure;

#include "ProbeGi.slang"

[[vk::push_constant]] ConstantBuffer<GiPushConstants> Push;

#include "LocalLighting.slang"

static const float GiTextureLod = 3.0;
static const uint StaticVertexWords = 12u;

uint LoadVertexWord(uint Vertex, uint Word) {
    return GiUintBuffers[NonUniformResourceIndex(Push.VertexBufferBindless)][Vertex * StaticVertexWords + Word];
}

float3 LoadVertexFloat3(uint Vertex, uint Word) {
    return asfloat(
        uint3(LoadVertexWord(Vertex, Word), LoadVertexWord(Vertex, Word + 1u), LoadVertexWord(Vertex, Word + 2u)));
}

float2 LoadVertexUv(uint Vertex) {
    return asfloat(uint2(LoadVertexWord(Vertex, 10u), LoadVertexWord(Vertex, 11u)));
}

uint LoadIndex(uint Index) {
    return GiUintBuffers[NonUniformResourceIndex(Push.IndexBufferBindless)][Index];
}

bool IsOccluded(float3 Origin, float3 Direction, float Distance) {
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> Query;
    RayDesc Ray;
    Ray.Origin = Origin;
    Ray.Direction = Direction;
    Ray.TMin = 0.0;
    Ray.TMax = Distance;
    Query.TraceRayInline(SceneAccelerationStructure, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, 0xFFu, Ray);
    while (Query.Proceed()) {
    }
    return Query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

float3 SampleSkyRadiance(GpuSceneGlobals Globals, float3 Direction) {
    float IblIntensity = Globals.SunColorAndIblIntensity.w;
    if (Globals.SkyCubeBindless != 0xFFFFFFFFu) {
        // 32 x 32 texels per face whatever the cube's size, with a panorama's sun clamped as in IblBake.slang: the
        // directional light already casts it.
        uint Width;
        uint Height;
        BindlessCubemaps[NonUniformResourceIndex(Globals.SkyCubeBindless)].GetDimensions(Width, Height);
        float SkyLod = log2(float(Width) / 32.0);
        float3 Sky =
            BindlessCubemaps[NonUniformResourceIndex(Globals.SkyCubeBindless)].SampleLevel(Direction, SkyLod).rgb;
        return min(Sky, float3(16.0, 16.0, 16.0)) * IblIntensity;
    }
    return Globals.SkyHorizonColor.rgb * (0.5 * IblIntensity);
}

float3 SampleIndirectIrradiance(GpuSceneGlobals Globals, float3 P, float3 N, float3 V) {
    float Coverage;
    float3 Irradiance = SampleGiIrradiance(Globals, P, N, V, Coverage);
    if (Coverage < 1.0) {
        float3 Ibl = Globals.SkyHorizonColor.rgb * 0.5;
        if (Globals.IrradianceCubeBindless != 0xFFFFFFFFu) {
            Ibl = BindlessCubemaps[NonUniformResourceIndex(Globals.IrradianceCubeBindless)].SampleLevel(N, 0.0).rgb;
        }
        Irradiance += Ibl * (Globals.SunColorAndIblIntensity.w * (1.0 - Coverage));
    }
    return Irradiance;
}

float3 EvaluateDirectIrradiance(GpuSceneGlobals Globals, float3 P, float3 N) {
    const float ShadowRayBias = 0.02;
    float3 Origin = P + N * ShadowRayBias;
    float3 Sum = float3(0.0, 0.0, 0.0);
    float3 SunL = normalize(Globals.SunDirectionAndIntensity.xyz);
    float SunNdotL = dot(N, SunL);
    if (Globals.SunDirectionAndIntensity.w > 0.0 && SunNdotL > 0.0 && !IsOccluded(Origin, SunL, GiMissDistance)) {
        Sum += Globals.SunColorAndIblIntensity.rgb * (Globals.SunDirectionAndIntensity.w * SunNdotL);
    }
    for (uint LightIndex = 0u; LightIndex < Globals.LocalLightCount; ++LightIndex) {
        GpuLocalLight Light = LoadLocalLight(Globals, LightIndex);
        float3 L;
        float3 Radiance;
        if (!EvaluateLocalLight(Light, P, L, Radiance)) {
            continue;
        }
        float NdotL = dot(N, L);
        if (NdotL <= 0.0) {
            continue;
        }
        float LightDistance = length(Light.PositionAndRange.xyz - Origin);
        if (!IsOccluded(Origin, L, max(LightDistance - ShadowRayBias, 0.0))) {
            Sum += Radiance * NdotL;
        }
    }
    return Sum;
}

float3 ShadeHit(GpuSceneGlobals Globals, float3 RayDirection, float HitDistance, uint InstanceIndex,
                uint PrimitiveIndex, float2 Barycentrics, out bool OutBackFace) {
    GpuInstanceData Instance = InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][InstanceIndex];
    GpuMaterialData Material =
        MaterialBuffers[NonUniformResourceIndex(Globals.MaterialBufferBindless)][Instance.MaterialIndex];

    uint FirstIndex = Instance.FirstIndex + PrimitiveIndex * 3u;
    uint3 Vertices = uint3(int3(uint3(LoadIndex(FirstIndex), LoadIndex(FirstIndex + 1u), LoadIndex(FirstIndex + 2u))) +
                           Instance.BaseVertex);
    float3 Weights = float3(1.0 - Barycentrics.x - Barycentrics.y, Barycentrics.x, Barycentrics.y);

    float3 P0 = mul(Instance.CameraRelativeModel, float4(LoadVertexFloat3(Vertices.x, 0u), 1.0)).xyz;
    float3 P1 = mul(Instance.CameraRelativeModel, float4(LoadVertexFloat3(Vertices.y, 0u), 1.0)).xyz;
    float3 P2 = mul(Instance.CameraRelativeModel, float4(LoadVertexFloat3(Vertices.z, 0u), 1.0)).xyz;
    float3 ObjectNormal = LoadVertexFloat3(Vertices.x, 3u) * Weights.x + LoadVertexFloat3(Vertices.y, 3u) * Weights.y +
                          LoadVertexFloat3(Vertices.z, 3u) * Weights.z;
    float3 N = normalize(mul(Instance.CameraRelativeModel, float4(ObjectNormal, 0.0)).xyz);
    float3 GeomN = cross(P1 - P0, P2 - P0);
    GeomN = dot(GeomN, GeomN) > 1e-20 ? normalize(GeomN) : N;
    if (dot(GeomN, N) < 0.0) {
        GeomN = -GeomN;
    }

    OutBackFace = dot(GeomN, RayDirection) > 0.0;
    if (OutBackFace) {
        if ((Instance.Flags & InstanceFlagDoubleSided) == 0u) {
            return float3(0.0, 0.0, 0.0);
        }
        OutBackFace = false;
        GeomN = -GeomN;
        N = -N;
    }

    float3 HitP = P0 * Weights.x + P1 * Weights.y + P2 * Weights.z;
    float2 MeshUv = LoadVertexUv(Vertices.x) * Weights.x + LoadVertexUv(Vertices.y) * Weights.y +
                    LoadVertexUv(Vertices.z) * Weights.z;
    float2 Uv = SurfaceUv(Globals, Material, MeshUv, HitP, GeomN) * Instance.UvScale;
    float3 BaseColor = BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)]
                           .SampleLevel(Uv, GiTextureLod)
                           .rgb *
                       Material.BaseColorFactor.rgb * Instance.TintColor.rgb;
    float3 Emissive = BindlessTextures[NonUniformResourceIndex(Material.EmissiveBindlessIndex)]
                          .SampleLevel(Uv, GiTextureLod)
                          .rgb *
                      Material.EmissiveAndNormalScale.xyz;
    if (Material.ShadingModel == ShadingModelUnlit) {
        return BaseColor + Emissive;
    }
    float3 DiffuseAlbedo = BaseColor * (1.0 - saturate(Material.PbrFactors.x));

    float3 V = -RayDirection;
    float3 Direct = EvaluateDirectIrradiance(Globals, HitP, GeomN);
    float3 Indirect = SampleIndirectIrradiance(Globals, HitP, GeomN, V);
    return DiffuseAlbedo * (Direct * (1.0 / Pi) + Indirect) + Emissive;
}

// One thread per ray: x = ray of the probe, group y = the probe's slot among this frame's probes.
[shader("compute")]
[numthreads(GiRayGroupSize, 1, 1)]
void TraceMain(uint3 ThreadId : SV_DispatchThreadID) {
    uint RayIndex = ThreadId.x;
    uint Slot = ThreadId.y;
    if (RayIndex >= Push.RaysPerProbe || Slot >= Push.ProbeCount) {
        return;
    }
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    uint Probe = GiTracedProbe(Push, Slot);
    GpuGiVolume Volume;
    uint3 Grid;
    float4 Result = float4(0.0, 0.0, 0.0, GiMissDistance);
    if (FindGiProbe(Globals, Probe, Volume, Grid)) {
        float3 Origin = GiProbePosition(Volume, Grid, LoadGiProbeState(Globals, Probe));
        float3 Direction = GiRayDirection(RayIndex, Push.RaysPerProbe, Push.RayRotation);

        RayQuery<RAY_FLAG_NONE> Query;
        RayDesc Ray;
        Ray.Origin = Origin;
        Ray.Direction = Direction;
        Ray.TMin = 0.0;
        Ray.TMax = GiMissDistance;
        Query.TraceRayInline(SceneAccelerationStructure, RAY_FLAG_NONE, 0xFFu, Ray);
        while (Query.Proceed()) {
        }
        if (Query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            float HitDistance = Query.CommittedRayT();
            bool BackFace;
            float3 Radiance = ShadeHit(Globals, Direction, HitDistance, Query.CommittedInstanceID(),
                                       Query.CommittedPrimitiveIndex(), Query.CommittedTriangleBarycentrics(),
                                       BackFace);
            Result = BackFace ? float4(0.0, 0.0, 0.0, -0.2 * HitDistance) : float4(Radiance, HitDistance);
        } else {
            Result = float4(SampleSkyRadiance(Globals, Direction), GiMissDistance);
        }
    }
    GiRayWriteBuffers[NonUniformResourceIndex(Push.RayBufferBindless)][Slot * Push.RaysPerProbe + RayIndex] = Result;
}
