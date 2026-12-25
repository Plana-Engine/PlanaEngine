import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuExtraVertex> ExtraVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> GiUintBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> GiRayWriteBuffers[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];
[[vk::binding(4, 0)]] RaytracingAccelerationStructure SceneAccelerationStructure;

// Probes keep light for many frames, so a moving character would leave its shadow behind.
static const uint SceneRayMask = RayMaskStatic | RayMaskLightSource;

#include "ProbeGi.slang"

[[vk::push_constant]] ConstantBuffer<GiPushConstants> Push;

#include "LocalLighting.slang"

#include "RayHitShading.slang"

static const float GiTextureLod = 3.0;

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
        TraceScene(Globals, Ray, SceneRayMask, Query);
        if (Query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
            float HitDistance = Query.CommittedRayT();
            bool BackFace;
            float3 Radiance = ShadeHit(Globals, Direction, HitDistance, GiTextureLod,
                                       Query.CommittedInstanceID() + Query.CommittedGeometryIndex(),
                                       Query.CommittedPrimitiveIndex(), Query.CommittedTriangleBarycentrics(),
                                       0.0, BackFace);
            Result = BackFace ? float4(0.0, 0.0, 0.0, -0.2 * HitDistance) : float4(Radiance, HitDistance);
        } else {
            Result = float4(SampleSkyRadiance(Globals, Direction), GiMissDistance);
        }
    }
    GiRayWriteBuffers[NonUniformResourceIndex(Push.RayBufferBindless)][Slot * Push.RaysPerProbe + RayIndex] = Result;
}
