#include "ScreenReflections.slang"

[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuExtraVertex> ExtraVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> GiUintBuffers[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];
[[vk::binding(4, 0)]] RaytracingAccelerationStructure SceneAccelerationStructure;

static const uint SceneRayMask = RayMaskStatic | RayMaskMoving | RayMaskLightSource;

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

// A hit counts as visible when the depth of the picture there differs from its own by less than this share of it.
static const float VisibleHitDepthShare = 0.02;

// The colour of a hit that the camera sees too, with an alpha of 0 for one it does not see.
// Nor does it see a hit behind glass: that pixel shows the glass, which may be the bright pane of a lamp.
float4 SampleVisibleHit(GpuSceneGlobals Globals, float3 HitView, float3 RayDirection) {
    const float2 Uv = UvFromViewPosition(HitView);
    if (HitView.z <= Push.NearPlane || any(Uv <= float2(0.0, 0.0)) || any(Uv >= float2(1.0, 1.0)) ||
        abs(DepthBehindScene(Uv, HitView.z)) > HitView.z * VisibleHitDepthShare || IsGlassAt(Uv)) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    return SampleLastFrame(Globals, HitView, Uv, RayDirection);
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
    ReflectionOutput Out;
    Out.HitDistance = Query.CommittedRayT();
    const uint InstanceIndex = Query.CommittedInstanceID() + Query.CommittedGeometryIndex();
    const uint SourceOfLight =
        InstanceBuffers[NonUniformResourceIndex(Globals.InstanceBufferBindless)][InstanceIndex].SourceOfLight;
    const bool IsLightSource = SourceOfLight < Globals.LocalLightCount;
    const float3 HitView = ViewFromWorldDirection(Globals, Ray.Origin + Ray.Direction * Out.HitDistance);
    // The last frame shows the whole glow of a light's mesh, not the share the light leaves over.
    Out.Color = IsLightSource ? float4(0.0, 0.0, 0.0, 0.0) : SampleVisibleHit(Globals, HitView, Reflection.Direction);
    // Lighting a hit takes a shadow ray per light, so only hits that the camera does not see are lit.
    if (Out.Color.a < 1.0) {
        float SourceShare = 1.0;
        if (IsLightSource) {
            const float3 N = CameraRelativeFromViewPosition(Globals, Reflection.Normal);
            const float3 Mirror = CameraRelativeFromViewPosition(Globals, Reflection.MirrorDirection);
            SourceShare = TracedHighlightShare(LoadLocalLight(Globals, SourceOfLight), Ray.Origin, N, Mirror,
                                               Reflection.Roughness);
        }
        bool BackFace;
        const float3 Lit = ShadeHit(Globals, Ray.Direction, Out.HitDistance, ReflectionTextureLod, InstanceIndex,
                                    Query.CommittedPrimitiveIndex(), Query.CommittedTriangleBarycentrics(), SourceShare,
                                    BackFace);
        Out.Color.rgb = lerp(Lit, Out.Color.rgb, Out.Color.a);
    }
    return Out;
}

[shader("fragment")]
ReflectionOutput TraceWithRaysMain(FullscreenOutput Input) {
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const ReflectionRay Ray = MakeReflectionRay(Globals, uint2(Input.Position.xy), true);
    if (!Ray.Valid) {
        return NoReflection();
    }
    ReflectionOutput Out = TraceSceneReflection(Globals, Ray);
    Out.Color.a = 1.0;
    return Out;
}
