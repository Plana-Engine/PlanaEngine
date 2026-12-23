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

static const uint SceneRayMask = RayMaskStatic | RayMaskDeformed | RayMaskLightSource;

#include "ProbeGi.slang"
#include "LocalLighting.slang"
#include "RayHitShading.slang"

static const float ReflectionTextureLod = 2.0;

// A ray only tells whether the sky is visible. Its colour is the baked reflection every other surface uses, which is
// already averaged over the roughness and leaves the sun to the sun light.
float3 SampleReflectedSky(GpuSceneGlobals Globals, ReflectionRay Reflection, float3 RayDirection) {
    if (Globals.PrefilteredCubeBindless == 0xFFFFFFFFu) {
        return SampleSkyRadiance(Globals, RayDirection);
    }
    const float3 Mirror = normalize(CameraRelativeFromViewPosition(Globals, Reflection.MirrorDirection));
    return BindlessCubemaps[NonUniformResourceIndex(Globals.PrefilteredCubeBindless)]
               .SampleLevel(Mirror, Reflection.Roughness * PrefilteredCubeMaxLod)
               .rgb *
           Globals.SunColorAndIblIntensity.w;
}

ReflectionOutput TraceSceneReflection(GpuSceneGlobals Globals, ReflectionRay Reflection) {
    RayDesc Ray;
    Ray.Origin = CameraRelativeFromViewPosition(Globals, Reflection.Start);
    Ray.Direction = normalize(CameraRelativeFromViewPosition(Globals, Reflection.Direction));
    Ray.TMin = 0.0;
    Ray.TMax = GiMissDistance;
    RayQuery<RAY_FLAG_NONE> Query;
    TraceScene(Globals, Ray, SceneRayMask, Query);
    if (Query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
        ReflectionOutput Sky;
        Sky.Color = float4(SampleReflectedSky(Globals, Reflection, Ray.Direction), 1.0);
        Sky.HitDistance = GiMissDistance;
        return Sky;
    }
    bool BackFace;
    ReflectionOutput Out;
    Out.HitDistance = Query.CommittedRayT();
    Out.Color.a = 1.0;
    const uint InstanceIndex = Query.CommittedInstanceID() + Query.CommittedGeometryIndex();
    const uint SourceOfLight =
        InstanceBuffers[NonUniformResourceIndex(Globals.InstanceBufferBindless)][InstanceIndex].SourceOfLight;
    float SourceShare = 1.0;
    if (SourceOfLight < Globals.LocalLightCount) {
        const float3 N = CameraRelativeFromViewPosition(Globals, Reflection.Normal);
        const float3 Mirror = CameraRelativeFromViewPosition(Globals, Reflection.MirrorDirection);
        SourceShare = TracedHighlightShare(LoadLocalLight(Globals, SourceOfLight), Ray.Origin, N, Mirror,
                                           Reflection.Roughness);
    }
    Out.Color.rgb = ShadeHit(Globals, Ray.Direction, ReflectionTextureLod, InstanceIndex,
                             Query.CommittedPrimitiveIndex(), Query.CommittedTriangleBarycentrics(), SourceShare,
                             BackFace);
    return Out;
}

[shader("fragment")]
ReflectionOutput TraceWithRaysMain(FullscreenOutput Input) {
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const ReflectionRay Ray = MakeReflectionRay(Globals, uint2(Input.Position.xy));
    if (!Ray.Valid) {
        return NoReflection();
    }
    const ReflectionOutput Screen = SampleScreenHit(Globals, Ray);
    ReflectionOutput Out = Screen;
    if (Screen.Color.a < 1.0) {
        const ReflectionOutput Scene = TraceSceneReflection(Globals, Ray);
        Out.Color.rgb = lerp(Scene.Color.rgb, Screen.Color.rgb, Screen.Color.a);
        Out.HitDistance = lerp(Scene.HitDistance, Screen.HitDistance, Screen.Color.a);
    }
    Out.Color.a = Ray.RoughnessFade;
    return Out;
}
