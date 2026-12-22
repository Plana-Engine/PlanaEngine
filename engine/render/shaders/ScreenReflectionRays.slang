#include "ScreenReflections.slang"

[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> GiUintBuffers[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];
[[vk::binding(4, 0)]] RaytracingAccelerationStructure SceneAccelerationStructure;

#include "ProbeGi.slang"
#include "LocalLighting.slang"
#include "RayHitShading.slang"

static const float ReflectionTextureLod = 2.0;

float3 TraceSceneReflection(GpuSceneGlobals Globals, ReflectionRay Reflection) {
    RayDesc Ray;
    Ray.Origin = CameraRelativeFromViewPosition(Globals, Reflection.Start);
    Ray.Direction = normalize(CameraRelativeFromViewPosition(Globals, Reflection.Direction));
    Ray.TMin = 0.0;
    Ray.TMax = GiMissDistance;
    RayQuery<RAY_FLAG_NONE> Query;
    Query.TraceRayInline(SceneAccelerationStructure, RAY_FLAG_NONE, 0xFFu, Ray);
    while (Query.Proceed()) {
    }
    if (Query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
        return SampleSkyRadiance(Globals, Ray.Direction);
    }
    bool BackFace;
    return ShadeHit(Globals, Ray.Direction, ReflectionTextureLod, Query.CommittedInstanceID(),
                    Query.CommittedPrimitiveIndex(), Query.CommittedTriangleBarycentrics(), BackFace);
}

[shader("fragment")]
float4 TraceWithRaysMain(FullscreenOutput Input) : SV_Target0 {
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const ReflectionRay Ray = MakeReflectionRay(Globals, uint2(Input.Position.xy));
    if (!Ray.Valid) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float4 Screen = SampleScreenHit(Globals, Ray);
    const float3 Scene = (Screen.a < 1.0) ? TraceSceneReflection(Globals, Ray) : float3(0.0, 0.0, 0.0);
    return float4(lerp(Scene, Screen.rgb, Screen.a), Ray.RoughnessFade);
}
