import PbrCommon;
import SceneBindings;

// Probes keep light for many frames, so a moving character would leave its shadow behind.
static const uint SceneRayMask = RayMaskStatic | RayMaskLightSource;

#include "ProbeGi.slang"

struct ProbeGiTraceBindings {
    StructuredBuffer<GpuGiProbeUpdate> Update;
    RWStructuredBuffer<float4> Ray;
};
[[vk::binding(0, 3)]] ParameterBlock<ProbeGiTraceBindings> Pass;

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
    GpuSceneGlobals Globals = Scene.Globals[0];
    const GpuGiProbeUpdate Update = Pass.Update[Slot];
    const uint Probe = Update.Probe;
    GpuGiGrid Grid;
    uint3 Place;
    float4 Result = float4(0.0, 0.0, 0.0, GiMissDistance);
    if (FindGiProbe(Globals, Probe, Grid, Place)) {
        float3 Origin = GiProbePosition(Grid, Place, GiProbeStateBefore(Globals, Update));
        float3 Direction = GiRayDirection(RayIndex, Push.RaysPerProbe, Update.RayRotation);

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
            float3 Radiance = ShadeHit(Globals, Direction, HitDistance, float3(0.0, 0.0, 0.0), GiTextureLod,
                                       Query.CommittedInstanceID() + Query.CommittedGeometryIndex(),
                                       Query.CommittedPrimitiveIndex(), Query.CommittedTriangleBarycentrics(),
                                       0.0, BackFace);
            Result = BackFace ? float4(0.0, 0.0, 0.0, -HitDistance) : float4(Radiance, HitDistance);
        } else {
            Result = float4(SampleSkyRadiance(Globals, Direction), GiMissDistance);
        }
    }
    Pass.Ray[Slot * Push.RaysPerProbe + RayIndex] = Result;
}
